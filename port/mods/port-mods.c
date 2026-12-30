/* mod registry, settings and the C2rModApi table for the exact-source port (host code).

   Manifests: <mods-dir>/<id>/mod.txt (default mods/builtin), read at start-up. The loader uses name,
   default / default_desktop, native_builtin, network and the setting lines.
   Profile: <saves>/mods.dat in the 0.1.x format ("chroisen2r-mods-v1", then "<id> 0|1" and
   "<id>.<setting> <value>" lines). Unknown lines are kept when the file is rewritten.
   Natives: every offline built-in mod.c is linked into the port (tools/src/port-build.ts); their entry points are
   weak references here, so a build without one simply lacks it.

   Parity: a disabled mod's handlers are never called, and with no enabled mod every hook returns its input
   untouched, so an all-off run executes the same game code with the same inputs as a vanilla run. */
#include "port-mods.h"
#include "input-host.h"
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MODS 48
#define MAX_SETTINGS 12
#define MAX_HANDLERS 128
#define MAX_OVERRIDES 32
#define MAX_LINES 256

typedef struct Setting {
    char name[32];
    char kind[12]; /* slider, choice, toggle, action */
    unsigned def, min, max, step, value;
    unsigned storedValue; /* what mods.dat holds; value may carry a --mod override */
    int stored;
} Setting;

typedef struct Mod {
    char id[40];
    char name[64];
    int defaultOn, enabled, network, native, initialized;
    int storedEnabled; /* -1 when mods.dat has no line for this id */
    int (*init)(const C2rModApi *);
    C2rModApi api;
    Setting settings[MAX_SETTINGS];
    int settingCount;
} Mod;

typedef struct Handler {
    char name[40];
    int mod;
    C2rEventFn event;
    C2rFilterIntFn filter;
    void *user;
} Handler;

static Mod mods[MAX_MODS];
static int modCount;
static Handler handlers[MAX_HANDLERS];
static int handlerCount;
static int registering = -1;
static int disabledAll, verboseMods, activeCount;
static int loaderOn; /* port_mods_open ran without --no-mods */
static const char *modsDir = "mods/builtin";
static char *overrides[MAX_OVERRIDES], *stores[MAX_OVERRIDES];
static int overrideCount, storeCount;
static char profilePath[1024];
static char *profileLines[MAX_LINES]; /* lines of mods.dat this loader does not own */
static int profileLineCount;

/* Linked native built-ins (weak: absent when the build did not compile that mod.c). */
#define NATIVE(id) extern int chroisen2r_mod_init_##id(const C2rModApi *) __attribute__((weak));
#define NATIVES(X)                                                                                           \
    X(adaptive_controls) X(autosave) X(big_minimap) X(bulk_fuse) X(bulk_sell) X(camera_zoom) X(controller_support)       \
    X(game_speed) X(keyboard_shortcuts) X(online_services) X(quest_chro_rewards) X(quest_recovery)          \
    X(turbo_attack) X(upscaling)
NATIVES(NATIVE)
#define NATIVE_ROW(id) {#id, chroisen2r_mod_init_##id},
static const struct {
    const char *id;
    int (*init)(const C2rModApi *);
} natives[] = {NATIVES(NATIVE_ROW)};

