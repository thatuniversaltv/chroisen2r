/*
 * build the matched source as a native 32-bit Linux program.
 *
 *   node --import tsx tools/src/port-build.ts build [--debug] [--jobs N]
 *   node --import tsx tools/src/port-build.ts replay [--debug] [--out DIR] [--sdl]   (--sdl: through the window)
 *   node --import tsx tools/src/port-build.ts soak [--seed N] [--steps N] [--out DIR]   (needs both builds)
 *   node --import tsx tools/src/port-build.ts run [host arguments...]
 *   node --import tsx tools/src/port-build.ts sites   (call-signature scan of the release objects -> sites.json)
 *   node --import tsx tools/src/port-build.ts testapi-check [--out DIR]   (--testapi leaves replays unchanged; demo)
 *   node --import tsx tools/src/port-build.ts launcher-check [--window] [--out DIR]   (C importer vs apk-import.ts; launcher window)
 *   every command takes --arch i386 (default; out/port/{release,debug}) or --arch x86_64
 *   (out/port/x86_64-{release,debug}; defines C2R_PORT, compiles every unit and lists the failures by cause)
 *   every command takes --tree DIR: build/replay a private matched tree (DIR/decomp,
 *   DIR/out/relink/units from `pnpm decomp:relink --root DIR`; output in DIR/out/port), host code from this repo
 *   build --skip-layout-asserts: diagnostic, hides `_Static_assert` to count the errors behind the 32-bit
 *   layout asserts (out/port/<dir>-noasserts, never linked)
 *
 * `build` repeats the relink placement over
 * out/relink/units/*.o to pick one definition per catalog function, compiles every used decomp unit
 * (libgcc units skipped, the held FrameGoEntitys asm unit swapped for decomp/module-05/frame-go-entitys.c) and the 25
 * data objects with host `gcc -m32`, weakens each unit's non-selected global functions plus the host
 * interposition list, compiles port/host/*.c and the recovered DrawText planner, and links
 * out/port/chroisen2-port. Decomp sources are only read: nothing under decomp/ changes.
 *
 * Requires `pnpm decomp:relink` output (out/relink/units), 32-bit multilib gcc, lib32-freetype2 and lib32-zlib.
 * With 32-bit SDL3 the build gets its window and the launcher, with only SDL2 a window without a launcher;
 * otherwise the headless backend (scripted replay, PNG frame dumps) is the only one.
 */
import { execFileSync, spawn, spawnSync } from 'node:child_process'
import { createHash } from 'node:crypto'
import {
  existsSync,
  mkdirSync,
  readFileSync,
  readdirSync,
  rmSync,
  statSync,
  writeFileSync
} from 'node:fs'
import { basename, join, resolve } from 'node:path'
import { importApk, verifyImport } from './apk-import.js'
import { ArmElf, type ElfSymbol } from './elf.js'
import { offlineNativeModSources } from './mod-manifests.js'

export interface ConfigUnit {
  source: string
  functions: string[]
  args?: string[]
}
export interface CatalogRow {
  addr: string
  names: string[]
}
export interface Placement {
  name: string
  addr: string
  unitIndex: number
}
export interface Selection {
  placements: Placement[]
  usedUnits: number[]
  /** Per used unit: global functions it defines that another unit provides (or no catalog row names). */
  extraDefs: Map<number, string[]>
  missing: string[]
}

/** libgcc / unwinder units (original assembly or libgcc C): the host libgcc replaces them. */
export const LIBGCC_UNITS = [
  'decomp/libgcc/gnu-thumb1-case-uqi.c',
  'decomp/libgcc/gnu-thumb1-case-uhi.c',
  'decomp/libgcc/gnu-thumb1-case-si.c',
  'decomp/libgcc/udivsi3.c',
  'decomp/libgcc/divsi3.c',
  'decomp/libgcc/aeabi-drsub.c',
  'decomp/libgcc/aeabi-dmul.c',
  'decomp/libgcc/aeabi-d2iz.c',
  'decomp/libgcc/aeabi-d2f.c',
  'decomp/libgcc/aeabi-frsub.c',
  'decomp/libgcc/aeabi-fmul.c',
  'decomp/libgcc/gesf2.c',
  'decomp/libgcc/aeabi-f2iz.c',
  'decomp/libgcc/aeabi-ldivmod.c',
  'decomp/libgcc/aeabi-idiv0.c',
  'decomp/libgcc/muldi3.c',
  'decomp/libgcc/gnu-ldivmod-helper.c',
  'decomp/libgcc/unwind-get-cfa.c',
  'decomp/libgcc/restore-core-regs.c',
  'decomp/libgcc/gnu-unwind-execute.c',
  'decomp/libgcc/udivdi3.c',
  'decomp/libgcc/clzsi2.c'
]
/** The held assembly transcription of FrameGoEntitys and its C source. */
export const SOURCE_SWAPS: Record<string, string> = {
  'decomp/module-05/frame-go-entitys-asm.c': 'decomp/module-05/frame-go-entitys.c'
}
/**
 * Matched definitions the host replaces (weakened in the matched objects, strong in port/host).
 */
export const INTERPOSED = [
  'getDocumentFolder' // decomp/module-00/jni-start-clet-n.c: hard-coded /data/data path; the host returns its save folder
]

/**
 * Calls the port has to redirect because they only work with ARM's calling rules. The build renames the
 * reference in the listed units (objcopy --redefine-sym) to a shim in port/host/main.c; the source stays as it is.
 *  - WINE_SetTimer: App_Main and TimerCB declare it (void *, long long, int), the definition reads
 *    (int, int, long long). ARM puts the 64-bit value in r2:r3 either way; i386 shifts it by a slot.
 * Each rename is proven at build time (PASSTHROUGH_PROOF): the unit's DWARF must still declare the function
 * with the ARM-only shape. Otherwise the build drops the rename and says so.
 */
export const PASSTHROUGH_UNITS: Record<string, [string, string][]> = {
  'decomp/module-02/app-main.c': [['WINE_SetTimer', 'C2R_WINE_SetTimerCallerLayout']], // App_Main
  'decomp/module-02/timer-cb.c': [['WINE_SetTimer', 'C2R_WINE_SetTimerCallerLayout']] // TimerCB
}

/**
 * What the unit's DWARF declaration of each renamed reference must look like for the shim to still be needed
 * (parameter byte sizes).
 */
export const PASSTHROUGH_PROOF: Record<string, (params: number[]) => boolean> = {
  WINE_SetTimer: (p) => p.length === 3 && p[1] === 8 && p[2] !== 8
}
/**
 * host hooks by reference rename, applied in the listed units only and always (no DWARF proof: they are
 * not ABI repairs). The matched source and its ARM objects are untouched; the port's copy of the unit calls the
 * host function, which calls the original and may filter its result.
 *  - GetDpadFuncVal in DrawUI (its only caller in decomp/module-01/draw-special-popup.c): adaptive_controls' "hud_mask" hides the movement
 *    pad for keyboard and controller play (port/mods/input-host.c). SetTouchUIArea and Touch_Press keep the
 *    original value, as in 0.1.x, where the mask only changed the drawing.
 */
export const HOST_HOOK_UNITS: Record<string, [string, string][]> = {
  'decomp/module-01/draw-special-popup.c': [['GetDpadFuncVal', 'C2R_GetDpadFuncValHud']] // DrawUI
}
/** Selected definitions renamed to C2R_orig_<name> and wrapped by port/host (to observe their arguments). */
export const DEFINITION_WRAPS: string[] = [
  'KeyMakeRebirthSet',
  'TouchMakeRebirthSet',
  'DrawXionDead',
  'KeyXionDead',
  'TouchXionDead',
  'DrawDungeonMiniMap',
  'SetTouchUIArea',
  'ChangeScope',
  'Touch_Press',
  'DrawImageScale_MyInterpolation',
  'DrawMainMenuSubMenu',
  'KeyMainMenuSubmenu',
  'DrawTitleMenu',
  'NetOK'
]

/** Lua libraries the mods never open. Leaving them out
 * keeps DLL loading, shell commands and raw file access out of the exe, which is also what set off a false
 * virus alert on Windows for 0.2.0. */
export const LUA_UNUSED = new Set(['linit.c', 'loadlib.c', 'liolib.c', 'loslib.c', 'ldblib.c'])

/** Linker wraps for host guards around matched code (port/host/framebuffer-guard.c). */
export const LINK_WRAPS: string[] = ['-Wl,--wrap=MC_grpCreateOffScreenFrameBuffer']

/** How a narrow return is widened: sign/zero extension of a byte or halfword. */
export type Widen = 'movsbl' | 'movzbl' | 'movswl' | 'movzwl'

/**
 * Narrow-return definitions (sub-word return type), read from an object's DWARF (readelf --debug-dump=info).
 * AAPCS widens a sub-word return in the callee; i386 leaves %eax bits 8-31 (or 16-31) undefined, and many
 * matched callers declare these functions `int` (getCrossArea, FileOpen, IsCorrectFilePointer...). Each
 * selected one is renamed C2R_narrow_<name> and reached through a generated widening thunk (widen.S).
 */
interface Die {
  depth: number
  tag: string
  attrs: Map<string, string>
}

/** DIEs of `readelf --debug-dump=info -W` output, keyed by offset (insertion order = file order). */
function parseDies(readelf: string): Map<string, Die> {
  const dies = new Map<string, Die>()
  let current: Die | undefined
  for (const line of readelf.split('\n')) {
    const head = /^\s*<(\d+)><([0-9a-f]+)>: Abbrev Number: \d+ \((\w+)\)/.exec(line)
    if (head) {
      current = { depth: Number(head[1]), tag: head[3], attrs: new Map() }
      dies.set(head[2], current)
      continue
    }
    const attr = /^\s*<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s*(.*)$/.exec(line)
    if (attr && current) current.attrs.set(attr[1], attr[2].replace(/^\([\w\s]+\)\s*/, '').trim())
  }
  return dies
}

