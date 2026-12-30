/*
 * Android build of the exact source (`decomp/` compiled for Android).
 *
 *   node --import tsx tools/src/port-android.ts build [--abi arm64-v8a[,armeabi-v7a,x86_64]] [--jobs N] [--debug]
 *   node --import tsx tools/src/port-android.ts verify [--abi ...]
 *
 * `build` repeats tools/src/port-build.ts for an Android ABI: the relink placement over out/relink/units picks one
 * definition per catalog function, every used decomp unit and the 25 data objects are compiled with the
 * NDK r27 clang (C2R_PORT, the port's ARM-semantics flags), and the same object edits are applied with
 * llvm-objcopy (weakened donor copies and interposed definitions, live pass-through renames, host-library
 * collisions renamed to C2R_game_<name>, narrow returns renamed to C2R_narrow_<name> behind a generated
 * widening thunk). The objects go to out/port-android/<abi>/objs and are listed in matched.cmake.
 * Then it prepares the Gradle project out/port-android/project from port/android (the SDL2 Java layer from
 * out/android-toolchain, SDL2 headers under include/SDL2, the launcher artwork) and runs
 * Gradle assembleDebug. The APK is io.github.chroisen2r.exact; the game's resources come from the user's own
 * 1.0.6 APK at run time (never packaged). `verify` checks the APK with apksigner, zipalign and aapt and writes
 * out/port-android/verification.json. Nothing is installed anywhere.
 *
 * Inputs: out/relink/units (pnpm decomp:relink), decomp/, decomp/catalog.json, port/host, port/android,
 * out/android-toolchain (pnpm android:setup; SDK/NDK 27.2.12479018, SDL2 2.32.10, FreeType 2.13.3, libiconv,
 * JDK 17, Gradle 8.7). ABIs other than arm64-v8a need libiconv built for them (built here on first use).
 */
import { execFile, execFileSync, spawnSync } from 'node:child_process'
import { createHash } from 'node:crypto'
import {
  cpSync,
  existsSync,
  mkdirSync,
  readFileSync,
  readdirSync,
  rmSync,
  statSync,
  writeFileSync
} from 'node:fs'
import { homedir } from 'node:os'
import { basename, join, resolve } from 'node:path'
import { ArmElf } from './elf.js'
import { defaultValue } from './mod-manifest-schema.js'
import { readModManifests } from './mod-manifests.js'
import {
  type CatalogRow,
  type ConfigUnit,
  DEFINITION_WRAPS,
  INTERPOSED,
  LIBGCC_UNITS,
  PASSTHROUGH_UNITS,
  PORT_VERSION,
  HOST_HOOK_UNITS,
  SOURCE_SWAPS,
  type Widen,
  declaredParams,
  hostCollisions,
  liveShims,
  narrowReturns,
  portUnitArgs,
  selectUnits
} from './port-build.js'

export type Abi = 'arm64-v8a' | 'armeabi-v7a' | 'x86_64'
export const ABIS: Abi[] = ['arm64-v8a', 'armeabi-v7a', 'x86_64']
/** minSdk of the exact app (the same as the 0.1.x app: it needs the C11 clock API). */
export const MIN_SDK = 29
export const PACKAGE = 'io.github.chroisen2r.exact'
/** The save archive code this app shares with the 0.1 app. */
export const SHARED_JAVA = 'port/android/shared/java/io/github/chroisen2r'
const NDK = 'out/android-toolchain/sdk/ndk/27.2.12479018'
const NDK_BIN = `${NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin`

/** Clang target triple per ABI (the NDK wrapper names). */
export function abiTriple(abi: Abi): string {
  return {
    'arm64-v8a': 'aarch64-linux-android',
    'armeabi-v7a': 'armv7a-linux-androideabi',
    x86_64: 'x86_64-linux-android'
  }[abi]
}
/** Sysroot library directory triple (armv7a uses arm-linux-androideabi there). */
function sysrootTriple(abi: Abi): string {
  return abi === 'armeabi-v7a' ? 'arm-linux-androideabi' : abiTriple(abi)
}

/**
 * Clang flags for matched units: the port's ARM-semantics flags (tools/src/port-build.ts matchedFlags) for an
 * NDK target. Clang turns some GCC warnings into errors by default; the matched source is gnu90 written for
 * GCC 4.8, so those stay warnings (and -w hides them, as in the host build).
 */
export function androidMatchedFlags(root: string, abi: Abi, debug: boolean): string[] {
  return [
    `--target=${abiTriple(abi)}${String(MIN_SDK)}`,
    debug ? '-O0' : '-O2',
    '-g',
    '-gdwarf-4',
    '-std=gnu90',
    '-fcommon',
    '-fPIC',
    '-funsigned-char',
    '-fno-strict-aliasing',
    '-fwrapv',
    '-fno-delete-null-pointer-checks',
    ...(abi === 'armeabi-v7a'
      ? ['-mthumb', '-include', join(root, 'port/android/compat/arm-shim.h')]
      : []),
    '-w',
    '-Wno-error=int-conversion',
    '-Wno-error=incompatible-function-pointer-types',
    '-Wno-error=incompatible-pointer-types',
    '-Wno-error=implicit-function-declaration',
    '-Wno-error=implicit-int',
    '-Wno-error=return-type',
    '-DC2R_PORT=1',
    '-include',
    join(root, 'port/host/shim.h')
  ]
}

