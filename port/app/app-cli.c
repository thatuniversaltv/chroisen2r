/* headless app-shell commands (see app.h). Host code; scripts and tests drive the same functions the
   launcher's Saves, Mods and News screens call.

     chroisen2-port --app-export-saves [--data DIR]
     chroisen2-port --app-inspect-saves ZIP
     chroisen2-port --app-import-saves ZIP [--approve SHA256] [--data DIR]
     chroisen2-port --app-delete-slot 1-6 [--data DIR]
     chroisen2-port --app-crash-report [--data DIR]
     chroisen2-port --app-find-old [--data DIR]
     chroisen2-port --app-migrate DIR|auto [--data DIR]     (auto: the first old profile, only when not migrated yet)
     chroisen2-port --app-migrate-skip [--data DIR]
     chroisen2-port --app-mods [--data DIR] [--mods-dir DIR]
     chroisen2-port --app-mod-set ID=0|1|ID.SETTING=N [...] [--data DIR] [--mods-dir DIR]
     chroisen2-port --app-mods-all-off [--data DIR] [--mods-dir DIR]
     chroisen2-port --app-news

   Each prints one result line ("ok: ..." / "error: ...") and exits 0 or 1. */
#include "app.h"
#include "launcher.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef C2R_RELEASE_VERSION
#define APP_VERSION C2R_RELEASE_VERSION
#else
#define APP_VERSION "0.3.5-dev"
#endif

const char *app_version(void) { return APP_VERSION; }

const char *const appNews =
#include "changelog.inc"
    ;

/* The port's supported list (port/mods/port-mods.c); weak so a build without the loader links. */
int port_mods_is_supported(const char *id) __attribute__((weak));

int app_wanted(int argc, char **argv) { return argc > 1 && !strncmp(argv[1], "--app-", 6); }

static int result(int ok, const char *msg) {
    printf("%s: %s\n", ok ? "ok" : "error", msg);
    return ok ? 0 : 1;
}

#if C2R_HOST_SDL == 3
#include "app-overlay.h"
#include <SDL3/SDL.h>
static int app_overlay_shot(int argc, char **argv, const char *shot) {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Surface *surface;
    int i, ok;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!SDL_Init(SDL_INIT_VIDEO)) return result(0, SDL_GetError());
    window = SDL_CreateWindow("Chroisen2R overlay test", 1600, 960, SDL_WINDOW_HIDDEN);
    renderer = window ? SDL_CreateRenderer(window, NULL) : NULL;
    if (!renderer) return result(0, SDL_GetError());
    SDL_SetRenderLogicalPresentation(renderer, 800, 480, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    for (i = 2; i < argc; i++)
        if (!strcmp(argv[i], "--saves") && i + 1 < argc) app_overlay_saves(argv[++i]);
    app_overlay_show(0);
    for (i = 2; i < argc; i++) {
        SDL_Event e;
        if (!strcmp(argv[i], "--saves") || !strcmp(argv[i], "--data") || !strcmp(argv[i], "--mods-dir")) {
            i++;
            continue;
        }
        if (argv[i] == shot) continue;
        SDL_zero(e);
        e.type = SDL_EVENT_KEY_DOWN, e.key.key = SDL_GetKeyFromName(argv[i]), e.key.down = true;
        printf("key %s -> %s\n", argv[i], app_overlay_event(&e) ? "menu" : "game");
    }
    SDL_SetRenderDrawColor(renderer, 60, 90, 60, 255);
    SDL_RenderClear(renderer);
    app_overlay_draw(renderer);
    surface = SDL_RenderReadPixels(renderer, NULL);
    ok = surface && SDL_SaveBMP(surface, shot);
    printf("open %d\n", app_overlay_active());
    SDL_DestroySurface(surface);
    SDL_Quit();
    return result(ok, ok ? shot : SDL_GetError());
}
#endif