const dieRef = (value: string | undefined) =>
  value ? /<0x([0-9a-f]+)>/.exec(value)?.[1] : undefined
const dieName = (die: Die) => /([^\s:]+)$/.exec(die.attrs.get('DW_AT_name') ?? '')?.[1]

/** Byte size of a DWARF type (typedef/const/volatile followed; 0 if unknown). */
function typeSize(dies: Map<string, Die>, offset: string | undefined): number {
  let type = dies.get(offset ?? '')
  for (let hops = 0; type && hops < 16; hops++) {
    const size = type.attrs.get('DW_AT_byte_size')
    if (size) return Number(/^(0x[0-9a-f]+|\d+)/.exec(size)?.[1] ?? 0)
    type = /typedef|const|volatile/.test(type.tag)
      ? dies.get(dieRef(type.attrs.get('DW_AT_type')) ?? '')
      : undefined
  }
  return 0
}

/**
 * Prototyped external function declarations of one object (`DW_AT_declaration`), with their parameter byte
 * sizes. GCC emits one for every function the unit references, at -O0 and -O2 alike. Needs --dwarf-depth=3.
 */
export function declaredParams(readelf: string): Map<string, number[]> {
  const dies = parseDies(readelf)
  const result = new Map<string, number[]>()
  let open: number[] | undefined
  for (const die of dies.values()) {
    if (die.depth <= 1) open = undefined
    if (die.depth === 1 && die.tag === 'DW_TAG_subprogram') {
      const name = dieName(die)
      if (name && die.attrs.has('DW_AT_declaration') && die.attrs.has('DW_AT_prototyped')) {
        open = []
        result.set(name, open)
      }
    } else if (open && die.depth === 2 && die.tag === 'DW_TAG_formal_parameter')
      open.push(typeSize(dies, dieRef(die.attrs.get('DW_AT_type'))))
  }
  return result
}

/**
 * Which renames of a unit are still needed. A reference whose declaration no longer has the ARM-only shape
 * (the source now passes its arguments, or no longer calls it) is dropped and reported.
 */
export function liveShims(
  source: string,
  redefine: [string, string][],
  declared: Map<string, number[]>
): { keep: [string, string][]; stale: string[] } {
  const stale: string[] = []
  const keep = redefine.filter(([from]) => {
    const params = declared.get(from)
    if (params && PASSTHROUGH_PROOF[from](params)) return true
    stale.push(
      `${source}: ${from}(${params ? params.join(', ') : 'no declaration'}) no longer needs its port shim ` +
        '(dropped; remove it from PASSTHROUGH_UNITS)'
    )
    return false
  })
  // host hooks are not ABI repairs and need no proof; every pipeline (build, android, release) gets them.
  return { keep: [...keep, ...(HOST_HOOK_UNITS[source] ?? [])], stale }
}

/** One unit's external definitions and its calls through declarations (DWARF call sites, -O1 and up). */
export interface UnitCalls {
  defs: Map<string, number[]>
  /** params null: the declaration is unprototyped `()`. */
  calls: { caller: string; callee: string; params: number[] | null }[]
}

/** Read definitions and call sites from full-depth `readelf --debug-dump=info -W` output. */
export function unitCalls(readelf: string): UnitCalls {
  const dies = parseDies(readelf)
  const sigs = new Map<string, { name: string; params: number[]; die: Die }>()
  const sites: { caller: string | undefined; origin: string | undefined }[] = []
  const stack: string[] = []
  let open: number[] | undefined
  for (const [offset, die] of dies) {
    stack.length = die.depth
    stack[die.depth] = offset
    if (die.depth <= 1) open = undefined
    if (die.depth === 1 && die.tag === 'DW_TAG_subprogram') {
      open = []
      sigs.set(offset, { name: dieName(die) ?? '', params: open, die })
    } else if (open && die.depth === 2 && die.tag === 'DW_TAG_formal_parameter')
      open.push(typeSize(dies, dieRef(die.attrs.get('DW_AT_type'))))
    else if (die.tag === 'DW_TAG_call_site' || die.tag === 'DW_TAG_GNU_call_site')
      sites.push({
        caller: stack[1],
        origin: dieRef(die.attrs.get('DW_AT_call_origin') ?? die.attrs.get('DW_AT_abstract_origin'))
      })
  }
  const defs = new Map<string, number[]>()
  for (const sig of sigs.values())
    if (sig.die.attrs.has('DW_AT_external') && sig.die.attrs.has('DW_AT_low_pc'))
      defs.set(sig.name, sig.params)
  const calls: UnitCalls['calls'] = []
  for (const site of sites) {
    const origin = sigs.get(site.origin ?? '')
    const caller = sigs.get(site.caller ?? '')
    if (!origin || !caller || !origin.die.attrs.has('DW_AT_declaration')) continue
    calls.push({
      caller: caller.name,
      callee: origin.name,
      params: origin.die.attrs.has('DW_AT_prototyped') ? origin.params : null
    })
  }
  return { defs, calls }
}

/** A call whose declaration disagrees with the selected definition (stack and register ABIs differ here). */
export interface SiteFinding {
  object: string
  caller: string
  callee: string
  definedIn: string
  declared: number[] | null
  defined: number[]
  kinds: string[]
  calls: number
}

/**
 * Cross-unit call-signature scan over the port objects. Only live callers count (a caller must be a strong
 * text symbol of its object; donor copies are weakened). Kinds: fewer-args (the definition reads parameters
 * the call does not pass: the ARM pass-through class), wide#i (one side's parameter is 8 bytes and the other's
 * is not: a pointer passed as an int on LP64, or a long long layout like WINE_SetTimer's), width#i (another
 * size difference), narrow-param#i (the definition takes a sub-word parameter the caller passes as a word:
 * same on AAPCS and SysV), extra-args, unprototyped.
 */
export function scanSites(
  units: { object: string; strong: Set<string>; calls: UnitCalls }[]
): SiteFinding[] {
  const selected = new Map<string, { object: string; params: number[] }>()
  for (const u of units)
    for (const [name, params] of u.calls.defs)
      if (u.strong.has(name)) selected.set(name, { object: u.object, params })
  const findings = new Map<string, SiteFinding>()
  for (const u of units)
    for (const call of u.calls.calls) {
      const def = selected.get(call.callee)
      if (!u.strong.has(call.caller) || !def) continue
      const kinds: string[] = []
      if (!call.params) kinds.push('unprototyped')
      else {
        if (call.params.length < def.params.length) kinds.push('fewer-args')
        else if (call.params.length > def.params.length) kinds.push('extra-args')
        call.params.forEach((size, i) => {
          const want = def.params.at(i)
          if (want === undefined || want === size) return
          const kind =
            (want === 1 || want === 2) && size === 4
              ? 'narrow-param'
              : (want === 8) !== (size === 8)
                ? 'wide'
                : 'width'
          kinds.push(`${kind}#${String(i)}`)
        })
      }
      if (!kinds.length) continue
      const key = `${u.object}\0${call.caller}\0${call.callee}`
      const found = findings.get(key)
      if (found) found.calls++
      else
        findings.set(key, {
          object: u.object,
          caller: call.caller,
          callee: call.callee,
          definedIn: def.object,
          declared: call.params,
          defined: def.params,
          kinds,
          calls: 1
        })
    }
  return [...findings.values()].sort(
    (a, b) =>
      a.kinds[0].localeCompare(b.kinds[0]) ||
      a.callee.localeCompare(b.callee) ||
      a.object.localeCompare(b.object)
  )
}

export function narrowReturns(readelf: string): Map<string, Widen> {
  const dies = parseDies(readelf)
  const ref = dieRef
  const result = new Map<string, Widen>()
  for (const die of dies.values()) {
    if (
      die.tag !== 'DW_TAG_subprogram' ||
      !die.attrs.has('DW_AT_external') ||
      !die.attrs.has('DW_AT_low_pc')
    )
      continue
    let type = dies.get(ref(die.attrs.get('DW_AT_type')) ?? '')
    for (let hops = 0; type && hops < 16 && type.tag !== 'DW_TAG_base_type'; hops++)
      type = /typedef|const|volatile/.test(type.tag)
        ? dies.get(ref(type.attrs.get('DW_AT_type')) ?? '')
        : undefined
    if (!type) continue
    const size = Number(type.attrs.get('DW_AT_byte_size'))
    const encoding = Number(/^(\d+)/.exec(type.attrs.get('DW_AT_encoding') ?? '')?.[1])
    const signed = encoding === 5 || encoding === 6
    const name = dieName(die)
    if (!name || (size !== 1 && size !== 2)) continue
    result.set(name, size === 1 ? (signed ? 'movsbl' : 'movzbl') : signed ? 'movswl' : 'movzwl')
  }
  return result
}

/** Host target: the 32-bit milestone build, or the 64-bit build path (compiles once P4 lands). */
/** The version a build shows. Your own builds add "-dev". The first heading of port/app/changelog.inc is the same. */
export const PORT_VERSION = '0.3.5'

export type Arch = 'i386' | 'x86_64'

/**
 * Widening thunk per narrow definition: re-push 16 stack argument words (register arguments are untouched on
 * x86_64), call the narrow definition, widen the result as AAPCS does. The stack stays 16-byte aligned.
 */