/**
 * AAPCS64 leaves the upper bits of a sub-word return unspecified (the caller extends), like i386/x86_64, so
 * a caller that declared `int` reads garbage. The thunk re-passes x0-x7 untouched and copies 16 stack
 * argument words, calls the narrow definition and extends w0. AAPCS (armeabi-v7a) extends in the callee:
 * no thunk there. x86_64 reuses the host layout.
 */
export function androidWidenThunks(narrow: Map<string, Widen>, abi: Abi): string {
  const lines = [
    '/* Generated by tools/src/port-android.ts: AAPCS-style widening of narrow returns. */',
    '.text'
  ]
  const ext: Record<Widen, string> = {
    movsbl: 'sxtb',
    movzbl: 'uxtb',
    movswl: 'sxth',
    movzwl: 'uxth'
  }
  for (const [name, widen] of [...narrow].sort(([a], [b]) => a.localeCompare(b))) {
    lines.push(`.globl ${name}`, `.type ${name}, %function`, `${name}:`)
    if (abi === 'arm64-v8a') {
      lines.push('  sub sp, sp, #144', '  stp x29, x30, [sp, #128]', '  add x29, sp, #128')
      for (let word = 0; word < 16; word++)
        lines.push(
          `  ldr x9, [sp, #${String(144 + word * 8)}]`,
          `  str x9, [sp, #${String(word * 8)}]`
        )
      lines.push(
        `  bl C2R_narrow_${name}`,
        `  ${ext[widen]} w0, w0`,
        '  ldp x29, x30, [sp, #128]',
        '  add sp, sp, #144',
        '  ret'
      )
    } else {
      const register = widen.endsWith('bl') ? '%al' : '%ax'
      lines.push('  push %rbp', '  mov %rsp, %rbp')
      for (let word = 15; word >= 0; word--) lines.push(`  pushq ${String(16 + word * 8)}(%rbp)`)
      lines.push(`  call C2R_narrow_${name}`, `  ${widen} ${register}, %eax`, '  leave', '  ret')
    }
    lines.push(`.size ${name}, .-${name}`)
  }
  lines.push('.section .note.GNU-stack,"",%progbits', '')
  return lines.join('\n')
}

/** Defined dynamic symbols of the NDK system libraries the game code could bind to. */
function ndkLibraryExports(root: string, abi: Abi): Set<string> {
  const dir = join(
    root,
    NDK,
    'toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib',
    sysrootTriple(abi),
    String(MIN_SDK)
  )
  const names = new Set<string>()
  for (const lib of ['libc.so', 'libm.so', 'libz.so', 'libdl.so', 'liblog.so']) {
    const listing = spawnSync(
      join(root, NDK_BIN, 'llvm-nm'),
      ['-D', '--defined-only', join(dir, lib)],
      {
        encoding: 'utf8',
        maxBuffer: 64 * 1024 * 1024
      }
    ).stdout
    for (const line of listing.split('\n')) {
      const name = line.trim().split(/\s+/)[2]?.replace(/@.*$/, '')
      if (name) names.add(name)
    }
  }
  return names
}

function run(cmd: string, args: string[], cwd: string): Promise<string> {
  return new Promise((done, fail) => {
    execFile(
      'nice',
      ['-n', '19', cmd, ...args],
      { cwd, maxBuffer: 256 * 1024 * 1024 },
      (error, stdout, stderr) => {
        if (error) fail(new Error(`${cmd} ${args.slice(-3).join(' ')}\n${stderr}`))
        else done(stdout + stderr)
      }
    )
  })
}
async function runJobs<T>(
  items: T[],
  jobs: number,
  work: (item: T) => Promise<void>
): Promise<void> {
  let next = 0
  await Promise.all(
    Array.from({ length: Math.max(1, jobs) }, async () => {
      while (next < items.length) await work(items[next++])
    })
  )
}
const sha = (text: string) => createHash('sha256').update(text).digest('hex')
function fresh(output: string, inputs: string[], stamp: string): boolean {
  if (!existsSync(output) || !existsSync(output + '.flags')) return false
  if (readFileSync(output + '.flags', 'utf8') !== stamp) return false
  const time = statSync(output).mtimeMs
  return inputs.every((i) => statSync(i).mtimeMs <= time)
}

interface Job {
  source: string
  object: string
  args: string[]
  weaken: string[]
  redefine: [string, string][]
  selected: string[]
}

/** As on desktop, rename the selected definition only. Callers keep the wrapper's name. */
export function androidWraps(selected: string[]): [string, string][] {
  return DEFINITION_WRAPS.filter((name) => selected.includes(name)).map((name) => [
    name,
    `C2R_orig_${name}`
  ])
}