static void note(const char *format, ...) {
    va_list ap;
    if (!verboseMods) return;
    va_start(ap, format);
    fputs("mods: ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
}

int port_mods_arg(int argc, char **argv, int at) {
    if (!strcmp(argv[at], "--no-mods")) return disabledAll = 1;
    if (!strcmp(argv[at], "--mods-dir") && at + 1 < argc) return modsDir = argv[at + 1], 2;
    if (!strcmp(argv[at], "--mod") && at + 1 < argc) {
        if (overrideCount < MAX_OVERRIDES) overrides[overrideCount++] = argv[at + 1];
        return 2;
    }
    if (!strcmp(argv[at], "--mod-store") && at + 1 < argc) {
        if (storeCount < MAX_OVERRIDES) stores[storeCount++] = argv[at + 1];
        return 2;
    }
    return 0;
}

static int find_mod(const char *id) {
    int i;
    for (i = 0; id && i < modCount; i++)
        if (!strcmp(mods[i].id, id)) return i;
    return -1;
}

static Setting *find_setting(const char *id, const char *name) {
    int m = find_mod(id), i;
    if (m < 0 || !name) return NULL;
    for (i = 0; i < mods[m].settingCount; i++)
        if (!strcmp(mods[m].settings[i].name, name)) return &mods[m].settings[i];
    return NULL;
}

/* ---- manifests -------------------------------------------------------------------------------- */
static char *trim(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
    return s;
}

/* setting = <name> <kind> <default> "Label" ["Description"] ["A|B|C"] [key=value ...] */
static void parse_setting(Mod *mod, const char *text) {
    Setting *s;
    char def[32] = "";
    const char *p, *options = NULL;
    size_t optionsLength = 0;
    int inQuote = 0;
    if (mod->settingCount >= MAX_SETTINGS) return;
    s = &mod->settings[mod->settingCount];
    memset(s, 0, sizeof *s);
    if (sscanf(text, "%31s %11s %31s", s->name, s->kind, def) != 3) return;
    s->step = 1;
    if (!strcmp(s->kind, "toggle")) s->def = !strcmp(def, "on"), s->max = 1;
    else s->def = (unsigned)strtoul(def, NULL, 10);
    for (p = text; *p; p++) {
        if (*p == '"') {
            if (!inQuote) options = p + 1;
            else optionsLength = (size_t)(p - options);
            inQuote = !inQuote;
        } else if (!inQuote && p[0] == ' ') {
            if (!strncmp(p, " min=", 5)) s->min = (unsigned)strtoul(p + 5, NULL, 10);
            else if (!strncmp(p, " max=", 5)) s->max = (unsigned)strtoul(p + 5, NULL, 10);
            else if (!strncmp(p, " step=", 6)) s->step = (unsigned)strtoul(p + 6, NULL, 10);
        }
    }
    /* A choice lists its options in its last quoted field, or as a bare a|b|c token after the label
       (adaptive_controls); a named default is that option's index. */
    if (!strcmp(s->kind, "choice") && options) {
        const char *bare = strchr(options + optionsLength + 1, '|');
        unsigned n = 1;
        size_t i;
        if (bare) {
            while (bare > text && bare[-1] != ' ') bare--;
            options = bare;
            optionsLength = strcspn(bare, " ");
        }
        for (i = 0; i < optionsLength; i++) n += options[i] == '|';
        s->max = n - 1;
        if (def[0] < '0' || def[0] > '9') {
            size_t len = strlen(def);
            unsigned index = 0;
            for (i = 0; i + len <= optionsLength; i++) {
                if ((i == 0 || options[i - 1] == '|') && !strncmp(options + i, def, len) &&
                    (i + len == optionsLength || options[i + len] == '|')) {
                    s->def = index;
                    break;
                }
                if (options[i] == '|') index++;
            }
        }
    }
    s->value = s->def;
    mod->settingCount++;
}

static void load_manifest(const char *id) {
    char path[1024], line[1024];
    FILE *f;
    Mod *mod;
    if (modCount >= MAX_MODS) return;
    snprintf(path, sizeof path, "%s/%s/mod.txt", modsDir, id);
    if (!(f = fopen(path, "r"))) return;
    mod = &mods[modCount];
    memset(mod, 0, sizeof *mod);
    snprintf(mod->id, sizeof mod->id, "%s", id);
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '='), *key, *value;
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        key = trim(line);
        value = trim(eq + 1);
        if (!strcmp(key, "name")) snprintf(mod->name, sizeof mod->name, "%s", value);
        else if (!strcmp(key, "default")) mod->defaultOn = !strcmp(value, "on");
        else if (!strcmp(key, "network")) mod->network = !strcmp(value, "required");
        else if (!strcmp(key, "native_builtin")) mod->native = 1;
        else if (!strcmp(key, "setting")) parse_setting(mod, value);
    }
    fclose(f);
    /* Second pass: on desktop builds default_desktop wins over default. */
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
#if !defined(__ANDROID__) && !defined(C2R_PHONE) /* C2R_PHONE: the iOS build (tools/src/port-ios.ts) */
        if (!strcmp(trim(line), "default_desktop")) mod->defaultOn = !strcmp(trim(eq + 1), "on");
#else
        (void)eq; /* Android and iOS keep the manifest's plain default */
#endif
    }
    fclose(f);
    mod->enabled = mod->defaultOn;
    mod->storedEnabled = -1;
    modCount++;
}

/* Mods whose hooks this port provides. Any other mod stays off here even when
   its manifest default or mods.dat enables it, and its code is not initialized. */
static const char *const supported[] = {"streamlined_death_menu", "big_minimap", "camera_zoom",
    "game_speed", "upscaling", "autosave", "turbo_attack", "auto_pickup",
    "keyboard_shortcuts", "controller_support", "adaptive_controls",
    "bulk_fuse", "bulk_sell", "quest_recovery", "per_save_storage", "instant_strengthening",
    "free_chro_shop", "chro_purchase_limits", "quest_chro_rewards", "chro_monster_drops",
    "quick_hotbar"};