export function widenThunks(narrow: Map<string, Widen>, arch: Arch = 'i386'): string {
  const lines = [
    '/* Generated by tools/src/port-build.ts: AAPCS-style widening of narrow returns. */',
    '.text'
  ]
  for (const [name, widen] of [...narrow].sort(([a], [b]) => a.localeCompare(b))) {
    const register = widen.endsWith('bl') ? '%al' : '%ax'
    lines.push(`.globl ${name}`, `.type ${name}, @function`, `${name}:`)
    if (arch === 'i386') {
      lines.push('  push %ebp', '  mov %esp, %ebp', '  sub $8, %esp')
      for (let word = 15; word >= 0; word--) lines.push(`  pushl ${8 + word * 4}(%ebp)`)
    } else {
      lines.push('  push %rbp', '  mov %rsp, %rbp')
      for (let word = 15; word >= 0; word--) lines.push(`  pushq ${16 + word * 8}(%rbp)`)
    }
    lines.push(`  call C2R_narrow_${name}`, `  ${widen} ${register}, %eax`, '  leave', '  ret')
    lines.push(`.size ${name}, .-${name}`)
  }
  lines.push('.section .note.GNU-stack,"",@progbits', '')
  return lines.join('\n')
}

const STT_FUNC = 2
const SHN_LORESERVE = 0xff00

/** Relink placement: which config unit provides each catalog function (tools/src/relink.ts step 3). */
export function selectUnits(
  units: ConfigUnit[],
  catalog: CatalogRow[],
  symtabs: ElfSymbol[][]
): Selection {
  const owner = new Map<string, number>()
  units.forEach((unit, index) => unit.functions.forEach((name) => owner.set(name, index)))
  const rows = [...catalog].sort((a, b) => Number(a.addr) - Number(b.addr))
  const moduleDefs = new Map<string, { unit: number; address: number }>()
  const placements: Placement[] = []
  const missing: string[] = []
  for (const row of rows) {
    const address = Number(row.addr)
    const name = row.names.find((n) => owner.has(n))
    if (!name) {
      missing.push(row.names[0])
      continue
    }
    const own = owner.get(name)!
    const hit = row.names.find((n) => moduleDefs.get(n)?.address === address)
    if (hit) {
      placements.push({ name: hit, addr: row.addr, unitIndex: moduleDefs.get(hit)!.unit })
      continue
    }
    const symbol = symtabs[own].find(
      (s) =>
        s.name === name && s.sectionIndex && s.sectionIndex < SHN_LORESERVE && s.type === STT_FUNC
    )
    if (!symbol) throw new Error(`Unit ${units[own].source} does not define ${name}`)
    placements.push({ name, addr: row.addr, unitIndex: own })
    const base = address - (symbol.value & ~1)
    for (const s of symtabs[own])
      if (
        s.sectionIndex === symbol.sectionIndex &&
        s.type === STT_FUNC &&
        s.binding !== 0 &&
        !moduleDefs.has(s.name)
      )
        moduleDefs.set(s.name, { unit: own, address: base + (s.value & ~1) })
  }
  const usedUnits = [...new Set(placements.map((p) => p.unitIndex))].sort((a, b) => a - b)
  const selectedBy = new Map(placements.map((p) => [p.name, p.unitIndex]))
  const extraDefs = new Map<number, string[]>()
  for (const i of usedUnits)
    for (const s of symtabs[i])
      if (
        s.type === STT_FUNC &&
        s.binding === 1 &&
        s.sectionIndex &&
        s.sectionIndex < SHN_LORESERVE
      )
        if (selectedBy.get(s.name) !== i) extraDefs.set(i, [...(extraDefs.get(i) ?? []), s.name])
  return { placements, usedUnits, extraDefs, missing }
}

/** Keep only source-selecting unit arguments; an NDK -I would shadow host libc (it is -idirafter). */
export function portUnitArgs(args: string[]): string[] {
  return args.filter((a) => /^-[DUw]/.test(a) || (a.startsWith('-I') && !a.includes('android-ndk')))
}

/** Host flags for matched units. ARM char is unsigned; retail relies on wrapping and null checks. */
export function matchedFlags(root: string, debug: boolean, arch: Arch = 'i386'): string[] {
  return [
    arch === 'i386' ? '-m32' : '-m64',
    debug ? '-O0' : '-O2',
    '-g',
    '-std=gnu90',
    '-fcommon',
    '-fPIC',
    '-funsigned-char',
    '-fno-strict-aliasing',
    '-fwrapv',
    '-fno-delete-null-pointer-checks',
    '-w',
    '-DC2R_PORT=1',
    '-include',
    join(root, 'port/host/shim.h'),
    '-idirafter',
    join(root, 'vendor/android-ndk-r10e/platforms/android-9/arch-arm/usr/include')
  ]
}

interface Job {
  source: string
  object: string
  args: string[]
  weaken: string[]
  redefine: [string, string][]
  selected: string[]
}

function sha(text: string): string {
  return createHash('sha256').update(text).digest('hex').slice(0, 16)
}

async function runJobs<T>(
  items: T[],
  jobs: number,
  work: (item: T) => Promise<void>
): Promise<void> {
  let next = 0
  await Promise.all(
    Array.from({ length: Math.min(jobs, items.length) }, async () => {
      while (next < items.length) await work(items[next++])
    })
  )
}

function exec(cmd: string, args: string[], cwd: string): Promise<string> {
  return new Promise((resolve, reject) => {
    const child = spawn('nice', ['-n', '19', cmd, ...args], {
      cwd,
      stdio: ['ignore', 'pipe', 'pipe']
    })
    let err = ''
    child.stderr.on('data', (d: Buffer) => (err += d.toString()))
    child.stdout.on('data', (d: Buffer) => (err += d.toString()))
    child.on('close', (code) =>
      code === 0 ? resolve(err) : reject(new Error(`${cmd} ${args.join(' ')}\n${err}`))
    )
  })
}

function newer(output: string, inputs: string[], stamp: string): boolean {
  if (!existsSync(output) || !existsSync(output + '.flags')) return false
  if (readFileSync(output + '.flags', 'utf8') !== stamp) return false
  const t = statSync(output).mtimeMs
  return inputs.every((i) => statSync(i).mtimeMs <= t)
}

/** Build directory: out/port/{release,debug} for i386 (the milestone paths), out/port/x86_64-* otherwise. */
export function portDir(
  root: string,
  debug: boolean,
  arch: Arch = 'i386',
  sanitize = false
): string {
  const mode = debug ? 'debug' : 'release'
  return join(
    root,
    'out/port',
    (arch === 'i386' ? mode : `${arch}-${mode}`) + (sanitize ? '-asan' : '')
  )
}

/** `--sanitize`: ASan + UBSan on the matched units and the host (output in a separate `-asan` directory). */
export const SANITIZE_FLAGS = [
  '-fsanitize=address,undefined',
  '-fsanitize-recover=address',
  '-fno-omit-frame-pointer'
]

/**
 * SDL backend for an arch: SDL3 (port/host/backend-sdl3.c, plus the launcher window in port/launcher, which
 * needs SDL3's file dialog and process API) if that library exists for the word size, else SDL2
 * (port/host/backend-sdl.c, no launcher window), else none (headless only). `prefer` 2 (`C2R_PORT_SDL=2`)
 * picks SDL2 first.
 */
export function sdlBackend(
  arch: Arch,
  has: (arch: Arch, library: string) => boolean,
  prefer: 2 | 3 = 3
): { version: 2 | 3; lib: string } | undefined {
  const sdl2 = has(arch, 'libSDL2-2.0.so.0')
    ? ({ version: 2, lib: '-l:libSDL2-2.0.so.0' } as const)
    : undefined
  const sdl3 = has(arch, 'libSDL3.so.0')
    ? ({ version: 3, lib: '-l:libSDL3.so.0' } as const)
    : undefined
  return prefer === 2 ? (sdl2 ?? sdl3) : (sdl3 ?? sdl2)
}

/** What to tell somebody whose build has no launcher window; undefined when it has one. */
export function sdlNote(arch: Arch, version: 2 | 3 | undefined): string | undefined {
  if (version === 3) return undefined
  const bits = arch === 'i386' ? '32-bit' : '64-bit'
  return (
    `note: no ${bits} SDL3 found, so this build has no launcher${version === 2 ? '' : ' and no window'}.\n` +
    `      install it (Arch: ${arch === 'i386' ? 'lib32-sdl3' : 'sdl3'}) and run port:build again` +
    (arch === 'i386'
      ? ',\n      or use the 64-bit build: pnpm port:build --arch x86_64, then pnpm port:run --arch x86_64'
      : '')
  )
}

/** What the port links besides SDL. Checked before the build, because the linker only complains after it. */
const NEEDED_LIBRARIES = ['libc.so.6', 'libgcc_s.so.1', 'libz.so', 'libfreetype.so']

/** What's missing to build for a word size, and what to install; undefined when everything is there. */
export function missingLibraries(
  arch: Arch,
  has: (arch: Arch, library: string) => boolean
): string | undefined {
  const missing = NEEDED_LIBRARIES.filter((library) => !has(arch, library))
  if (!missing.length) return undefined
  return arch === 'i386'
    ? `the 32-bit build needs 32-bit libraries, and gcc can't find: ${missing.join(', ')}\n` +
        '  install them (Arch, with multilib on: lib32-glibc lib32-gcc-libs lib32-zlib lib32-freetype2),\n' +
        '  or use the 64-bit build: pnpm port:build --arch x86_64'
    : `gcc can't find: ${missing.join(', ')}\n  install zlib and FreeType with their development files`
}