/** Compile the selected matched units for one ABI and apply the port's object edits. */
export async function compileMatched(
  root: string,
  abi: Abi,
  options: { debug: boolean; jobs: number }
): Promise<{ objects: string[]; widen: string; report: Record<string, unknown> }> {
  const out = join(root, 'out/port-android', abi + (options.debug ? '-debug' : ''))
  mkdirSync(join(out, 'objs'), { recursive: true })
  const config = JSON.parse(readFileSync(join(root, 'decomp/config.json'), 'utf8')) as {
    units: ConfigUnit[]
  }
  const catalog = JSON.parse(readFileSync(join(root, 'decomp/catalog.json'), 'utf8')) as {
    functions: CatalogRow[]
  }
  const unitsDir = join(root, 'out/relink/units')
  if (!existsSync(unitsDir))
    throw new Error(`${unitsDir} is missing: run \`pnpm decomp:relink\` first`)
  const symtabs = config.units.map((_, i) => {
    const elf = new ArmElf(readFileSync(join(unitsDir, `${String(i).padStart(3, '0')}.o`)))
    return elf.symbols(elf.section('.symtab'))
  })
  const sel = selectUnits(config.units, catalog.functions, symtabs)
  const libgcc = new Set(LIBGCC_UNITS)
  const collisions = hostCollisions(
    sel.usedUnits
      .filter((i) => !libgcc.has(config.units[i].source))
      .flatMap((i) =>
        symtabs[i]
          .filter((s) => s.binding !== 0 && s.sectionIndex && s.sectionIndex < 0xff00)
          .map((s) => s.name)
      ),
    ndkLibraryExports(root, abi)
  )
  const flags = androidMatchedFlags(root, abi, options.debug)
  const headers = [
    join(root, 'port/host/shim.h'),
    ...readdirSync(join(root, 'decomp/include'))
      .filter((n) => n.endsWith('.h'))
      .map((n) => join(root, 'decomp/include', n))
  ]
  const jobs: Job[] = []
  for (const i of sel.usedUnits) {
    const unit = config.units[i]
    if (libgcc.has(unit.source)) continue
    const source = SOURCE_SWAPS[unit.source] ?? unit.source
    jobs.push({
      source,
      object: join(out, 'objs', `${String(i).padStart(3, '0')}-${basename(source, '.c')}.o`),
      args: portUnitArgs(unit.args ?? []).map((a) =>
        a.startsWith('-Idecomp/') ? `-I${join(root, a.slice(2))}` : a
      ),
      weaken: [...(sel.extraDefs.get(i) ?? []), ...INTERPOSED],
      redefine: PASSTHROUGH_UNITS[source] ?? [],
      selected: sel.placements.filter((p) => p.unitIndex === i).map((p) => p.name)
    })
  }
  for (const n of readdirSync(join(root, 'decomp/data')).sort())
    if (/^module-\d\d\.c$/.test(n))
      jobs.push({
        source: `decomp/data/${n}`,
        object: join(out, 'objs', `data-${basename(n, '.c')}.o`),
        args: [],
        weaken: [],
        redefine: [],
        selected: []
      })
  const clang = join(root, NDK_BIN, 'clang')
  const objcopy = join(root, NDK_BIN, 'llvm-objcopy')
  const failures: { source: string; errors: string[] }[] = []
  const narrow = new Map<string, Widen>()
  const stale: string[] = []
  let compiled = 0
  const started = Date.now()
  await runJobs(jobs, options.jobs, async (job) => {
    const raw = job.object.replace(/\.o$/, '.raw.o')
    const editsFile = job.object.replace(/\.o$/, '.edits.json')
    const stamp = sha(
      JSON.stringify([
        flags,
        job.args,
        job.weaken,
        job.redefine,
        job.selected,
        collisions,
        'llvm-weaken',
        androidWraps(job.selected),
        HOST_HOOK_UNITS[job.source] ?? []
      ])
    )
    if (!fresh(job.object, [join(root, job.source), ...headers], stamp) || !existsSync(editsFile)) {
      try {
        await run(clang, [...flags, ...job.args, '-c', join(root, job.source), '-o', raw], root)
      } catch (error) {
        const text = error instanceof Error ? error.message : String(error)
        failures.push({
          source: job.source,
          errors: text.split('\n').filter((l) => /error:/.test(l))
        })
        return
      }
      const dwarf = await run('readelf', ['--debug-dump=info', '--dwarf-depth=3', '-W', raw], root)
      const shims = liveShims(job.source, job.redefine, declaredParams(dwarf))
      const mine = [...narrowReturns(dwarf)].filter(([name]) => job.selected.includes(name))
      // AAPCS (armeabi-v7a) widens in the callee: the narrow definitions keep their names there.
      const widened = abi === 'armeabi-v7a' ? [] : mine
      const edits = [
        // llvm-objcopy weakens by the original name, then renames (GNU objcopy renames first).
        ...job.weaken.flatMap((n) => ['-W', n]),
        ...[
          ...shims.keep,
          ...androidWraps(job.selected),
          ...collisions.map((n): [string, string] => [n, `C2R_game_${n}`]),
          ...widened.map(([n]): [string, string] => [n, `C2R_narrow_${n}`])
        ].flatMap(([from, to]) => ['--redefine-sym', `${from}=${to}`])
      ]
      await run(objcopy, [...edits, raw, job.object], root)
      rmSync(raw)
      writeFileSync(editsFile, JSON.stringify({ narrow: widened, stale: shims.stale }))
      writeFileSync(job.object + '.flags', stamp)
      compiled++
    }
    const recorded = JSON.parse(readFileSync(editsFile, 'utf8')) as {
      narrow: [string, Widen][]
      stale: string[]
    }
    for (const [name, widen] of recorded.narrow) narrow.set(name, widen)
    stale.push(...recorded.stale)
  })
  if (failures.length) {
    writeFileSync(
      join(out, 'build.json'),
      JSON.stringify({ abi, failed: failures.length, failures }, null, 1)
    )
    throw new Error(
      `${abi}: ${String(failures.length)}/${String(jobs.length)} units fail to compile; first:\n` +
        failures
          .slice(0, 8)
          .map((f) => `  ${f.source}: ${f.errors.slice(0, 2).join(' | ')}`)
          .join('\n') +
        `\nfull list: ${join(out, 'build.json')}`
    )
  }
  for (const line of stale.sort()) console.log(`stale port shim: ${line}`)
  const widen = join(out, 'widen.S')
  writeFileSync(
    widen,
    androidWidenThunks(abi === 'armeabi-v7a' ? new Map<string, Widen>() : narrow, abi)
  )
  const objects = jobs.map((j) => j.object)
  const report = {
    abi,
    debug: options.debug,
    placements: sel.placements.length,
    gameFunctions: sel.placements.filter((p) => !libgcc.has(config.units[p.unitIndex].source))
      .length,
    matchedUnits: jobs.length - 25,
    dataObjects: 25,
    renamedHostCollisions: collisions,
    definitionWraps: jobs.flatMap((job) => androidWraps(job.selected)),
    widenedReturns: Object.fromEntries([...narrow].sort()),
    staleShims: stale,
    missing: sel.missing,
    compiled,
    seconds: Math.round((Date.now() - started) / 1000)
  }
  writeFileSync(join(out, 'build.json'), JSON.stringify(report, null, 1))
  console.log(
    `${abi}: ${String(report.gameFunctions)} game functions from ${String(report.matchedUnits)} units + 25 data objects ` +
      `(${String(compiled)} recompiled, ${String(report.seconds)}s, ${String(narrow.size)} widened returns, ` +
      `${String(collisions.length)} renamed collisions)`
  )
  return { objects, widen, report }
}

