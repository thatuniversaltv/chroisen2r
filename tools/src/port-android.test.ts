/*
 * node:test checks for tools/src/port-android.ts: the NDK target flags, the generated aarch64 and x86_64
 * widening thunks (armeabi-v7a widens in the callee and gets none), the ABI triples, and the smoke command's
 * letterbox mapping and emulator-only guard. The archive bridge test uses a local JDK if installed.
 * No Android compiler, matched object or APK is read.
 */
import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { existsSync, mkdtempSync, readdirSync, readFileSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { test } from 'node:test'
import { readModManifests, offlineNativeModSources } from './mod-manifests.js'
import { DEFINITION_WRAPS, liveShims, PORT_VERSION } from './port-build.js'
import {
  abiTriple,
  androidMatchedFlags,
  androidMods,
  androidVersion,
  androidWraps,
  androidWidenThunks,
  emulatorSerial,
  MIN_SDK,
  screenPoint,
  SHARED_JAVA,
  GRADLE_HASHES,
  gradleArgs,
  gradleBuild
} from './port-android.js'

void test('Android uses the desktop definition wraps only on their owners and keeps the HUD hook', () => {
  assert.deepEqual(androidWraps(['Touch_Press', 'DrawUI']), [
    ['Touch_Press', 'C2R_orig_Touch_Press']
  ])
  assert.equal(androidWraps(DEFINITION_WRAPS).length, 14)
  assert.deepEqual(liveShims('decomp/module-01/draw-special-popup.c', [], new Map()).keep, [
    ['GetDpadFuncVal', 'C2R_GetDpadFuncValHud']
  ])
})

void test('Android stages offline packages and mobile defaults from the validated manifests', (t) => {
  const generated = mkdtempSync(join(tmpdir(), 'c2r-android-'))
  t.after(() => rmSync(generated, { recursive: true, force: true }))
  assert.deepEqual(androidMods('.', generated), offlineNativeModSources)
  const assets = join(generated, 'mod-assets/exact')
  const menu = JSON.parse(readFileSync(join(assets, 'menu.json'), 'utf8')) as {
    id: string
    enabled: boolean
    settings: { name: string; initial: number }[]
  }[]
  const offline = readModManifests().filter((m) => m.fields.network !== 'required')
  assert.deepEqual(
    menu.map((m) => m.id),
    offline.map((m) => m.id)
  )
  assert.equal(menu.length, 21)
  assert.deepEqual(
    menu.filter((m) => m.enabled).map((m) => m.id),
    ['bulk_fuse']
  )
  assert.equal(menu.find((m) => m.id === 'camera_zoom')?.settings[0].initial, 200)
  assert.equal(existsSync(join(assets, 'online_services')), false)
  for (const { id, fields } of offline) {
    for (const file of ['mod.txt', fields.script].filter(Boolean))
      assert.deepEqual(
        readFileSync(join(assets, id, file)),
        readFileSync(join('mods/builtin', id, file))
      )
    assert.equal(existsSync(join(assets, id, 'mod.c')), false)
  }
})

void test('the app shows the version of the port, and its shared Java sources exist', () => {
  const gradle = readFileSync('port/android/project/app/build.gradle', 'utf8')
  assert.ok(androidVersion(gradle).includes(`versionName '${PORT_VERSION}-dev'`))
  assert.throws(() => androidVersion('versionCode 1'), /no versionName/)
  // Checked without a JDK too: the next test is skipped until android:setup has run.
  for (const name of ['SaveArchive.java', 'SaveManagerActivity.java'])
    assert.ok(existsSync(join(SHARED_JAVA, name)), name)
})

void test('Gradle checks its downloads against SHA-256 hashes kept beside the project', () => {
  const list = readFileSync(join('port/android/project', GRADLE_HASHES), 'utf8')
  assert.match(list, /<verify-metadata>true<\/verify-metadata>/)
  // Hashes only: no signature checks, no trusted keys, no artifact or group waved through.
  assert.match(list, /<verify-signatures>false<\/verify-signatures>/)
  assert.doesNotMatch(list, /<trust|pgp|md5|sha1|ignored-keys/i)
  const hashes = [...list.matchAll(/<sha256 value="([^"]*)"/g)].map((match) => match[1])
  assert.equal(hashes.length, list.split('<artifact ').length - 1)
  assert.ok(hashes.length > 100, String(hashes.length))
  for (const hash of hashes) assert.match(hash, /^[0-9a-f]{64}$/)
  // The plugin the project names is in the list.
  const plugin = /id 'com\.android\.application' version '([^']+)'/.exec(
    readFileSync('port/android/project/build.gradle', 'utf8')
  )?.[1]
  assert.ok(plugin)
  assert.ok(
    list.includes(`<component group="com.android.tools.build" name="gradle" version="${plugin}">`)
  )
  // An ordinary build verifies; only --write-hashes records.
  assert.deepEqual(gradleArgs('p').slice(0, 3), ['-p', 'p', 'assembleDebug'])
  assert.deepEqual(gradleArgs('p', true).slice(2, 5), [
    '--write-verification-metadata',
    'sha256',
    'assembleDebug'
  ])
  assert.ok(!gradleArgs('p').includes('--offline'))
  assert.ok(gradleArgs('p', false, true).includes('--offline'))
  const empty = mkdtempSync(join(tmpdir(), 'c2r-gradle-hashes-'))
  try {
    assert.throws(() => gradleBuild(empty, empty), /verification-metadata\.xml is missing/)
  } finally {
    rmSync(empty, { recursive: true, force: true })
  }
})