/** Whether gcc finds this shared library for the word size (it knows every distribution's library folders). */
function hostLibrary(arch: Arch, library: string): boolean {
  const flag = arch === 'i386' ? '-m32' : '-m64'
  const found = spawnSync('gcc', [flag, `-print-file-name=${library}`], { encoding: 'utf8' })
  const path = found.status === 0 ? found.stdout.trim() : ''
  if (!path.startsWith('/') || !existsSync(path)) return false
  // gcc -m32 also looks in the 64-bit folders: byte 4 of an ELF file is its word size (1 = 32, 2 = 64).
  return readFileSync(path)[4] === (arch === 'i386' ? 1 : 2)
}

/** Warnings that change meaning between ILP32 and LP64 (counted by build --skip-layout-asserts). */
export const WORD_SIZE_WARNINGS = [
  'pointer-to-int-cast',
  'int-to-pointer-cast',
  'int-conversion',
  'incompatible-pointer-types',
  'builtin-declaration-mismatch',
  'format'
]

/** One compile failure: the unit and its compiler `error:` (or counted `warning:`) lines. */
export interface CompileFailure {
  source: string
  errors: string[]
}

/**
 * Group compile errors by cause: the message with quoted identifiers and numbers masked. Sorted by the number
 * of units hit, then occurrences.
 */
export function errorBuckets(
  failures: CompileFailure[]
): { cause: string; units: number; count: number; example: string }[] {
  const buckets = new Map<string, { units: Set<string>; count: number; example: string }>()
  for (const failure of failures)
    for (const line of failure.errors) {
      const message = /\b(?:error|warning): (.*)$/.exec(line)?.[1] ?? line
      const cause = message
        .replace(/‘[^’]*’|'[^']*'/g, "'_'")
        .replace(/\b\d+\b/g, 'N')
        .replace(/\s*\[-W[^\]]+\]$/, '')
      const bucket = buckets.get(cause) ?? { units: new Set(), count: 0, example: line }
      bucket.units.add(failure.source)
      bucket.count++
      buckets.set(cause, bucket)
    }
  return [...buckets]
    .map(([cause, b]) => ({ cause, units: b.units.size, count: b.count, example: b.example }))
    .sort((a, b) => b.units - a.units || b.count - a.count || a.cause.localeCompare(b.cause))
}

/**
 * Game definitions that collide with a host library's exports. The matched source carries its own zlib
 * (inflate*, adler32, crc32...): left global, the host's APK reader and PNG writer and FreeType's gzip code
 * bind to the game's copy instead of the system libz. That only works while both z_stream layouts agree
 * (i386); on x86_64 the font fails to load. The build renames each collision to C2R_game_<name> in every
 * matched object (definitions and references alike), so the game keeps its own copy and the host gets the
 * system library.
 */
export function hostCollisions(gameDefs: Iterable<string>, hostExports: Set<string>): string[] {
  // The JNI entry points are the host's way in; they must keep their names.
  return [...new Set(gameDefs)].filter((n) => hostExports.has(n) && !/^(JNI_|Java_)/.test(n)).sort()
}

/** Defined dynamic symbols of the host libraries the game code could bind to (per word size). */
function hostLibraryExports(arch: Arch): Set<string> {
  const m = arch === 'i386' ? '-m32' : '-m64'
  const names = new Set<string>()
  for (const lib of ['libz.so.1', 'libfreetype.so.6', 'libc.so.6', 'libm.so.6']) {
    const path = execFileSync('gcc', [m, `-print-file-name=${lib}`], { encoding: 'utf8' }).trim()
    if (!path.startsWith('/')) continue
    const listing = spawnSync('nm', ['-D', '--defined-only', path], {
      encoding: 'utf8',
      maxBuffer: 64 * 1024 * 1024
    }).stdout
    for (const line of listing.split('\n')) {
      const name = line.trim().split(/\s+/)[2]?.replace(/@.*$/, '')
      if (name) names.add(name)
    }
  }
  return names
}

/** The pictures and fonts the launcher embeds with .incbin: a new one has to rebuild it, like a changed header. */
export function embeddedFiles(root: string): string[] {
  return ['port/launcher', 'port/launcher/fonts'].flatMap((dir) =>
    readdirSync(join(root, dir))
      .filter((name) => /\.(png|ttf)$/.test(name))
      .map((name) => join(root, dir, name))
  )
}

function headerInputs(root: string, tree: string): string[] {
  const dir = join(tree, 'decomp/include')
  return [
    join(root, 'port/host/shim.h'),
    ...readdirSync(dir)
      .filter((n) => n.endsWith('.h'))
      .map((n) => join(dir, n)),
    // decomp/module-28/inflate.c includes the zlib sources and headers from its directory.
    ...readdirSync(join(tree, 'decomp/module-28/zlib'))
      .filter((n) => /\.[ch]$/.test(n))
      .map((n) => join(tree, 'decomp/module-28/zlib', n))
  ]
}