const cmakePath = (path: string) => `"${path.replaceAll('\\', '/')}"`

/** libiconv for an ABI: the setup's arm64 build, or a static build of the pinned 1.18 source. */
function iconvPrefix(root: string, abi: Abi): string {
  const tools = join(root, 'out/android-toolchain')
  if (abi === 'arm64-v8a') return join(tools, 'iconv-arm64')
  const prefix = join(root, 'out/port-android', `iconv-${abi}`)
  if (existsSync(join(prefix, 'lib/libiconv.a'))) return prefix
  const work = join(root, 'out/port-android', `iconv-${abi}-src`)
  rmSync(work, { recursive: true, force: true })
  cpSync(join(tools, 'libiconv-1.18'), work, { recursive: true })
  execFileSync('make', ['distclean'], { cwd: work, stdio: 'ignore' })
  const env = {
    ...process.env,
    CC: join(root, NDK_BIN, `${abiTriple(abi)}${String(MIN_SDK)}-clang`),
    AR: join(root, NDK_BIN, 'llvm-ar'),
    RANLIB: join(root, NDK_BIN, 'llvm-ranlib'),
    CFLAGS: '-O2 -fPIC'
  }
  const host = abi === 'armeabi-v7a' ? 'armv7a-linux-androideabi' : abiTriple(abi)
  execFileSync(
    'nice',
    [
      '-n',
      '19',
      './configure',
      `--host=${host}`,
      `--prefix=${prefix}`,
      '--disable-shared',
      '--enable-static'
    ],
    {
      cwd: work,
      env,
      stdio: 'ignore'
    }
  )
  execFileSync('nice', ['-n', '19', 'make', '-j4'], { cwd: work, env, stdio: 'ignore' })
  execFileSync('make', ['install'], { cwd: work, env, stdio: 'ignore' })
  rmSync(work, { recursive: true, force: true })
  return prefix
}