static int is_supported(const char *id) {
    size_t i;
    for (i = 0; i < sizeof supported / sizeof *supported; i++)
        if (!strcmp(supported[i], id)) return 1;
    return 0;
}
/* the launcher's Mods screen marks mods this build cannot run yet (port/app/app-cli.c). */
int port_mods_is_supported(const char *id) { return is_supported(id); }

/* The Lua mods. Manifests are listed through the native table plus these ids, so no directory walk is needed. */
static const char *const scriptMods[] = {"auto_pickup", "chro_monster_drops", "chro_purchase_limits",
                                         "free_chro_shop", "instant_strengthening", "per_save_storage", "quick_hotbar",
                                         "streamlined_death_menu"};

/* ---- profile (mods.dat) ----------------------------------------------------------------------- */
static int apply_value(const char *key, unsigned value, int stored) {
    char id[64];
    const char *dot = strchr(key, '.');
    Setting *s;
    int m;
    if (!dot) {
        if ((m = find_mod(key)) < 0 || value > 1) return 0;
        mods[m].enabled = (int)value;
        if (stored) mods[m].storedEnabled = (int)value;
        return 1;
    }
    snprintf(id, sizeof id, "%.*s", (int)(dot - key), key);
    if (!(s = find_setting(id, dot + 1)) || value < s->min || value > s->max) return 0;
    s->value = value;
    if (stored) s->stored = 1, s->storedValue = value;
    return 1;
}

static void read_profile(const char *saveDir) {
    char line[256], key[128];
    unsigned value;
    FILE *f;
    snprintf(profilePath, sizeof profilePath, "%s/mods.dat", saveDir);
    if (!(f = fopen(profilePath, "r"))) return;
    if (!fgets(line, sizeof line, f) || strcmp(line, "chroisen2r-mods-v1\n")) {
        fprintf(stderr, "mods: %s has an unknown format; using defaults\n", profilePath);
        fclose(f);
        return;
    }
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%127s %u", key, &value) != 2) continue;
        if (!apply_value(key, value, 1) && profileLineCount < MAX_LINES) profileLines[profileLineCount++] = strdup(line);
    }
    fclose(f);
}

/* Rewrites mods.dat with what it held plus the changes mods stored. --mod overrides and the port's
   supported-list switch-offs are never written: a 0.1.x install may share this file. */
static int write_profile(char *error, size_t size) {
    char temporary[1040];
    FILE *f;
    int i, j, ok;
    snprintf(temporary, sizeof temporary, "%s.tmp", profilePath);
    if (!(f = fopen(temporary, "w"))) {
        if (error && size) snprintf(error, size, "mods.dat write: %s", strerror(errno));
        return 0;
    }
    ok = fputs("chroisen2r-mods-v1\n", f) >= 0;
    for (i = 0; i < modCount; i++) {
        if (mods[i].storedEnabled >= 0) ok &= fprintf(f, "%s %d\n", mods[i].id, mods[i].storedEnabled) > 0;
        for (j = 0; j < mods[i].settingCount; j++)
            if (mods[i].settings[j].stored)
                ok &= fprintf(f, "%s.%s %u\n", mods[i].id, mods[i].settings[j].name,
                              mods[i].settings[j].storedValue) > 0;
    }
    for (i = 0; i < profileLineCount; i++) ok &= fputs(profileLines[i], f) >= 0;
    ok &= fclose(f) == 0;
    if (!ok || rename(temporary, profilePath)) {
        remove(temporary);
        if (error && size) snprintf(error, size, "mods.dat write failed");
        return 0;
    }
    return 1;
}

/* the in-game Mods menu (port/app/app-overlay.c) stores through the loader, so the loader's own later
   mods.dat rewrites keep the change. A setting applies at once (mods read it through c2r_setting); ON/OFF is
   stored for the next start. 0 with a message when the loader is off or the value is out of range. */
int port_mods_store(const char *id, const char *setting, unsigned value, char *error, size_t size) {
    char key[160];
    int m = find_mod(id);
    if (!profilePath[0] || m < 0) return snprintf(error, size, "mods are not loaded"), 0;
    if (!setting) {
        if (value > 1) return snprintf(error, size, "ON/OFF is 0 or 1"), 0;
        mods[m].storedEnabled = (int)value;
    } else if (snprintf(key, sizeof key, "%s.%s", id, setting), !apply_value(key, value, 1))
        return snprintf(error, size, "%s is out of range", key), 0;
    return write_profile(error, size);
}
/* 1 when the mod runs in this process (enabled and initialized at start). */
int port_mods_running(const char *id) {
    int m = find_mod(id);
    return m >= 0 && mods[m].enabled && is_supported(id) && !disabledAll;
}