export async function build(
  root: string,
  options: {
    debug: boolean
    jobs: number
    arch?: Arch
    skipLayoutAsserts?: boolean
    tree?: string
    sanitize?: boolean
  }
): Promise<void> {
  const arch = options.arch ?? 'i386'
  // The matched tree (decomp/, out/relink/units, and the build output) may be a private copy;
  // port/host, port/recovered/, vendor/ and the replays always come from the repository root.
  const tree = options.tree ?? root
  const out = options.skipLayoutAsserts
    ? portDir(tree, options.debug, arch) + '-noasserts'
    : portDir(tree, options.debug, arch, options.sanitize)
  const sanitize = options.sanitize ? SANITIZE_FLAGS : []
  // Debug info names every source file; without this a build you share carries your home folder's name.
  const prefixMap = [...new Set([root, tree])].map((dir) => `-ffile-prefix-map=${dir}=.`)
  const unitsDir = join(tree, 'out/relink/units')
  if (!existsSync(unitsDir))
    throw new Error(`${unitsDir} is missing: run \`pnpm decomp:relink\` first`)
  mkdirSync(join(out, 'objs'), { recursive: true })
  mkdirSync(join(out, 'host'), { recursive: true })
  const config = JSON.parse(readFileSync(join(tree, 'decomp/config.json'), 'utf8')) as {
    units: ConfigUnit[]
  }
  const catalog = JSON.parse(readFileSync(join(tree, 'decomp/catalog.json'), 'utf8')) as {
    functions: CatalogRow[]
  }
  const symtabs = config.units.map((_, i) => {
    const elf = new ArmElf(readFileSync(join(unitsDir, `${String(i).padStart(3, '0')}.o`)))
    return elf.symbols(elf.section('.symtab'))
  })
  const sel = selectUnits(config.units, catalog.functions, symtabs)
  const libgcc = new Set(LIBGCC_UNITS)
  if (spawnSync('gcc', ['--version']).error) throw new Error('gcc is missing: install it first')
  const missing = missingLibraries(arch, hostLibrary)
  if (missing) throw new Error(missing)
  const sdl = sdlBackend(arch, hostLibrary, process.env.C2R_PORT_SDL === '2' ? 2 : 3)
  const collisions = hostCollisions(
    sel.usedUnits
      .filter((i) => !libgcc.has(config.units[i].source))
      .flatMap((i) =>
        symtabs[i]
          .filter((s) => s.binding !== 0 && s.sectionIndex && s.sectionIndex < SHN_LORESERVE)
          .map((s) => s.name)
      ),
    hostLibraryExports(arch)
  )
  // Diagnostic only: hide the 32-bit struct-layout asserts to see the next layer of 64-bit errors. Such a
  // build never links (a failed layout assert is a real layout difference).
  const flags = options.skipLayoutAsserts
    ? [
        ...matchedFlags(root, options.debug, arch).filter((f) => f !== '-w'),
        ...prefixMap,
        '-D_Static_assert(condition,message)=',
        ...WORD_SIZE_WARNINGS.map((w) => `-W${w}`)
      ]
    : [...matchedFlags(root, options.debug, arch), ...prefixMap, ...sanitize]
  const warnings: CompileFailure[] = []
  const headers = headerInputs(root, tree)
  const jobs: Job[] = []
  for (const i of sel.usedUnits) {
    const unit = config.units[i]
    if (libgcc.has(unit.source)) continue
    const source = SOURCE_SWAPS[unit.source] ?? unit.source
    const tag = `${String(i).padStart(3, '0')}-${basename(source, '.c')}`
    jobs.push({
      source,
      object: join(out, 'objs', tag + '.o'),
      args: portUnitArgs(unit.args ?? []).map((a) =>
        a.startsWith('-Idecomp/') ? `-I${join(tree, a.slice(2))}` : a
      ),
      weaken: [...(sel.extraDefs.get(i) ?? []), ...INTERPOSED],
      redefine: PASSTHROUGH_UNITS[source] ?? [],
      selected: sel.placements.filter((p) => p.unitIndex === i).map((p) => p.name)
    })
  }
  for (const n of readdirSync(join(tree, 'decomp/data')).sort())
    if (/^module-\d\d\.c$/.test(n))
      jobs.push({
        source: `decomp/data/${n}`,
        object: join(out, 'objs', `data-${basename(n, '.c')}.o`),
        args: [],
        weaken: [],
        redefine: [],
        selected: []
      })
  let compiled = 0
  const started = Date.now()
  const narrow = new Map<string, Widen>()
  const staleSites: string[] = []
  const failures: CompileFailure[] = []
  await runJobs(jobs, options.jobs, async (job) => {
    const raw = job.object.replace(/\.o$/, '.raw.o')
    const stamp = sha(
      JSON.stringify([
        flags,
        job.args,
        job.weaken,
        job.redefine,
        job.selected,
        DEFINITION_WRAPS,
        collisions,
        'weaken-renamed',
        HOST_HOOK_UNITS[job.source] ?? []
      ])
    )
    const editsFile = job.object.replace(/\.o$/, '.edits.json')
    if (!newer(job.object, [join(tree, job.source), ...headers], stamp) || !existsSync(editsFile)) {
      try {
        const args = options.skipLayoutAsserts ? job.args.filter((a) => a !== '-w') : job.args
        const log = await exec(
          'gcc',
          [...flags, ...args, '-c', join(tree, job.source), '-o', raw],
          root
        )
        const kinds = new RegExp(`warning: .*\\[-W(${WORD_SIZE_WARNINGS.join('|')})\\]$`)
        const hits = log.split('\n').filter((l) => kinds.test(l))
        if (hits.length) warnings.push({ source: job.source, errors: hits })
      } catch (error) {
        const text = error instanceof Error ? error.message : String(error)
        failures.push({
          source: job.source,
          errors: text.split('\n').filter((l) => /: (fatal )?error: /.test(l))
        })
        return
      }
      const dwarf = await exec('readelf', ['--debug-dump=info', '--dwarf-depth=3', '-W', raw], root)
      const shims = liveShims(job.source, job.redefine, declaredParams(dwarf))
      const mine = [...narrowReturns(dwarf)].filter(([name]) => job.selected.includes(name))
      const wraps = DEFINITION_WRAPS.filter((n) => job.selected.includes(n)).map(
        (n): [string, string] => [n, `C2R_orig_${n}`]
      )
      const edits = [
        // objcopy renames before it weakens, so a renamed donor copy is weakened by its new name.
        ...job.weaken.flatMap((n) => ['-W', collisions.includes(n) ? `C2R_game_${n}` : n]),

        ...[
          ...shims.keep,
          ...wraps,
          ...collisions.map((n): [string, string] => [n, `C2R_game_${n}`]),
          ...mine.map(([n]): [string, string] => [n, `C2R_narrow_${n}`])
        ].flatMap(([from, to]) => ['--redefine-sym', `${from}=${to}`])
      ]
      await exec('objcopy', [...edits, raw, job.object], root)
      writeFileSync(editsFile, JSON.stringify({ narrow: mine, stale: shims.stale }))
      writeFileSync(job.object + '.flags', stamp)
      compiled++
    }
    const recorded = JSON.parse(readFileSync(editsFile, 'utf8')) as {
      narrow: [string, Widen][]
      stale: string[]
    }
    for (const [name, widen] of recorded.narrow) narrow.set(name, widen)
    staleSites.push(...recorded.stale)
  })
  if (failures.length) {
    failures.sort((a, b) => a.source.localeCompare(b.source))
    const buckets = errorBuckets(failures)
    writeFileSync(
      join(out, 'build.json'),
      JSON.stringify(
        {
          arch,
          debug: options.debug,
          units: jobs.length,
          failed: failures.length,
          buckets,
          failures,
          wordSizeBuckets: errorBuckets(warnings),
          wordSizeWarnings: warnings
        },
        null,
        1
      )
    )
    throw new Error(
      `${arch}: ${String(failures.length)}/${String(jobs.length)} units fail to compile ` +
        `(${String(jobs.length - failures.length)} ok); top causes:\n` +
        buckets
          .slice(0, 12)
          .map((b) => `  ${String(b.units)} units, ${String(b.count)}x: ${b.cause}`)
          .join('\n') +
        `\nfull list: ${join(out, 'build.json')}`
    )
  }
  for (const line of staleSites.sort()) console.log(`stale port shim: ${line}`)
  if (options.skipLayoutAsserts) {
    const buckets = errorBuckets(warnings)
    writeFileSync(join(out, 'warnings.json'), JSON.stringify({ arch, buckets, warnings }, null, 1))
    console.log(
      `${arch}: all ${String(jobs.length)} units compile with layout asserts hidden (not linked); ` +
        `${String(warnings.length)} units have ${String(warnings.reduce((n, w) => n + w.errors.length, 0))} word-size warnings:\n` +
        buckets
          .slice(0, 12)
          .map((b) => `  ${String(b.units)} units, ${String(b.count)}x: ${b.cause}`)
          .join('\n')
    )
    return
  }
  writeFileSync(join(out, 'host', 'widen.S'), widenThunks(narrow, arch))
  // Host: port/host, the launcher (port/launcher: importer and settings always, its window with SDL3 only),
  // the mod loader and the recovered Java-side DrawText planner (pure C, no SDL).
  const sdlSource = sdl?.version === 3 ? 'backend-sdl3.c' : sdl ? 'backend-sdl.c' : ''
  const hostSources = [
    ...readdirSync(join(root, 'port/host'))
      .filter((n) => n.endsWith('.c') && (!/^backend-sdl/.test(n) || n === sdlSource))
      .map((n) => `port/host/${n}`),
    ...readdirSync(join(root, 'port/launcher'))
      .filter((n) => n.endsWith('.c'))
      .map((n) => `port/launcher/${n}`),
    // the app shell (port/app: save archives, one-time import, mods.dat, news; port/app/app.h).
    ...(existsSync(join(root, 'port/app'))
      ? readdirSync(join(root, 'port/app'))
          .filter((n) => n.endsWith('.c'))
          .map((n) => `port/app/${n}`)
      : []),
    // the mod loader and every offline built-in native mod.
    ...readdirSync(join(root, 'port/mods'))
      .filter((n) => n.endsWith('.c'))
      .map((n) => `port/mods/${n}`),
    ...offlineNativeModSources,
    // The engine's vendored Lua for the script built-ins.
    ...readdirSync(join(root, 'port/lua'))
      .filter((n) => n.endsWith('.c') && !LUA_UNUSED.has(n))
      .sort()
      .map((n) => `port/lua/${n}`),
    'port/recovered/text-paint.c',
    'port/recovered/text-style.c',
    'port/recovered/text-width.c'
  ]
  const m = arch === 'i386' ? '-m32' : '-m64'
  const hostFlags = [
    m,
    ...prefixMap,
    '-O2',
    '-g',
    '-std=gnu11',
    '-fPIE',
    '-Wall',
    '-Wextra',
    '-Wno-unused-parameter',
    '-Werror',
    '-D_GNU_SOURCE',
    `-DC2R_HOST_SDL=${String(sdl?.version ?? 0)}`,
    `-DC2R_RELEASE_VERSION="${PORT_VERSION}-dev"`,
    '-DC2R_LAUNCHER=1',
    // port/host/layout.c: gEntity behind a zeroed guard, as retail's never-written ppStr4 tail
    '-DC2R_ENTITY_GUARD=1',
    '-Iport/host',
    '-Iport/launcher',
    '-Iport/app',
    ...(existsSync(join(root, 'port/app')) ? ['-DC2R_APP_SHELL=1'] : []),
    '-Iport/recovered',
    '-Ithird_party/lua/src',
    '-I/usr/include/freetype2',
    '-idirafter',
    join(root, 'vendor/android-ndk-r10e/platforms/android-9/arch-arm/usr/include'),
    '-include',
    join(root, 'port/host/shim.h'),
    ...sanitize
  ]
  const hostHeaders = [
    ...['port/host', 'port/launcher', 'port/mods', 'mods/api', 'port/app'].flatMap((dir) =>
      (existsSync(join(root, dir)) ? readdirSync(join(root, dir)) : [])
        .filter((n) => n.endsWith('.h') || n.endsWith('.inc'))
        .map((n) => join(root, dir, n))
    ),
    ...embeddedFiles(root),
    // microui-unit.c includes the vendored source.
    join(root, 'port/launcher/third_party/microui/microui.c'),
    join(root, 'port/launcher/third_party/microui/microui.h')
  ]
  const hostObjects: string[] = []
  await runJobs(hostSources, options.jobs, async (source) => {
    const modId = /^mods\/builtin\/([a-z0-9_]+)\//.exec(source)?.[1]
    const object = join(out, 'host', (modId ? `mod-${modId}` : basename(source, '.c')) + '.o')
    hostObjects.push(object)
    const stamp = sha(JSON.stringify(hostFlags))
    if (newer(object, [join(root, source), ...hostHeaders], stamp)) return
    await exec('gcc', [...hostFlags, '-c', source, '-o', object], root)
    writeFileSync(object + '.flags', stamp)
  })
  const widenObject = join(out, 'host', 'widen.o')
  await exec('gcc', [m, '-c', join(out, 'host', 'widen.S'), '-o', widenObject], root)
  hostObjects.push(widenObject)
  const program = join(out, 'chroisen2-port')
  const libs = ['-lfreetype', '-lz', '-lm', ...(sdl ? [sdl.lib] : [])]
  await exec(
    'gcc',
    [
      m,
      ...sanitize,
      '-pie',
      '-o',
      program,
      ...hostObjects.sort(),
      ...jobs.map((j) => j.object),
      ...LINK_WRAPS,
      ...libs
    ],
    root
  )
  const report = {
    program,
    arch,
    backend: sdl ? `sdl${String(sdl.version)}+headless` : 'headless',
    debug: options.debug,
    placements: sel.placements.length,
    gameFunctions: sel.placements.filter((p) => !libgcc.has(config.units[p.unitIndex].source))
      .length,
    matchedUnits: jobs.length - 25,
    dataObjects: 25,
    weakenedPerUnit: Object.fromEntries(
      [...sel.extraDefs].map(([k, v]) => [config.units[k].source, v])
    ),
    interposed: INTERPOSED,
    passthroughUnits: PASSTHROUGH_UNITS,
    definitionWraps: DEFINITION_WRAPS,
    staleShims: staleSites,
    renamedHostCollisions: collisions,
    widenedReturns: Object.fromEntries([...narrow].sort()),
    missing: sel.missing,
    compiled,
    seconds: Math.round((Date.now() - started) / 1000)
  }
  writeFileSync(join(out, 'build.json'), JSON.stringify(report, null, 1))
  console.log(
    `port: ${report.gameFunctions} game functions (of ${report.placements}) from ${report.matchedUnits} units + 25 data objects ` +
      `(${compiled} recompiled, ${report.seconds}s), backend ${report.backend} -> ${program}`
  )
  const note = sdlNote(arch, sdl?.version)
  if (note) console.log(note)
}