int app_entry(int argc, char **argv) {
    const char *self = launcher_self(argv[0]), *data = NULL, *modsDir = NULL, *approve = NULL, *cmd = argv[1],
               *arg = NULL;
    char msg[6000], path[4300];
    int i, sets = 0;
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else if (!strcmp(argv[i], "--mods-dir") && i + 1 < argc) modsDir = argv[++i];
        else if (!strcmp(argv[i], "--approve") && i + 1 < argc) approve = argv[++i];
        else if (!strcmp(argv[i], "--saves") && i + 1 < argc) i++; /* --app-overlay-shot */
        else if (argv[i][0] != '-') {
            if (!arg) arg = argv[i];
            sets++;
        } else return fprintf(stderr, "unknown argument %s\n", argv[i]), 2;
    }
    if (!data) data = launcher_default_data(self);
    if (!strcmp(cmd, "--app-export-saves")) return result(app_export_saves(data, APP_VERSION, path, sizeof path, msg, sizeof msg), msg);
    if (!strcmp(cmd, "--app-crash-report")) return result(app_crash_report(data, APP_VERSION, path, sizeof path, msg, sizeof msg), msg);
    if (!strcmp(cmd, "--app-inspect-saves") && arg) {
        AppArchiveSummary s;
        int ok = app_inspect_saves(arg, &s, msg, sizeof msg);
        if (ok) printf("sha256 %s\n", s.sha256);
        return result(ok, msg);
    }
    if (!strcmp(cmd, "--app-import-saves") && arg) return result(app_import_saves(data, arg, approve, msg, sizeof msg), msg);
    if (!strcmp(cmd, "--app-delete-slot") && arg) return result(app_delete_slot(data, atoi(arg) - 1, msg, sizeof msg), msg);
    if (!strcmp(cmd, "--app-find-old") || (!strcmp(cmd, "--app-migrate") && arg && !strcmp(arg, "auto"))) {
        char dirs[6][4096];
        int n = app_find_old_profiles(self, data, dirs, 6);
        if (!strcmp(cmd, "--app-find-old")) {
            for (i = 0; i < n; i++) printf("old %s\n", dirs[i]);
            printf("migrated %d\n", app_migrated(data));
            return result(1, n ? "old profiles listed" : "no old profiles found");
        }
        if (app_migrated(data)) return result(1, "already migrated (saves/.c2r-migrated); nothing copied");
        if (!n) return result(1, "no old profiles found; nothing copied");
        return result(app_migrate(data, dirs[0], msg, sizeof msg), msg);
    }
    if (!strcmp(cmd, "--app-migrate") && arg) return result(app_migrate(data, arg, msg, sizeof msg), msg);
    if (!strcmp(cmd, "--app-migrate-skip")) return result(app_migrate_skip(data, msg, sizeof msg), msg);
    if (!strcmp(cmd, "--app-news")) return fputs(appNews, stdout), 0;
#if C2R_HOST_SDL == 3
    /* --app-overlay-shot FILE.bmp --saves DIR [KEY...]: the in-game menu over a gray frame, offscreen, after the
       named SDL keys (e.g. Down Return Tab); for tests. */
    if (!strcmp(cmd, "--app-overlay-shot") && arg) return app_overlay_shot(argc, argv, arg);
#endif
    if (!strncmp(cmd, "--app-mod", 9)) {
        static AppMod mods[APP_MAX_MODS];
        int n;
        if (!modsDir) modsDir = app_mods_dir(self);
        if (!modsDir) return result(0, "no mod manifests found (mods/builtin)");
        n = app_mods_load(modsDir, data, port_mods_is_supported, mods, APP_MAX_MODS);
        if (!strcmp(cmd, "--app-mods")) {
            for (i = 0; i < n; i++) {
                printf("%s %s%s%s \"%s\"", mods[i].id, mods[i].enabled ? "on" : "off", mods[i].stored ? " stored" : "",
                       mods[i].supported ? "" : " unsupported", mods[i].name);
                for (int s = 0; s < mods[i].nsettings; s++)
                    printf(" %s=%d%s", mods[i].settings[s].name, mods[i].settings[s].value, mods[i].settings[s].stored ? "*" : "");
                printf("\n");
            }
            return result(1, "mods listed");
        }
        if (!strcmp(cmd, "--app-mods-all-off")) {
            app_mods_all_off(mods, n);
            return result(app_mods_save(data, mods, n, msg, sizeof msg), msg);
        }
        if (!strcmp(cmd, "--app-mod-set") && sets) {
            for (i = 2; i < argc; i++) {
                char key[160], *eq, *dot;
                int value, done = 0;
                if (argv[i][0] == '-') {
                    if (strcmp(argv[i], "--app-mod-set")) i++; /* skip an option's value */
                    continue;
                }
                snprintf(key, sizeof key, "%s", argv[i]);
                if (!(eq = strchr(key, '='))) return result(0, "expected ID=VALUE or ID.SETTING=VALUE");
                *eq = 0, value = atoi(eq + 1);
                if ((dot = strchr(key, '.'))) *dot = 0;
                for (int m = 0; m < n && !done; m++) {
                    if (strcmp(mods[m].id, key)) continue;
                    if (!dot) mods[m].enabled = value != 0, mods[m].stored = 1, done = 1;
                    else
                        for (int s = 0; s < mods[m].nsettings; s++)
                            if (!strcmp(mods[m].settings[s].name, dot + 1)) {
                                AppModSetting *st = &mods[m].settings[s];
                                if (value < st->min || value > st->max) return result(0, "value out of range");
                                st->value = value, st->stored = 1, done = 1;
                            }
                }
                if (!done) return snprintf(msg, sizeof msg, "unknown mod or setting %s", argv[i]), result(0, msg);
            }
            return result(app_mods_save(data, mods, n, msg, sizeof msg), msg);
        }
    }
    return fprintf(stderr, "unknown or incomplete command %s (see port/app/app-cli.c)\n", cmd), 2;
}