/* ---- C2rModApi -------------------------------------------------------------------------------- */
static void api_on(const char *name, C2rEventFn fn, void *user) {
    Handler *h;
    if (registering < 0 || !name || !fn || strlen(name) >= sizeof h->name || handlerCount >= MAX_HANDLERS) return;
    h = &handlers[handlerCount++];
    memset(h, 0, sizeof *h);
    snprintf(h->name, sizeof h->name, "%s", name);
    h->mod = registering;
    h->event = fn;
    h->user = user;
}
static void api_filter(const char *name, C2rFilterIntFn fn, void *user) {
    Handler *h;
    if (registering < 0 || !name || !fn || strlen(name) >= sizeof h->name || handlerCount >= MAX_HANDLERS) return;
    h = &handlers[handlerCount++];
    memset(h, 0, sizeof *h);
    snprintf(h->name, sizeof h->name, "%s", name);
    h->mod = registering;
    h->filter = fn;
    h->user = user;
}
static int api_enabled(const char *id) {
    int m = find_mod(id);
    return m >= 0 && !disabledAll && mods[m].enabled;
}
static unsigned api_setting(const char *id, const char *name) {
    Setting *s = find_setting(id, name);
    return s ? s->value : 0;
}
static int api_store_setting(const char *id, const char *name, unsigned value, char *error, size_t size) {
    Setting *s = find_setting(id, name);
    Setting old;
    if (!s || value < s->min || value > s->max) {
        if (error && size) snprintf(error, size, "unknown setting or value out of range");
        return 0;
    }
    old = *s;
    s->value = s->storedValue = value;
    s->stored = 1;
    if (!write_profile(error, size)) return *s = old, 0;
    return 1;
}
static int api_clear_setting(const char *id, const char *name, char *error, size_t size) {
    Setting *s = find_setting(id, name);
    Setting old;
    if (!s) return 0;
    old = *s;
    s->value = s->def;
    s->stored = 0;
    if (!write_profile(error, size)) return *s = old, 0;
    return 1;
}
static int api_setting_stored(const char *id, const char *name) {
    Setting *s = find_setting(id, name);
    return s && s->stored;
}
static void api_import_setting(const char *id, const char *name, unsigned value) {
    Setting *s = find_setting(id, name);
    if (s && !s->stored && value >= s->min && value <= s->max) s->value = value;
}
static int api_setting_bounds(const char *id, const char *name, C2rSettingBounds *bounds) {
    Setting *s = find_setting(id, name);
    if (!s || !bounds) return 0;
    bounds->default_value = s->def;
    bounds->minimum = s->min;
    bounds->maximum = s->max;
    bounds->step = s->step;
    return 1;
}
/* the API's game calls for camera_zoom (draw-camera.c) and big_minimap (draw-minimap.c). */
extern int port_draw_game_scope(C2rGameView *view);
extern int port_draw_default_scope(C2rScope *scope, int w, int h, unsigned columns, int menu, unsigned option);
extern int port_draw_layer(C2rImage *target, int x, int y);
static int api_game_scope(C2rGameView *view) { return port_draw_game_scope(view); }
static int api_default_scope(C2rScope *scope, int w, int h, unsigned columns, int menu, unsigned option) {
    return port_draw_default_scope(scope, w, h, columns, menu, option);
}
static int api_draw_layer(C2rImage *target, int x, int y) { return port_draw_layer(target, x, y); }
/* the keyboard schema goes to the input host (port/mods/input-host.c). */
static int api_input_actions(const char *device, const C2rInputAction *actions, size_t count) {
    return port_input_actions(device, actions, count);
}
extern int port_game_selection_tip(const char *key);
static int api_data_once(const char *key) { return port_game_selection_tip(key); }

static void fill_api(C2rModApi *api, const char *id) {
    memset(api, 0, sizeof *api);
    api->version = CHROISEN2R_MOD_API_VERSION;
    api->mod_id = id;
    api->c2r_on = api_on;
    api->c2r_filter_int = api_filter;
    api->c2r_game_try_pickup = port_game_try_pickup;
    api->c2r_game_add_chro = port_game_add_chro;
    api->c2r_game_message = port_game_message;
    api->c2r_enabled = api_enabled;
    api->c2r_setting = api_setting;
    api->c2r_game_save = port_game_save;
    api->c2r_game_notice = port_game_notice;
    api->c2r_store_setting = api_store_setting;
    api->c2r_clear_setting = api_clear_setting;
    api->c2r_setting_stored = api_setting_stored;
    api->c2r_import_setting = api_import_setting;
    api->c2r_setting_bounds = api_setting_bounds;
    api->c2r_game_scope = api_game_scope;
    api->c2r_game_default_scope = api_default_scope;
    api->c2r_game_draw_layer = api_draw_layer;
    api->c2r_input_actions = api_input_actions;
    api->c2r_data_once = api_data_once;
}