export interface ReplayLine {
  kind: 'shot' | 'hash'
  name: string
  value: string
  tick: number
}

/** Parse the host's `shot <path> tick N adler32 X` and `hash <file> <n> B adler32 X at tick N` lines. */
export function parseReplay(stdout: string): ReplayLine[] {
  const lines: ReplayLine[] = []
  for (const line of stdout.split('\n')) {
    const shot = /^shot (\S+) tick (\d+) adler32 ([0-9a-f]+)$/.exec(line)
    if (shot)
      lines.push({
        kind: 'shot',
        name: basename(shot[1], '.png'),
        value: shot[3],
        tick: Number(shot[2])
      })
    const hash = /^hash (\S+) (\d+) B adler32 ([0-9a-f]+) at tick (\d+)$/.exec(line)
    if (hash)
      lines.push({
        kind: 'hash',
        name: hash[1],
        value: `${hash[2]}:${hash[3]}`,
        tick: Number(hash[4])
      })
  }
  return lines
}

/** Milestone-1 acceptance: the SAVE button rewrites save0.dat, and the second process reads that file. */
export function checkReplay(first: ReplayLine[], second: ReplayLine[]): string[] {
  const failures: string[] = []
  const saves1 = first.filter((l) => l.kind === 'hash' && l.name === 'save0.dat')
  const saves2 = second.filter((l) => l.kind === 'hash' && l.name === 'save0.dat')
  if (saves1.length < 2) failures.push('part 1 must hash save0.dat before and after SAVE')
  else if (saves1[saves1.length - 2].value === saves1[saves1.length - 1].value)
    failures.push('part 1: SAVE did not change save0.dat')
  if (saves2.length < 1 || saves1.length < 1)
    failures.push('part 2 must hash save0.dat before loading')
  else if (saves2[0].value !== saves1[saves1.length - 1].value)
    failures.push('part 2: save0.dat is not the file part 1 saved')
  const shots = second.filter((l) => l.kind === 'shot')
  if (shots.length < 2 || shots[shots.length - 1].value === shots[shots.length - 2].value)
    failures.push('part 2: the reloaded field did not render')
  return failures
}

/**
 * Host arguments for one replay part. `--sdl` plays it through the SDL window in real time (synthetic SDL
 * input, focus-less window, renderer readback of the last frame); needs DISPLAY or WAYLAND_DISPLAY.
 */
export function replayArgs(script: string, saves: string, outDir: string, sdl: boolean): string[] {
  const base = ['--saves', saves, '--out', outDir]
  if (!sdl) return ['--script', script, ...base]
  const shot = join(outDir, `${basename(script, '.txt')}-window.bmp`)
  return ['--sdl-script', script, '--sdl-no-input', '--sdl-shot', shot, ...base]
}

function replay(
  root: string,
  debug: boolean,
  outDir: string,
  arch: Arch,
  tree: string,
  sdl = false,
  sanitize = false
): void {
  const program = join(portDir(tree, debug, arch, sanitize), 'chroisen2-port')
  if (!existsSync(program)) throw new Error(`${program} is missing: run port:build first`)
  const saves = join(outDir, 'saves')
  rmSync(saves, { recursive: true, force: true })
  mkdirSync(outDir, { recursive: true })
  const parts = ['port/replays/m1-new-game.txt', 'port/replays/m1-reload.txt'].map((script) => {
    const run = spawnSync(
      'nice',
      ['-n', '19', program, ...replayArgs(script, saves, outDir, sdl)],
      {
        cwd: root,
        encoding: 'utf8',
        maxBuffer: 64 * 1024 * 1024
      }
    )
    if (run.status !== 0 || /\*\*\* signal/.test(run.stderr))
      throw new Error(`${script}: exit ${String(run.status)}\n${run.stderr.slice(-2000)}`)
    return {
      script,
      lines: parseReplay(run.stdout),
      stderr: run.stderr.split('\n').filter(Boolean)
    }
  })
  const failures = checkReplay(parts[0].lines, parts[1].lines)
  const receipt = { program, debug, sdl, outDir, parts, failures, pass: failures.length === 0 }
  writeFileSync(join(outDir, 'replay.json'), JSON.stringify(receipt, null, 1))
  for (const part of parts)
    for (const line of part.lines)
      console.log(`${line.kind} ${line.name} ${line.value} (tick ${String(line.tick)})`)
  console.log(
    failures.length
      ? `FAIL: ${failures.join('; ')}`
      : `PASS: replay receipt ${join(outDir, 'replay.json')}`
  )
  if (failures.length) process.exitCode = 1
}

/** Mulberry32: a small seeded generator, so a soak script is reproducible from its seed. */
function seeded(seed: number): () => number {
  let state = seed >>> 0
  return () => {
    state = (state + 0x6d2b79f5) >>> 0
    let t = state
    t = Math.imul(t ^ (t >>> 15), t | 1)
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61)
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}

/**
 * Seeded random play after the m1 reload prefix (LOAD GAME -> SLOT1): d-pad holds, attack/talk taps, random
 * taps, SKIP and Back, with a shot every 50 actions.
 */
export function soakScript(seed: number, steps: number, prefix: string): string {
  const random = seeded(seed)
  const pick = (n: number) => Math.floor(random() * n)
  const lines = prefix
    .split('\n')
    .filter((l) => l && !l.startsWith('#') && !l.startsWith('shot') && !l.startsWith('hash'))
  const dpad = [
    [113, 435],
    [169, 375],
    [113, 310],
    [56, 375]
  ]
  for (let i = 0; i < steps; i++) {
    const r = random()
    if (r < 0.45) {
      const [x, y] = dpad[pick(4)]
      lines.push(`hold ${String(x)} ${String(y)} ${String(5 + pick(56))}`)
    } else if (r < 0.65) lines.push('tap 730 410')
    else if (r < 0.85) lines.push(`tap ${String(pick(800))} ${String(pick(480))}`)
    else if (r < 0.92) lines.push('tap 765 20')
    else lines.push('back')
    lines.push(`tick ${String(2 + pick(39))}`)
    if (i % 50 === 49) lines.push(`shot soak-${String(i + 1).padStart(5, '0')}`)
  }
  lines.push('hash save0.dat')
  return lines.join('\n') + '\n'
}

/**
 * Cross-build determinism check: the same seeded soak on the -O2 and -O0 builds must exit cleanly and give
 * identical shots and saves. Divergence points at undefined behaviour the native build reaches.
 */
function soak(
  root: string,
  seed: number,
  steps: number,
  outDir: string,
  arch: Arch,
  tree: string
): void {
  const saves0 = join(outDir, 'base-saves')
  rmSync(outDir, { recursive: true, force: true })
  mkdirSync(outDir, { recursive: true })
  const script = join(outDir, `soak-${String(seed)}.txt`)
  writeFileSync(
    script,
    soakScript(seed, steps, readFileSync(join(root, 'port/replays/m1-reload.txt'), 'utf8'))
  )
  const results = (['release', 'debug'] as const).map((mode) => {
    const program = join(portDir(tree, mode === 'debug', arch), 'chroisen2-port')
    if (!existsSync(program))
      throw new Error(`${program} is missing: run port:build${mode === 'debug' ? ' --debug' : ''}`)
    const dir = join(outDir, mode)
    const saves = join(dir, 'saves')
    mkdirSync(saves, { recursive: true })
    const run = (file: string, savesDir: string) =>
      spawnSync(
        'nice',
        ['-n', '19', program, '--script', file, '--saves', savesDir, '--out', dir],
        {
          cwd: root,
          encoding: 'utf8',
          maxBuffer: 64 * 1024 * 1024
        }
      )
    if (!existsSync(join(saves0, 'save0.dat'))) {
      mkdirSync(saves0, { recursive: true })
      const base = run('port/replays/m1-new-game.txt', saves0)
      if (base.status !== 0) throw new Error(`m1-new-game: exit ${String(base.status)}`)
    }
    for (const name of readdirSync(saves0))
      writeFileSync(join(saves, name), readFileSync(join(saves0, name)))
    const started = Date.now()
    const result = run(script, saves)
    return {
      mode,
      status: result.status,
      crashed: /\*\*\* signal/.test(result.stderr),
      lines: parseReplay(result.stdout),
      seconds: Math.round((Date.now() - started) / 1000)
    }
  })
  const [a, b] = results
  const same =
    JSON.stringify(a.lines.map((l) => l.value)) === JSON.stringify(b.lines.map((l) => l.value))
  const pass =
    a.status === 0 && b.status === 0 && !a.crashed && !b.crashed && same && a.lines.length > 0
  const receipt = { seed, steps, script, pass, identical: same, results }
  writeFileSync(join(outDir, 'soak.json'), JSON.stringify(receipt, null, 1))
  console.log(
    `soak seed ${String(seed)}, ${String(steps)} actions: ` +
      results
        .map(
          (r) =>
            `${r.mode} exit ${String(r.status)}${r.crashed ? ' CRASH' : ''} ${String(r.seconds)}s`
        )
        .join(', ') +
      `; -O2 vs -O0 ${same ? 'identical' : 'DIVERGE'} (${String(a.lines.length)} shots/hashes) -> ${pass ? 'PASS' : 'FAIL'}`
  )
  if (!pass) process.exitCode = 1
}