/** Stage only offline manifests and their scripts. Java gets menu metadata from the same parser. */
export function androidMods(root: string, generated: string): string[] {
  const assets = join(generated, 'mod-assets/exact')
  const sources: string[] = []
  const menu = readModManifests(root)
    .filter(({ fields }) => fields.network !== 'required')
    .map(({ id, fields, settings }) => {
      const base = join('mods/builtin', id)
      for (const file of ['mod.txt', fields.script]) {
        if (file) cpSync(join(root, base, file), join(assets, id, file))
      }
      if (fields.native_builtin) sources.push(join(root, base, fields.native_builtin))
      return {
        id,
        name: fields.name,
        description: fields.description,
        enabled: fields.default === 'on',
        settings: settings
          .filter((s) => s.kind !== 'action')
          .map((s) => ({ ...s, initial: defaultValue(s) }))
      }
    })
  writeFileSync(join(assets, 'menu.json'), JSON.stringify(menu))
  return sources
}

/** The app version Android shows: the port's own, "-dev" because you built it yourself. */
export function androidVersion(gradle: string): string {
  const next = gradle.replace(/versionName '[^']*'/, `versionName '${PORT_VERSION}-dev'`)
  if (next === gradle) throw new Error('app/build.gradle has no versionName to set')
  return next
}

/** Copy port/android into out/port-android/project and write the generated CMake inputs. */
export function prepareProject(
  root: string,
  abis: Abi[],
  debug: boolean,
  host = join(root, 'port/host')
): string {
  const tools = join(root, 'out/android-toolchain')
  const sdl = join(tools, 'SDL2-2.32.10')
  const freetype = join(tools, 'freetype-VER-2-13-3')
  const project = join(root, 'out/port-android/project')
  rmSync(join(project, 'app/src'), { recursive: true, force: true })
  // The list of download hashes is the source's or none: Gradle adds to a file it finds.
  rmSync(join(project, 'gradle'), { recursive: true, force: true })
  cpSync(join(root, 'port/android/project'), project, { recursive: true })
  const generated = join(project, 'generated')
  rmSync(generated, { recursive: true, force: true })
  mkdirSync(join(generated, 'include'), { recursive: true })
  cpSync(join(sdl, 'android-project/app/src/main/java'), join(generated, 'sdl-java'), {
    recursive: true
  })
  cpSync(join(sdl, 'include'), join(generated, 'include/SDL2'), { recursive: true })
  // Use the 0.1.x app's save manager activity (including rotation, confirmation and rollback) and validator.
  // Keep its package-private access coordinator local to the exact app. ProfileArchive bridges
  // the exact game's option.dat to the archive's options.dat at the two write boundaries.
  const shipping = join(root, SHARED_JAVA)
  const java = join(generated, 'save-java')
  cpSync(join(shipping, 'SaveArchive.java'), join(java, 'SaveArchive.java'))
  const manager = readFileSync(join(shipping, 'SaveManagerActivity.java'), 'utf8')
    .replace(
      'package io.github.chroisen2r;',
      'package io.github.chroisen2r.exact;\nimport io.github.chroisen2r.SaveArchive;'
    )
    .replace('SaveArchive.export(', 'ProfileArchive.export(')
    .replace('SaveArchive.restore(', 'ProfileArchive.restore(')
  if (!manager.includes('ProfileArchive.export(') || !manager.includes('ProfileArchive.restore('))
    throw new Error('Save manager write boundaries changed')
  writeFileSync(join(java, 'SaveManagerActivity.java'), manager)
  const art = join(root, 'port/launcher/chroisen2r.png')
  mkdirSync(join(generated, 'res/drawable-nodpi'), { recursive: true })
  if (existsSync(art)) cpSync(art, join(generated, 'res/drawable-nodpi/exact_artwork.png'))
  const gradle = join(project, 'app/build.gradle')
  writeFileSync(gradle, androidVersion(readFileSync(gradle, 'utf8')))
  const lines = [
    // SDL2 keeps source paths in its messages; without this the APK would carry your home folder's name.
    `add_compile_options(${JSON.stringify(`-ffile-prefix-map=${root}=.`)})`,
    `set(C2R_ROOT ${cmakePath(root)})`,
    `set(SDL_SOURCE ${cmakePath(sdl)})`,
    `set(FREETYPE_SOURCE ${cmakePath(freetype)})`,
    `set(C2R_GENERATED ${cmakePath(generated)})`,
    'set(BUILTIN_SOURCES',
    ...androidMods(root, generated).map(cmakePath),
    ')',
    // The port host sources (port/host, or a copy: --host DIR).
    `set(C2R_HOST ${cmakePath(host)})`
  ]
  for (const abi of abis) {
    const dir = join(root, 'out/port-android', abi + (debug ? '-debug' : ''))
    const objects = readdirSync(join(dir, 'objs'))
      .filter((n) => n.endsWith('.o') && !n.endsWith('.raw.o'))
      .sort()
    lines.push(
      `if(ANDROID_ABI STREQUAL "${abi}")`,
      `  set(ICONV_PREFIX ${cmakePath(iconvPrefix(root, abi))})`,
      `  set(MATCHED_WIDEN ${cmakePath(join(dir, 'widen.S'))})`,
      '  set(MATCHED_OBJECTS',
      ...objects.map((n) => `    ${cmakePath(join(dir, 'objs', n))}`),
      '  )',
      'endif()'
    )
  }
  writeFileSync(join(generated, 'sources.cmake'), lines.join('\n') + '\n')
  writeFileSync(join(project, 'local.properties'), `sdk.dir=${join(tools, 'sdk')}\n`)
  writeFileSync(
    join(project, 'gradle.properties'),
    [
      'org.gradle.jvmargs=-Xmx1536m',
      'org.gradle.workers.max=2',
      'org.gradle.parallel=false',
      'org.gradle.daemon=false',
      'android.useAndroidX=false',
      `c2r.abis=${abis.join(',')}`,
      ''
    ].join('\n')
  )
  return project
}