extern void port_draw_open(const char *saveDir); /* draw-camera.c */
void port_mods_open(const char *saveDir, int verbose) {
    size_t i;
    int m;
    verboseMods = verbose;
    if (disabledAll) {
        note("--no-mods: loader off");
        return;
    }
    loaderOn = 1;
    for (i = 0; i < sizeof natives / sizeof *natives; i++) load_manifest(natives[i].id);
    for (i = 0; i < sizeof scriptMods / sizeof *scriptMods; i++) load_manifest(scriptMods[i]);
    read_profile(saveDir);
    port_draw_open(saveDir); /* the settings_loaded directory */
    /* --mod-store KEY=VALUE persists into mods.dat (the launcher's settings path); --mod only lasts this run. */
    for (i = 0; i < (size_t)storeCount + (size_t)overrideCount; i++) {
        int store = i < (size_t)storeCount;
        const char *text = store ? stores[i] : overrides[i - storeCount];
        const char *eq = strchr(text, '=');
        char key[128];
        if (!eq || (size_t)(eq - text) >= sizeof key ||
            (snprintf(key, sizeof key, "%.*s", (int)(eq - text), text),
             !apply_value(key, (unsigned)strtoul(eq + 1, NULL, 10), store)))
            fprintf(stderr, "mods: ignoring %s %s (unknown id/setting or out of range)\n", store ? "--mod-store" : "--mod",
                    text);
    }
    if (storeCount) {
        char error[256] = "";
        if (!write_profile(error, sizeof error)) fprintf(stderr, "mods: %s\n", error);
    }
    for (i = 0; i < sizeof natives / sizeof *natives; i++) {
        if ((m = find_mod(natives[i].id)) < 0 || !natives[i].init || mods[m].network || !is_supported(mods[m].id))
            continue;
        mods[m].init = natives[i].init;
        fill_api(&mods[m].api, mods[m].id);
        registering = m;
        mods[m].initialized = mods[m].init(&mods[m].api) == 0;
        registering = -1;
        if (!mods[m].initialized) fprintf(stderr, "mods: %s failed to initialize\n", mods[m].id);
    }
    for (m = 0; m < modCount; m++) {
        char path[1024];
        if (mods[m].native || !mods[m].enabled || !is_supported(mods[m].id)) continue;
        if (snprintf(path, sizeof path, "%s/%s/main.lua", modsDir, mods[m].id) >= (int)sizeof path) continue;
        fill_api(&mods[m].api, mods[m].id);
        registering = m;
        mods[m].initialized = port_lua_mod(&mods[m].api, path) == 0;
        registering = -1;
    }
    for (m = 0; m < modCount; m++) {
        int runnable = mods[m].initialized;
        if (mods[m].enabled && !runnable) {
            fprintf(stderr, "mods: %s is enabled but %s on the exact-source port yet; left off\n", mods[m].id,
                    !is_supported(mods[m].id) ? "has no hooks" : mods[m].native ? "is not linked" : "failed to load");
            mods[m].enabled = 0;
        }
        activeCount += mods[m].enabled;
        if (mods[m].enabled) {
            int j;
            note("%s on", mods[m].id);
            for (j = 0; j < mods[m].settingCount; j++)
                note("  %s.%s = %u", mods[m].id, mods[m].settings[j].name, mods[m].settings[j].value);
        }
    }
    note("%d manifests, %d enabled, %d handlers", modCount, activeCount, handlerCount);
}

int port_mods_active(void) { return activeCount > 0; }
int port_mods_loader_on(void) { return loaderOn; }
int port_game_enabled(const char *id) { return api_enabled(id); }

void port_mods_event(const char *name, void *payload) {
    int i;
    if (!activeCount) return;
    for (i = 0; i < handlerCount; i++)
        if (handlers[i].event && mods[handlers[i].mod].enabled && !strcmp(handlers[i].name, name))
            handlers[i].event(payload, handlers[i].user);
}

int port_mods_filter_int(const char *name, int value, int count, const int *extra) {
    int i;
    if (!activeCount) return value;
    for (i = 0; i < handlerCount; i++)
        if (handlers[i].filter && mods[handlers[i].mod].enabled && !strcmp(handlers[i].name, name))
            value = handlers[i].filter(value, extra, count, handlers[i].user);
    return value;
}