/** One `--testapi` JSON line: every line that starts with `{` and has an `ev` field. */
export interface TestapiEvent {
  ev: string
  [field: string]: unknown
}

export function parseTestapi(stdout: string): TestapiEvent[] {
  const events: TestapiEvent[] = []
  for (const line of stdout.split('\n')) {
    if (!line.startsWith('{')) continue
    try {
      const value = JSON.parse(line) as unknown
      if (value && typeof value === 'object' && typeof (value as TestapiEvent).ev === 'string')
        events.push(value as TestapiEvent)
    } catch {
      /* a game log line that happens to start with a brace */
    }
  }
  return events
}

export function scopedCommand(
  program: string,
  args: string[],
  timeoutSeconds: number,
  systemd = existsSync('/usr/bin/systemd-run')
): [string, string[]] {
  const tail = [
    'nice',
    '-n',
    '19',
    'timeout',
    '-s',
    'KILL',
    String(timeoutSeconds),
    program,
    ...args
  ]
  return systemd
    ? ['systemd-run', ['--user', '--scope', '-q', '-p', 'MemoryMax=2G', ...tail]]
    : [tail[0], tail.slice(1)]
}

/** Replay rows compared without their output folder: kind, name, value and tick. */
export function replayRowKey(line: ReplayLine): string {
  return `${line.kind} ${line.name} ${line.value} ${String(line.tick)}`
}

/** testapi-demo.txt acceptance: every command answered ok, the warp arrived, the edits read back, restore rewound. */
export function checkTestapiDemo(events: TestapiEvent[], exitCode: number | null): string[] {
  const failures: string[] = []
  const errors = events.filter((e) => e.ev === 'err')
  if (errors.length) failures.push(`command errors: ${JSON.stringify(errors)}`)
  const waits = events.filter((e) => e.ev === 'wait')
  if (waits.length < 2 || waits.some((w) => w.ok !== true))
    failures.push(`wait-until: expected all ok, got ${JSON.stringify(waits.map((w) => w.ok))}`)
  const snapshot = events.find((e) => e.ev === 'ok' && e.cmd === 'snapshot')
  const restored = events.find((e) => e.ev === 'restore')
  if (!snapshot || !restored || snapshot.tick !== restored.tick)
    failures.push('restore did not resume at the snapshot tick')
  const states = events.filter((e) => e.ev === 'state')
  const last = states[states.length - 1] as TestapiEvent | undefined
  if (!last) failures.push('no final state line')
  else {
    const want: Record<string, number> = { map: 505, mainQuest: 5, gold: 12345, level: 10 }
    for (const [key, value] of Object.entries(want))
      if (last[key] !== value)
        failures.push(`final ${key} ${String(last[key])}, want ${String(value)}`)
    const quests = (last.quests ?? []) as { id: number }[]
    if (!quests.some((q) => q.id === 3)) failures.push('quest 3 not active')
    if (!((last.completed ?? []) as number[]).includes(3)) failures.push('quest 3 not completed')
  }
  const exit = events.find((e) => e.ev === 'exit')
  if (!exit || exit.code !== 0 || exitCode !== 0)
    failures.push(`exit ${String(exitCode)} (exit line ${JSON.stringify(exit)})`)
  return failures
}

/**
 * `testapi-check`: the m1 replay three times (vanilla, `--testapi`, `--testapi --testapi-state 50`) with
 * identical shot/hash rows required, then port/replays/testapi-demo.txt (warp + setquest + snapshot/restore).
 */
function testapiCheck(root: string, outDir: string, arch: Arch, tree: string): void {
  const program = join(portDir(tree, false, arch), 'chroisen2-port')
  if (!existsSync(program)) throw new Error(`${program} is missing: run port:build first`)
  rmSync(outDir, { recursive: true, force: true })
  mkdirSync(outDir, { recursive: true })
  const started = Date.now()
  const run = (args: string[]) => {
    const [cmd, argv] = scopedCommand(program, args, 300)
    const result = spawnSync(cmd, argv, {
      cwd: root,
      encoding: 'utf8',
      maxBuffer: 256 * 1024 * 1024
    })
    return { status: result.status, stdout: result.stdout, stderr: result.stderr }
  }
  const modes = {
    vanilla: [],
    testapi: ['--testapi'],
    readout: ['--testapi', '--testapi-state', '50']
  } satisfies Record<string, string[]>
  const rows: Record<string, string[]> = {}
  const failures: string[] = []
  let stateLines = 0
  for (const [mode, extra] of Object.entries(modes)) {
    const dir = join(outDir, mode)
    const saves = join(dir, 'saves')
    mkdirSync(saves, { recursive: true })
    rows[mode] = []
    for (const script of ['port/replays/m1-new-game.txt', 'port/replays/m1-reload.txt']) {
      const result = run([...extra, '--script', script, '--saves', saves, '--out', dir])
      if (result.status !== 0 || /\*\*\* signal/.test(result.stderr))
        failures.push(`${mode} ${script}: exit ${String(result.status)}`)
      rows[mode].push(...parseReplay(result.stdout).map(replayRowKey))
      if (mode === 'readout')
        stateLines += parseTestapi(result.stdout).filter((e) => e.ev === 'state').length
    }
    if (mode !== 'vanilla' && JSON.stringify(rows[mode]) !== JSON.stringify(rows.vanilla))
      failures.push(`${mode}: replay rows differ from vanilla`)
  }
  if (rows.vanilla.length !== 22)
    failures.push(`vanilla gave ${String(rows.vanilla.length)} rows, want 22`)
  if (stateLines === 0) failures.push('readout mode printed no state lines')
  const demoDir = join(outDir, 'demo')
  mkdirSync(join(demoDir, 'saves'), { recursive: true })
  for (const name of readdirSync(join(outDir, 'testapi', 'saves')))
    writeFileSync(
      join(demoDir, 'saves', name),
      readFileSync(join(outDir, 'testapi', 'saves', name))
    )
  const demo = run([
    '--testapi',
    '--script',
    'port/replays/testapi-demo.txt',
    '--saves',
    join(demoDir, 'saves'),
    '--out',
    demoDir
  ])
  writeFileSync(join(demoDir, 'stdout.txt'), demo.stdout)
  const demoFailures = checkTestapiDemo(parseTestapi(demo.stdout), demo.status)
  failures.push(...demoFailures.map((f) => `demo: ${f}`))
  const receipt = {
    program,
    arch,
    rows: rows.vanilla.length,
    identical: {
      testapi: rows.testapi.join() === rows.vanilla.join(),
      readout: rows.readout.join() === rows.vanilla.join()
    },
    readoutStateLines: stateLines,
    demo: { status: demo.status, failures: demoFailures },
    failures,
    pass: failures.length === 0,
    seconds: Math.round((Date.now() - started) / 1000)
  }
  writeFileSync(join(outDir, 'testapi.json'), JSON.stringify(receipt, null, 1))
  console.log(
    `testapi-check ${arch}: ${String(rows.vanilla.length)} replay rows; --testapi ${receipt.identical.testapi ? 'identical' : 'DIFFERENT'}, ` +
      `--testapi-state 50 ${receipt.identical.readout ? 'identical' : 'DIFFERENT'} (${String(stateLines)} state lines); ` +
      `demo ${demoFailures.length ? 'FAIL' : 'ok'}; ${String(receipt.seconds)}s -> ${receipt.pass ? 'PASS' : 'FAIL: ' + failures.join('; ')}`
  )
  if (!receipt.pass) process.exitCode = 1
}

/**
 * `sites`: the cross-unit call-signature scan (scanSites) over a release build's objects, written to
 * <build>/sites.json. Lists the calls whose declaration disagrees with the selected definition: the remaining
 * ABI sites behind PASSTHROUGH_UNITS and the next ones a 64-bit build would meet.
 */
