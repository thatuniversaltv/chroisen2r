import { test } from 'node:test'
import assert from 'node:assert/strict'
import { execFileSync, spawnSync } from 'node:child_process'
import { mkdtempSync, readFileSync, readdirSync, writeFileSync, rmSync } from 'node:fs'
import { join } from 'node:path'

if (process.argv.includes('--run')) {
  void test('batch results, rollback and interrupted saves', (t) => {
    const dir = mkdtempSync('out/bulk-fuse-')
    t.after(() => rmSync(dir, { recursive: true, force: true }))
    const build = 'out/port/x86_64-release'
    const bin = join(dir, 'probe')
    const objects = (folder: string) =>
      readdirSync(join(build, folder))
        .filter((f) => f.endsWith('.o') && !f.endsWith('.raw.o') && f !== 'bulk-fuse.o')
        .sort()
        .map((f) => join(build, folder, f))
    const env = {
      ...process.env,
      SDL_VIDEODRIVER: 'offscreen',
      SDL_AUDIODRIVER: 'dummy'
    }
    execFileSync(
      'gcc',
      [
        '-O2',
        '-g',
        '-std=gnu11',
        '-Iport/host',
        '-include',
        'port/host/shim.h',
        '-D_GNU_SOURCE',
        '-DC2R_ENTITY_GUARD=1',
        '-Iport/recovered',
        '-o',
        bin,
        'port/checks/bulk-fuse.c',
        ...objects('host'),
        ...objects('objs'),
        '-Wl,--wrap=testapi_command,--wrap=game_checkpoint,--wrap=SetFusion',
        '-Wl,--wrap=MC_grpCreateOffScreenFrameBuffer',
        '-lfreetype',
        '-lz',
        '-lm',
        '-lpthread',
        '-lSDL3'
      ],
      { env }
    )
    const save = join(dir, 'save0.dat')
    const script = join(dir, 'commands')
    const play = (commands: string, status = 0) => {
      writeFileSync(script, commands)
      const result = spawnSync(
        'prlimit',
        [
          '--as=2147483648',
          '--',
          bin,
          '--headless',
          '--testapi',
          '--saves',
          dir,
          '--out',
          dir,
          '--script',
          script
        ],
        { env, encoding: 'utf8' }
      )
      assert.equal(result.status, status, result.stderr + result.stdout)
      return result.stdout
    }
    play(readFileSync('port/replays/m1-new-game.txt', 'utf8'))
    const first = readFileSync(save)
    const start =
      readFileSync('port/replays/m1-reload.txt', 'utf8').split('shot 23')[0] + 'setquest main 12\n'
    play(
      start +
        'give 33 180 70\ngive 33 184 90\nbagpair\ntick 5\ninterrupt\ntap 720 270\ntap 720 330\n',
      72
    )
    assert.deepEqual(readFileSync(save), first)
    assert.match(play(start + 'batchcheck\nquit 0\n'), /batch checks passed/)
  })
}