void test('Android ZIP bridge refreshes options and recovers an interrupted import', (t) => {
  const tools = 'out/android-toolchain'
  const jdk = existsSync(tools) && readdirSync(tools).find((name) => name.startsWith('jdk-17'))
  if (!jdk) return t.skip('requires the local Android JDK 17')
  const scratch = mkdtempSync(join(tmpdir(), 'c2r-profile-'))
  t.after(() => rmSync(scratch, { recursive: true, force: true }))
  const pkg = 'app/src/main/java/io/github/chroisen2r'
  execFileSync(join(tools, jdk, 'bin/javac'), [
    '-Xlint:all',
    '-Werror',
    '-d',
    scratch,
    join(SHARED_JAVA, 'SaveArchive.java'),
    join('port/android/project', pkg, 'exact/ProfileArchive.java'),
    'port/android/tests/ProfileArchiveTest.java'
  ])
  execFileSync(join(tools, jdk, 'bin/java'), [
    '-ea',
    '-cp',
    scratch,
    'io.github.chroisen2r.exact.ProfileArchiveTest',
    scratch
  ])
})

void test('matched units target the NDK API level with the port semantics flags', () => {
  const flags = androidMatchedFlags('/r', 'arm64-v8a', false)
  assert.ok(flags.includes(`--target=aarch64-linux-android${String(MIN_SDK)}`))
  for (const flag of [
    '-O2',
    '-std=gnu90',
    '-funsigned-char',
    '-fwrapv',
    '-fcommon',
    '-DC2R_PORT=1'
  ])
    assert.ok(flags.includes(flag), flag)
  assert.ok(flags.includes('-Wno-error=int-conversion'))
  assert.equal(flags[flags.indexOf('-include') + 1], '/r/port/host/shim.h')
  assert.ok(androidMatchedFlags('/r', 'arm64-v8a', true).includes('-O0'))
  assert.ok(androidMatchedFlags('/r', 'armeabi-v7a', false).includes('-mthumb'))
  assert.equal(abiTriple('armeabi-v7a'), 'armv7a-linux-androideabi')
})

void test('aarch64 thunk copies 16 stack words, calls the narrow definition and extends w0', () => {
  const text = androidWidenThunks(
    new Map([
      ['FileOpen', 'movzbl'],
      ['GetTouchAreaEx', 'movsbl']
    ]),
    'arm64-v8a'
  )
  assert.match(text, /^FileOpen:$/m)
  assert.match(text, /bl C2R_narrow_FileOpen\n {2}uxtb w0, w0/)
  assert.match(text, /bl C2R_narrow_GetTouchAreaEx\n {2}sxtb w0, w0/)
  assert.equal((text.match(/ldr x9, \[sp, #(\d+)\]/g) ?? []).length, 32)
  assert.match(text, /ldr x9, \[sp, #264\]\n {2}str x9, \[sp, #120\]/)
  assert.match(text, /\.section \.note\.GNU-stack/)
})

void test('x86_64 thunk keeps the host layout', () => {
  const text = androidWidenThunks(new Map([['getPartIndex', 'movzwl']]), 'x86_64')
  assert.match(text, /pushq 136\(%rbp\)/)
  assert.match(text, /call C2R_narrow_getPartIndex\n {2}movzwl %ax, %eax/)
})

void test('smoke maps game points into the landscape letterbox and refuses non-emulator serials', () => {
  assert.deepEqual(screenPoint({ width: 1080, height: 2400 }, 400, 300), [1201, 676])
  assert.deepEqual(screenPoint({ width: 2400, height: 1080 }, 0, 0), [301, 1])
  assert.deepEqual(screenPoint({ width: 800, height: 600 }, 400, 240), [401, 301])
  assert.equal(emulatorSerial('emulator-5560'), 'emulator-5560')
  assert.throws(() => emulatorSerial('PHONE12345'), /emulators only/)
  assert.throws(() => emulatorSerial('192.168.1.2:5555'), /emulators only/)
})

void test('the game, import and save screens handle configuration changes in place', () => {
  const main = 'port/android/project/app/src/main'
  const manifest = readFileSync(join(main, 'AndroidManifest.xml'), 'utf8')
  const resources = readFileSync(join(main, 'res/values/config.xml'), 'utf8')
  const mask = Number(
    resources.match(/<integer name="handled_changes">(0x[\da-f]+)<\/integer>/)?.[1]
  )
  const flags = [
    'mcc',
    'mnc',
    'locale',
    'touchscreen',
    'keyboard',
    'keyboardHidden',
    'navigation',
    'orientation',
    'screenLayout',
    'uiMode',
    'screenSize',
    'smallestScreenSize',
    'density',
    'layoutDirection',
    'colorMode',
    'grammaticalGender'
  ]
  for (const [bit, name] of flags.entries()) assert.ok(mask & (1 << bit), name)
  assert.ok(mask & 0x10000000, 'fontWeightAdjustment')
  assert.ok(mask & 0x40000000, 'fontScale')
  assert.ok(mask & 0x80000000, 'assetsPaths')
  for (const name of ['ExactActivity', 'LauncherActivity', 'SaveManagerActivity']) {
    const tag = manifest
      .match(/<activity\s[^>]+>/g)
      ?.find((t) => t.includes('android:name=".' + name + '"'))
    assert.ok(tag?.includes('android:configChanges="@integer/handled_changes"'), name)
  }
})