async function sites(root: string, tree: string, arch: Arch): Promise<void> {
  const build = portDir(tree, false, arch)
  const dir = join(build, 'objs')
  if (!existsSync(dir))
    throw new Error(`${dir} is missing: run port:build first (call sites need -O2 DWARF)`)
  const objects = readdirSync(dir)
    .filter((n) => n.endsWith('.o') && !n.endsWith('.raw.o'))
    .sort()
  const units: { object: string; strong: Set<string>; calls: UnitCalls }[] = []
  await runJobs(objects, 4, async (object) => {
    const dwarf = await exec(
      'readelf',
      ['--debug-dump=info', '-W', join(dir, object.replace(/\.o$/, '.raw.o'))],
      root
    )
    const strong = new Set(
      (await exec('nm', [join(dir, object)], root))
        .split('\n')
        .map((l) => / T (\S+)$/.exec(l)?.[1]?.replace(/^C2R_narrow_/, ''))
        .filter((n): n is string => Boolean(n))
    )
    units.push({ object, strong, calls: unitCalls(dwarf) })
  })
  units.sort((a, b) => a.object.localeCompare(b.object))
  const findings = scanSites(units)
  const summary: Record<string, number> = {}
  for (const f of findings)
    for (const kind of new Set(f.kinds.map((k) => k.split('#')[0])))
      summary[kind] = (summary[kind] ?? 0) + 1
  const file = join(build, 'sites.json')
  writeFileSync(file, JSON.stringify({ objects: units.length, summary, findings }, null, 1))
  console.log(`${String(units.length)} objects; rows per kind: ${JSON.stringify(summary)}`)
  for (const f of findings)
    if (f.kinds.some((k) => k === 'fewer-args' || /^(wide|width)#/.test(k)))
      console.log(
        `  ${f.kinds.join(',')}: ${f.caller} -> ${f.callee} (${f.object}) declared ` +
          `(${f.declared?.join(', ') ?? '?'}) defined (${f.defined.join(', ')}) x${String(f.calls)}`
      )
  console.log(`full list: ${file}`)
}

/** Manifest without its timestamp: the C and TypeScript importers must agree on everything else. */
function manifestBody(dataDir: string): string {
  const text = readFileSync(join(dataDir, 'game', 'manifest.json'), 'utf8')
  return text.slice(0, text.indexOf('"importedAt"'))
}

/**
 * `launcher-check`: the launcher's C importer (`chroisen2-port --import/--verify/--identify`) against
 * tools/src/apk-import.ts, and with `--window` the scripted launcher window (port/launcher/scripts: first run, Play,
 * a failing Play). Needs the user's APK at inputs/original and an SDL3 build. The window runs on SDL's offscreen
 * driver unless SDL_VIDEODRIVER says otherwise, so nothing appears on the desktop.
 */
export function launcherCheck(
  root: string,
  tree: string,
  arch: Arch,
  outDir: string,
  window: boolean
): void {
  const program = join(portDir(tree, false, arch), 'chroisen2-port')
  if (!existsSync(program)) throw new Error(`${program} is missing: run port:build first`)
  const apk = join(root, 'inputs/original/chroisen2-1.0.6.apk')
  rmSync(outDir, { recursive: true, force: true })
  mkdirSync(outDir, { recursive: true })
  const checks: { name: string; pass: boolean; detail: string }[] = []
  const host = (args: string[], env: Record<string, string> = {}) => {
    const run = spawnSync('nice', ['-n', '19', program, ...args], {
      cwd: root,
      encoding: 'utf8',
      env: { ...process.env, ...env },
      maxBuffer: 16 * 1024 * 1024
    })
    return { status: run.status, text: `${run.stdout}${run.stderr}`.trim() }
  }
  const check = (name: string, pass: boolean, detail = '') => {
    checks.push({ name, pass, detail: detail.slice(-400) })
    console.log(`${pass ? 'PASS' : 'FAIL'} ${name}${pass ? '' : `: ${detail.slice(-400)}`}`)
  }
  const c = join(outDir, 'data-c')
  const ts = join(outDir, 'data-ts')
  let run = host(['--import', apk, '--data', c])
  check('C import', run.status === 0 && run.text.startsWith('imported:'), run.text)
  const reference = verifyImport(c, { deep: true })
  check(
    'apk-import.ts deep verify accepts the C import',
    reference.ok,
    reference.problems.join('; ')
  )
  importApk({ apk, dataDir: ts })
  run = host(['--verify', '--deep', '--data', ts])
  check('C deep verify accepts the apk-import.ts import', run.status === 0, run.text)
  check('manifests equal up to importedAt', manifestBody(c) === manifestBody(ts))
  run = host(['--import', apk, '--data', c])
  check('second import unchanged', run.status === 0 && run.text.startsWith('unchanged:'), run.text)
  const notApk = join(outDir, 'not-an.apk')
  writeFileSync(notApk, 'hello')
  run = host(['--identify', notApk])
  check('a text file is not-zip', run.status === 1 && run.text.startsWith('not-zip:'), run.text)
  if (window) {
    const data = join(outDir, 'data-window')
    const plays: [string, string][] = [
      [
        'first-run',
        `--ticks 300 --sdl-no-input --volume 0 --sdl-shot ${join(outDir, 'game-300.bmp')}`
      ],
      ['play-fails', '--no-such-flag']
    ]
    for (const [script, playArgs] of plays) {
      // play-fails backs up the saves first: give it one save file
      if (script === 'play-fails') writeFileSync(join(data, 'saves', 'save0.dat'), 'launcher-check')
      run = host(
        [
          '--launcher',
          '--data',
          data,
          '--launcher-script',
          `port/launcher/scripts/${script}.txt`,
          '--out',
          outDir
        ],
        {
          C2R_LAUNCHER_PLAY_ARGS: playArgs,
          SDL_VIDEODRIVER: process.env.SDL_VIDEODRIVER ?? 'offscreen'
        }
      )
      writeFileSync(join(outDir, `${script}.log`), run.text)
      check(
        `launcher window ${script}`,
        run.status === 0 && run.text.includes('script PASS'),
        run.text
      )
    }
  }
  const failures = checks.filter((x) => !x.pass).map((x) => x.name)
  const receipt = { program, arch, window, checks, failures, pass: failures.length === 0 }
  writeFileSync(join(outDir, 'launcher-check.json'), JSON.stringify(receipt, null, 1))
  console.log(
    failures.length
      ? `FAIL: ${failures.join('; ')}`
      : `PASS: launcher receipt ${join(outDir, 'launcher-check.json')}`
  )
  if (failures.length) process.exitCode = 1
}

function main(argv: string[]): void {
  const root = process.cwd()
  const [command, ...rest] = argv
  const debug = rest.includes('--debug')
  const jobsAt = rest.indexOf('--jobs')
  const jobs = jobsAt >= 0 ? Number(rest[jobsAt + 1]) : 4
  const archAt = rest.indexOf('--arch')
  const arch = (archAt >= 0 ? rest[archAt + 1] : 'i386') as Arch
  if (arch !== 'i386' && arch !== 'x86_64') {
    console.error(`--arch must be i386 or x86_64, not ${String(arch)}`)
    process.exitCode = 2
    return
  }
  const treeAt = rest.indexOf('--tree')
  const tree = treeAt >= 0 ? resolve(root, rest[treeAt + 1]) : root
  if (command === 'build') {
    build(root, {
      debug,
      jobs,
      arch,
      tree,
      skipLayoutAsserts: rest.includes('--skip-layout-asserts'),
      sanitize: rest.includes('--sanitize')
    }).catch((error: unknown) => {
      console.error(error instanceof Error ? error.message : error)
      process.exitCode = 1
    })
  } else if (command === 'sites') {
    sites(root, tree, arch).catch((error: unknown) => {
      console.error(error instanceof Error ? error.message : error)
      process.exitCode = 1
    })
  } else if (command === 'replay') {
    const outAt = rest.indexOf('--out')
    replay(
      root,
      debug,
      outAt >= 0 ? resolve(root, rest[outAt + 1]) : join(root, 'out/port/replay'),
      arch,
      tree,
      rest.includes('--sdl'),
      rest.includes('--sanitize')
    )
  } else if (command === 'soak') {
    const value = (flag: string, fallback: number) =>
      rest.includes(flag) ? Number(rest[rest.indexOf(flag) + 1]) : fallback
    const outAt = rest.indexOf('--out')
    soak(
      root,
      value('--seed', 1),
      value('--steps', 300),
      outAt >= 0 ? resolve(root, rest[outAt + 1]) : join(root, 'out/port/soak'),
      arch,
      tree
    )
  } else if (command === 'testapi-check') {
    const outAt = rest.indexOf('--out')
    testapiCheck(
      root,
      outAt >= 0 ? resolve(root, rest[outAt + 1]) : join(root, 'out/port/testapi-check'),
      arch,
      tree
    )
  } else if (command === 'launcher-check') {
    const outAt = rest.indexOf('--out')
    launcherCheck(
      root,
      tree,
      arch,
      outAt >= 0 ? resolve(root, rest[outAt + 1]) : join(root, 'out/port/launcher-check'),
      rest.includes('--window')
    )
  } else if (command === 'run') {
    const program = join(portDir(tree, debug, arch, rest.includes('--sanitize')), 'chroisen2-port')
    if (!existsSync(program)) throw new Error(`${program} is missing: run port:build first`)
    const own = new Set(['--arch', '--tree'])
    const flags = new Set(['--debug', '--sanitize', '--'])
    const started = spawnSync(
      program,
      rest.filter((a, i) => !flags.has(a) && !own.has(a) && !own.has(rest[i - 1])),
      { cwd: root, stdio: 'inherit' }
    )
    if (started.error) throw started.error
    // The program has said what's wrong itself; pass its exit code on.
    process.exitCode = started.status ?? 1
    const built = join(portDir(tree, debug, arch, rest.includes('--sanitize')), 'build.json')
    const backend = existsSync(built)
      ? (JSON.parse(readFileSync(built, 'utf8')) as { backend?: string }).backend
      : undefined
    if (started.status && backend && !backend.startsWith('sdl3'))
      console.error(sdlNote(arch, backend.startsWith('sdl2') ? 2 : undefined))
  } else {
    console.error(
      'usage: port-build.ts build [--debug] [--jobs N] | replay [--debug] [--out DIR] [--sdl] | soak [--seed N] [--steps N] [--out DIR] | testapi-check [--out DIR] | run [--debug] [host args...] | sites | launcher-check [--window] [--out DIR]\n' +
        '  every command takes --arch i386 (default) or --arch x86_64, and --tree DIR (a private matched tree\n' +
        '  with decomp/ and out/relink/units; the build goes to DIR/out/port)'
    )
    process.exitCode = 2
  }
}

if (process.argv[1] && import.meta.url === new URL(`file://${process.argv[1]}`).href)
  try {
    main(process.argv.slice(2))
  } catch (error) {
    console.error(error instanceof Error ? error.message : error)
    process.exitCode = 1
  }