function jdk(root: string): string {
  const tools = join(root, 'out/android-toolchain')
  const jdks = readdirSync(tools).filter((n) => n.startsWith('jdk-17'))
  if (jdks.length !== 1) throw new Error('Expected one JDK 17 in out/android-toolchain')
  return join(tools, jdks[0])
}

/** The exact app's own debug key (never the key of the 0.1.x releases: a different package). */
function signingKey(root: string, java: string): string {
  const key = join(root, 'out/port-android/exact-signing.jks')
  if (!existsSync(key))
    execFileSync(
      join(java, 'bin/keytool'),
      [
        '-genkeypair',
        '-keystore',
        key,
        '-storepass',
        'android',
        '-keypass',
        'android',
        '-alias',
        'exactdebug',
        '-keyalg',
        'RSA',
        '-keysize',
        '2048',
        '-validity',
        '3650',
        '-dname',
        'CN=Chroisen2R exact-source test',
        '-noprompt'
      ],
      { stdio: 'inherit' }
    )
  return key
}

export function apkPath(root: string, debug: boolean): string {
  void debug
  return join(root, 'out/port-android/project/app/build/outputs/apk/debug/app-debug.apk')
}

/** Where the SHA-256 list of Gradle's downloads sits, below port/android/project and its prepared copy. */
export const GRADLE_HASHES = 'gradle/verification-metadata.xml'

/**
 * Gradle's arguments. It checks every plugin and library it resolves against GRADLE_HASHES
 * and stops on one that is unknown or differs; writeHashes makes Gradle record them instead.
 */
export function gradleArgs(project: string, writeHashes = false, offline = false): string[] {
  return [
    '-p',
    project,
    ...(writeHashes ? ['--write-verification-metadata', 'sha256'] : []),
    'assembleDebug',
    '--console=plain',
    '--no-daemon',
    // Not --offline by default: the first build has to fetch the Android Gradle plugin. Its versions are fixed, so
    // later builds use out/android-toolchain/gradle-cache and need no network. `build --offline` says so to Gradle,
    // which then stops at once on anything the cache lacks instead of waiting for a network that is not there.
    ...(offline ? ['--offline'] : []),
    '--max-workers=2'
  ]
}

export function gradleBuild(
  root: string,
  project: string,
  writeHashes = false,
  offline = false
): void {
  if (!writeHashes && !existsSync(join(project, GRADLE_HASHES)))
    throw new Error(
      `${GRADLE_HASHES} is missing from port/android/project: Gradle would not check its downloads`
    )
  const java = jdk(root)
  const key = signingKey(root, java)
  cpSync(key, join(project, 'exact-signing.jks'))
  execFileSync(
    'nice',
    [
      '-n',
      '19',
      join(root, 'out/android-toolchain/gradle-8.7/bin/gradle'),
      ...gradleArgs(project, writeHashes, offline)
    ],
    {
      cwd: root,
      stdio: 'inherit',
      env: {
        ...process.env,
        JAVA_HOME: java,
        GRADLE_USER_HOME: join(root, 'out/android-toolchain/gradle-cache')
      }
    }
  )
  // The new list goes back beside the project's sources, where the next build takes it from.
  if (writeHashes)
    cpSync(join(project, GRADLE_HASHES), join(root, 'port/android/project', GRADLE_HASHES))
}

/** apksigner / zipalign / aapt checks of the built APK; returns the receipt. */
export function verifyApk(root: string, abis: Abi[], debug: boolean): Record<string, unknown> {
  const apk = apkPath(root, debug)
  if (!existsSync(apk)) throw new Error(`${apk} is missing: run port:android:build first`)
  const tools = join(root, 'out/android-toolchain/sdk/build-tools/35.0.0')
  const java = jdk(root)
  const env = {
    ...process.env,
    JAVA_HOME: java,
    PATH: `${join(java, 'bin')}:${process.env.PATH ?? ''}`
  }
  const text = (cmd: string, args: string[]) =>
    execFileSync(cmd, args, { encoding: 'utf8', env, maxBuffer: 64 << 20 })
  const signer =
    text(join(tools, 'apksigner'), ['verify', '--verbose', apk]) +
    text(join(tools, 'apksigner'), ['verify', '--print-certs', apk])
  text(join(tools, 'zipalign'), ['-c', '-P', '16', '4', apk])
  const badging = text(join(tools, 'aapt'), ['dump', 'badging', apk])
  const listing = text(join(tools, 'aapt'), ['list', apk]).split('\n')
  const packageLine = /^package: name='([^']+)' versionCode='(\d+)' versionName='([^']*)'/m.exec(
    badging
  )
  if (packageLine?.[1] !== PACKAGE)
    throw new Error(`APK package is ${String(packageLine?.[1])}, not ${PACKAGE}`)
  const permissions = [...badging.matchAll(/^uses-permission: name='([^']+)'/gm)].map((m) => m[1])
  const nativeCode = /^native-code: (.*)$/m.exec(badging)?.[1] ?? ''
  const libs: Record<
    string,
    { bytes: number; sha256: string; jniOnLoad: boolean; sdlMain: boolean }
  > = {}
  const unzipDir = join(root, 'out/port-android/verification-libs')
  rmSync(unzipDir, { recursive: true, force: true })
  mkdirSync(unzipDir, { recursive: true })
  execFileSync('unzip', ['-q', '-o', apk, 'lib/*', '-d', unzipDir])
  for (const abi of abis)
    for (const lib of ['libmain.so', 'libSDL2.so']) {
      const path = join(unzipDir, 'lib', abi, lib)
      if (!existsSync(path)) throw new Error(`APK lacks lib/${abi}/${lib}`)
      const bytes = readFileSync(path)
      const symbols = text(join(root, NDK_BIN, 'llvm-nm'), ['-D', '--defined-only', path])
      libs[`${abi}/${lib}`] = {
        bytes: bytes.length,
        sha256: createHash('sha256').update(bytes).digest('hex'),
        jniOnLoad: / JNI_OnLoad$/m.test(symbols),
        sdlMain: / SDL_main$/m.test(symbols)
      }
    }
  const original = listing.filter(
    (n) => /assets\/|res\/raw\/sound|libchroisen2native/.test(n) && !n.startsWith('assets/exact')
  )
  const receipt = {
    apk,
    bytes: statSync(apk).size,
    sha256: createHash('sha256').update(readFileSync(apk)).digest('hex'),
    package: packageLine[1],
    versionCode: Number(packageLine[2]),
    versionName: packageLine[3],
    nativeCode,
    permissions,
    certificate: /Signer #1 certificate SHA-256 digest: ([0-9a-f]+)/.exec(signer)?.[1],
    schemes: signer.split('\n').filter((l) => /^Verified using v\d/.test(l) && / true$/.test(l)),
    zipalign: 'ok (-P 16)',
    libs,
    originalGameFilesPackaged: original,
    scope: 'build verification only; not runtime gameplay'
  }
  if (original.length)
    throw new Error(`APK packages original game files: ${original.slice(0, 5).join(', ')}`)
  writeFileSync(join(root, 'out/port-android/verification.json'), JSON.stringify(receipt, null, 1))
  return receipt
}

/** Landscape letterbox of the 800x480 game on a WxH display: game point -> screen pixel. */
export function screenPoint(
  display: { width: number; height: number },
  x: number,
  y: number
): [number, number] {
  const width = Math.max(display.width, display.height)
  const height = Math.min(display.width, display.height)
  const scale = Math.min(width / 800, height / 480)
  const left = (width - 800 * scale) / 2
  const top = (height - 480 * scale) / 2
  return [Math.round(left + (x + 0.5) * scale), Math.round(top + (y + 0.5) * scale)]
}

/** Only emulators: never a phone. */
export function emulatorSerial(serial: string): string {
  if (!/^emulator-\d+$/.test(serial)) throw new Error(`smoke runs on emulators only, not ${serial}`)
  return serial
}

const pause = (ms: number) => new Promise((done) => setTimeout(done, ms))

/**
 * Install the APK on an emulator, give the app the user's APK through run-as (debug build), start it, wait for
 * the game's startCletN, tap the title and wait for the game's own log of that touch (handleCletEventN 400 300)
 * and, on a fresh install, the stub server's login request: the matched source ran, drew and took a touch. Writes out/port-android/smoke/<serial>.{png,json}.
 */
export async function smoke(
  root: string,
  serialArg: string,
  apk: string
): Promise<Record<string, unknown>> {
  const serial = emulatorSerial(serialArg)
  const adbPath = existsSync(join(homedir(), 'Android/Sdk/platform-tools/adb'))
    ? join(homedir(), 'Android/Sdk/platform-tools/adb')
    : join(root, 'out/android-toolchain/sdk/platform-tools/adb')
  const adb = (...args: string[]) =>
    execFileSync(adbPath, ['-s', serial, ...args], { encoding: 'utf8', maxBuffer: 64 << 20 })
  const out = join(root, 'out/port-android/smoke')
  mkdirSync(out, { recursive: true })
  const original = join(root, 'inputs/original/chroisen2-1.0.6.apk')
  adb('install', '-r', apk)
  adb('push', original, '/data/local/tmp/c2r-exact-original.apk')
  adb('shell', 'run-as', PACKAGE, 'mkdir', '-p', 'files/original')
  adb(
    'shell',
    'run-as',
    PACKAGE,
    'cp',
    '/data/local/tmp/c2r-exact-original.apk',
    'files/original/chroisen2-1.0.6.apk'
  )
  adb('shell', 'rm', '/data/local/tmp/c2r-exact-original.apk')
  adb('shell', 'am', 'force-stop', PACKAGE)
  adb('logcat', '-c')
  adb('shell', 'am', 'start', '-n', `${PACKAGE}/.LauncherActivity`)
  const size = /(\d+)x(\d+)/.exec(adb('shell', 'wm', 'size'))
  const display = { width: Number(size?.[1] ?? 1080), height: Number(size?.[2] ?? 2400) }
  const waitFor = async (pattern: RegExp, seconds: number) => {
    for (let t = 0; t < seconds; t += 2) {
      if (pattern.test(adb('logcat', '-d', '-s', 'C2_native:V', 'C2R_exact:I'))) return true
      await pause(2000)
    }
    return false
  }
  const started = await waitFor(/startCletN/, 90)
  await pause(12000)
  const [x, y] = screenPoint(display, 400, 300)
  adb('shell', 'input', 'tap', String(x), String(y))
  // The game logs every handleCletEventN with its coordinates; a fresh install also asks the stub server.
  const touched = started && (await waitFor(/handleCletEventN 400 300/, 60))
  const server = touched && (await waitFor(/\[server\] first request kind/, 20))
  const abi = /primaryCpuAbi=(\S+)/.exec(adb('shell', 'pm', 'dump', PACKAGE))?.[1]
  writeFileSync(
    join(out, `${serial}.png`),
    execFileSync(adbPath, ['-s', serial, 'exec-out', 'screencap', '-p'], { maxBuffer: 64 << 20 })
  )
  const receipt = {
    serial,
    apk,
    apkSha256: createHash('sha256').update(readFileSync(apk)).digest('hex'),
    abi,
    release: adb('shell', 'getprop', 'ro.build.version.release').trim(),
    abilist: adb('shell', 'getprop', 'ro.product.cpu.abilist').trim(),
    startCletN: started,
    touchReachedGame: touched,
    stubServerRequest: server,
    screenshot: join(out, `${serial}.png`),
    pass: started && touched
  }
  writeFileSync(join(out, `${serial}.json`), JSON.stringify(receipt, null, 1))
  return receipt
}

function parseAbis(argv: string[]): Abi[] {
  const at = argv.indexOf('--abi')
  const list = (at >= 0 ? argv[at + 1] : 'arm64-v8a').split(',') as Abi[]
  for (const abi of list)
    if (!ABIS.includes(abi)) throw new Error(`--abi: one of ${ABIS.join(', ')}`)
  return list
}

async function main(argv: string[]): Promise<void> {
  const root = resolve(process.cwd())
  const [command, ...rest] = argv
  const abis = parseAbis(rest)
  const debug = rest.includes('--debug')
  const jobsAt = rest.indexOf('--jobs')
  const jobs = jobsAt >= 0 ? Number(rest[jobsAt + 1]) : 4
  if (command === 'build') {
    if (!existsSync(join(root, 'out/android-toolchain/toolchain.json')))
      throw new Error('the Android tools are missing: run android:setup first')
    for (const abi of abis) await compileMatched(root, abi, { debug, jobs })
    if (rest.includes('--objects-only')) return
    const hostAt = rest.indexOf('--host')
    const host = hostAt >= 0 ? resolve(rest[hostAt + 1]) : join(root, 'port/host')
    const project = prepareProject(root, abis, debug, host)
    gradleBuild(root, project, rest.includes('--write-hashes'), rest.includes('--offline'))
    console.log(JSON.stringify(verifyApk(root, abis, debug), null, 1))
  } else if (command === 'smoke') {
    const at = rest.indexOf('--serial')
    const apkAt = rest.indexOf('--apk')
    const receipt = await smoke(
      root,
      at >= 0 ? rest[at + 1] : 'emulator-5554',
      apkAt >= 0 ? resolve(rest[apkAt + 1]) : apkPath(root, debug)
    )
    console.log(JSON.stringify(receipt, null, 1))
    if (!receipt.pass) process.exitCode = 1
  } else if (command === 'verify') {
    console.log(JSON.stringify(verifyApk(root, abis, debug), null, 1))
  } else {
    console.error(
      'usage: port-android.ts build [--abi arm64-v8a,armeabi-v7a,x86_64] [--jobs N] [--debug] [--objects-only] [--offline]\n' +
        "                             [--write-hashes]   (record the SHA-256 of Gradle's downloads again)\n" +
        '                             [--host DIR]   (port host sources; default port/host)\n' +
        '       port-android.ts verify [--abi ...]\n' +
        '       port-android.ts smoke --serial emulator-NNNN [--apk FILE]   (emulators only; installs, starts, taps the title)'
    )
    process.exitCode = 2
  }
}

if (process.argv[1] && resolve(process.argv[1]) === resolve(import.meta.filename))
  main(process.argv.slice(2)).catch((error: unknown) => {
    console.error(error instanceof Error ? error.message : error)
    process.exitCode = 1
  })
