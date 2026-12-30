/* SDL3 launcher. Scripts press the same controls as the mouse, by label. */
/* Paths and messages are bounded (the data folder is at most 3000 bytes); truncating snprintf is intended. */
#pragma GCC diagnostic ignored "-Wformat-truncation"
#include "launcher.h"
#if C2R_HOST_SDL == 3
#include "import.h"
#include "third_party/microui/microui.h"
#include <SDL3/SDL.h>
#include <dirent.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#ifdef C2R_RELEASE_VERSION
#define C2R_VERSION_TEXT C2R_RELEASE_VERSION
#else
#define C2R_VERSION_TEXT "0.2.2-dev"
#endif

/* The bundled font, linked into the program (path relative to the build's working directory, the repo root). */
#ifndef C2R_LAUNCHER_FONT
#define C2R_LAUNCHER_FONT "port/launcher/fonts/NotoSans-Regular.ttf"
#endif
__asm__(".section .rodata\n.balign 16\n.hidden c2r_launcher_font\n.globl c2r_launcher_font\nc2r_launcher_font:\n"
        ".incbin \"" C2R_LAUNCHER_FONT "\"\n.hidden c2r_launcher_font_end\n.globl c2r_launcher_font_end\n"
        "c2r_launcher_font_end:\n.byte 0\n.previous\n");
extern const unsigned char c2r_launcher_font[], c2r_launcher_font_end[];

/* ---- text: FreeType glyphs as white SDL textures, tinted per draw ---------------------------------------- */
#include "launcher-art.inc"

typedef struct {
    Uint32 cp;
    SDL_Texture *tex;
    int w, h, left, top, advance;
} Glyph;
typedef struct {
    FT_Face face;
    int ascender, height;
    Glyph glyphs[384];
    int count;
} Font;
static FT_Library ft;
static Font fontBody, fontTitle, fontStrong, fontSmall, fontMenu, fontAction, fontSection;
static float inputScale = 1;
static int menuSize;
static SDL_Renderer *renderer;
static SDL_Window *window;
static FILE *script;

static int open_font(Font *f, int pixels, const unsigned char *bytes, const unsigned char *end) {
    for (int i = 0; i < f->count; i++) SDL_DestroyTexture(f->glyphs[i].tex);
    if (f->face) FT_Done_Face(f->face);
    memset(f, 0, sizeof *f);
    if (FT_New_Memory_Face(ft, bytes, (FT_Long)(end - bytes), 0, &f->face) ||
        FT_Set_Pixel_Sizes(f->face, 0, (FT_UInt)(pixels * density + .5f)))
        return 0;
    f->ascender = (int)(f->face->size->metrics.ascender >> 6);
    f->height = (int)((f->face->size->metrics.height >> 6) / density + .5f);
    return 1;
}

/* Keep metrics in layout units and rasterize at the actual display density. */
static int resize_fonts(float scale, int title) {
    if (density == scale && menuSize == title) return 1;
    density = scale;
    menuSize = title;
    return open_font(&fontBody, 16, c2r_launcher_font, c2r_launcher_font_end) &&
           open_font(&fontSmall, 14, c2r_launcher_font, c2r_launcher_font_end) &&
           open_font(&fontStrong, 16, c2rBold, c2rBoldEnd) && open_font(&fontAction, 20, c2rBold, c2rBoldEnd) &&
           open_font(&fontSection, 19, c2rDisplay, c2rDisplayEnd) &&
           open_font(&fontTitle, 32, c2rDisplay, c2rDisplayEnd) &&
           open_font(&fontMenu, title, c2rDisplay, c2rDisplayEnd);
}

static Uint32 utf8_next(const char **p, const char *end) {
    const unsigned char *s = (const unsigned char *)*p;
    Uint32 cp = *s;
    int n = cp < 0x80 ? 0 : cp < 0xe0 ? 1 : cp < 0xf0 ? 2 : 3, i;
    if (n) cp &= 0x3f >> n;
    for (i = 1; i <= n; i++) {
        if (s + i >= (const unsigned char *)end || (s[i] & 0xc0) != 0x80) return *p += 1, '?';
        cp = cp << 6 | (s[i] & 0x3f);
    }
    *p += n + 1;
    return cp;
}

static Glyph *glyph(Font *f, Uint32 cp) {
    Glyph *g;
    FT_GlyphSlot slot;
    SDL_Surface *surface;
    int i, x, y;
    for (i = 0; i < f->count; i++)
        if (f->glyphs[i].cp == cp) return &f->glyphs[i];
    if (f->count == (int)(sizeof f->glyphs / sizeof *f->glyphs)) return cp == '?' ? NULL : glyph(f, '?');
    if (FT_Load_Char(f->face, cp, FT_LOAD_RENDER)) return cp == '?' ? NULL : glyph(f, '?');
    slot = f->face->glyph;
    g = &f->glyphs[f->count++];
    memset(g, 0, sizeof *g);
    g->cp = cp, g->w = (int)slot->bitmap.width, g->h = (int)slot->bitmap.rows;
    g->left = slot->bitmap_left, g->top = slot->bitmap_top, g->advance = (int)(slot->advance.x >> 6);
    if (f == &fontMenu) g->advance += (int)SDL_roundf(menuSize * density * .038f);
    if (g->w && g->h && (surface = SDL_CreateSurface(g->w, g->h, SDL_PIXELFORMAT_RGBA32))) {
        for (y = 0; y < g->h; y++)
            for (x = 0; x < g->w; x++) {
                Uint8 *px = (Uint8 *)surface->pixels + y * surface->pitch + x * 4;
                px[0] = px[1] = px[2] = 255;
                px[3] = slot->bitmap.buffer[y * slot->bitmap.pitch + x];
            }
        g->tex = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_DestroySurface(surface);
        if (g->tex) SDL_SetTextureBlendMode(g->tex, SDL_BLENDMODE_BLEND);
    }
    return g;
}

static int text_width_n(mu_Font font, const char *s, int len) {
    Font *f = font ? font : &fontBody;
    const char *end = s + (len < 0 ? (int)strlen(s) : len);
    int w = 0;
    while (s < end) {
        Glyph *g = glyph(f, utf8_next(&s, end));
        if (g) w += g->advance;
    }
    return (int)(w / density + .5f);
}
static int text_height(mu_Font font) { return (font ? (Font *)font : &fontBody)->height; }

/* Everything drawn in the last frame, for the script's `expect`. */
static char drawn[65536];
static size_t drawnLength;

static void draw_text(Font *f, const char *s, int x, int y, mu_Color c) {
    const char *end = s + strlen(s);
    int px = (int)SDL_roundf(x * density), py = (int)SDL_roundf(y * density);
    size_t n = strlen(s);
    if (drawnLength + n + 2 < sizeof drawn)
        memcpy(drawn + drawnLength, s, n), drawnLength += n, drawn[drawnLength++] = '\n';
    while (s < end) {
        Glyph *g = glyph(f, utf8_next(&s, end));
        if (!g) continue;
        if (g->tex) {
            SDL_FRect dst = {px + g->left, py + f->ascender - g->top, g->w, g->h};
            SDL_SetTextureColorMod(g->tex, c.r, c.g, c.b);
            SDL_SetTextureAlphaMod(g->tex, c.a);
            SDL_RenderTexture(renderer, g->tex, NULL, &dst);
        }
        px += g->advance;
    }
}

/* ---- state -------------------------------------------------------------------------------------------- */
enum { SCREEN_WELCOME, SCREEN_PLAY, SCREEN_SETTINGS, SCREEN_LOGS, SCREEN_SAVES, SCREEN_MODS, SCREEN_NEWS };
static const char *const SCREEN_NAMES[] = {"welcome", "play", "settings", "logs", "saves", "mods", "news"};
enum { JOB_NONE, JOB_IMPORT, JOB_VERIFY, JOB_VERIFY_DEEP };
static mu_Context *ctx;
static const char *self, *dataDir;
static LauncherSettings settings;
static int screen, gameReady;
static char gameStatus[512], notice[1200];
static ImportJob job;
static SDL_Thread *worker;
static int jobKind, jobForce;
static char jobApk[4096];
static SDL_Mutex *pendingLock;
static char pendingPath[4096]; /* the file dialog's answer (its callback may run on another thread) */
static int dialogAnswered;
static SDL_Process *game;
static char gameLog[4096];
static int lastExit = -1, rebinding = -1, profileLock = -1;
static char backupNote[512];
static char candidates[8][4096];
static int ncandidates;
static char logNames[32][128], logTail[12288];
/* The folder whose game/ is used, and old 0.1.x save folders found. */
static const char *gameRoot;
static char oldSaves[4][4096];
static int nOldSaves;
static int nlogs, selectedLog = -1;

#include "launcher-widgets.inc"

static void scan_candidates(void) {
    const char *home = getenv("HOME");
    char dirs[3][4096], *slash;
    int d;
    ncandidates = 0;
    snprintf(dirs[0], sizeof dirs[0], "%s", self);
    if ((slash = strrchr(dirs[0], '/'))) *slash = 0;
    snprintf(dirs[1], sizeof dirs[1], "%s/Downloads", home ? home : ".");
    snprintf(dirs[2], sizeof dirs[2], "%s", dataDir);
    for (d = 0; d < 3; d++) {
        DIR *dir = opendir(dirs[d]);
        struct dirent *e;
        while (dir && (e = readdir(dir)) && ncandidates < 8) {
            char path[4096];
            struct stat st;
            size_t len = strlen(e->d_name);
            if (len < 5 || strcasecmp(e->d_name + len - 4, ".apk")) continue;
            if (snprintf(path, sizeof path, "%s/%s", dirs[d], e->d_name) >= (int)sizeof path) continue;
            if (!stat(path, &st) && S_ISREG(st.st_mode) && st.st_size == IMPORT_APK_SIZE)
                snprintf(candidates[ncandidates++], sizeof candidates[0], "%s", path);
        }
        if (dir) closedir(dir);
    }
}

static void check_game(void) {
    const char *dir = import_game_dir(gameRoot);
    ImportJob quick;
    memset(&quick, 0, sizeof quick);
    gameReady = dir && import_startup(gameRoot, &quick);
    snprintf(gameStatus, sizeof gameStatus, "%s", gameReady ? quick.message : dir ? quick.message : "No game files yet.");
}

static int worker_main(void *unused) {
    (void)unused;
    if (jobKind == JOB_IMPORT) import_apk(jobApk, dataDir, 0, jobForce, &job);
    else import_verify(gameRoot, jobKind == JOB_VERIFY_DEEP, &job);
    return 0;
}

static int job_running(void) {
    return worker && __atomic_load_n(&job.stage, __ATOMIC_ACQUIRE) != IMPORT_DONE &&
           __atomic_load_n(&job.stage, __ATOMIC_ACQUIRE) != IMPORT_FAILED;
}

static void start_job(int kind, const char *apk) {
    if (worker) return;
    memset(&job, 0, sizeof job);
    job.stage = IMPORT_HASHING;
    jobKind = kind;
    jobForce = gameReady; /* Settings -> Re-import APK re-extracts even when the import is intact */
    if (apk) snprintf(jobApk, sizeof jobApk, "%s", apk);
    notice[0] = 0;
    if (page) page->scroll.y = 0;
    worker = SDL_CreateThread(worker_main, "c2r-import", NULL);
    if (!worker) snprintf(notice, sizeof notice, "Cannot start the import: %s", SDL_GetError());
}

/* The import or check finished: join the worker and show the result. */
static void finish_job(void) {
    if (!worker || job_running()) return;
    SDL_WaitThread(worker, NULL);
    worker = NULL;
    check_game();
    if (job.stage == IMPORT_DONE) {
        snprintf(notice, sizeof notice, "%s", job.message);
        if (jobKind == JOB_IMPORT && gameReady) {
            screen = SCREEN_PLAY;
            keyboard = 0;
            rebinding = -1;
        }
    } else snprintf(notice, sizeof notice, "%s", job.message[0] ? job.message : "The import failed.");
    printf("launcher: job %s: %s: %s\n", jobKind == JOB_IMPORT ? "import" : "verify",
           job.stage == IMPORT_DONE ? job.status : job.verdict[0] && strcmp(job.verdict, "ok") ? job.verdict : job.status,
           job.message);
    fflush(stdout);
}

static void SDLCALL dialog_done(void *unused, const char *const *files, int filter) {
    (void)unused, (void)filter;
    SDL_LockMutex(pendingLock);
    snprintf(pendingPath, sizeof pendingPath, "%s", files && files[0] ? files[0] : "");
    dialogAnswered = 1;
    SDL_UnlockMutex(pendingLock);
}

static int app_ui_take_path(const char *path); /* launcher-tabs.inc */
static void switch_screen(int target);
static void take_pending(void) {
    char path[4096];
    SDL_LockMutex(pendingLock);
    int answered = dialogAnswered;
    dialogAnswered = 0;
    snprintf(path, sizeof path, "%s", pendingPath);
    pendingPath[0] = 0;
    SDL_UnlockMutex(pendingLock);
    if (answered && app_ui_take_path(path)) return;
    if (path[0]) start_job(JOB_IMPORT, path);
}

static void open_folder(const char *path) {
    char url[4200];
    if (script) return;
    import_mkdirs(path);
    snprintf(url, sizeof url, "file://%s", path);
    if (!SDL_OpenURL(url)) snprintf(notice, sizeof notice, "Cannot open %s: %s", path, SDL_GetError());
}

/* ---- logs --------------------------------------------------------------------------------------------- */
static int newest_first(const void *a, const void *b) { return strcmp((const char *)b, (const char *)a); }

static void scan_logs(void) {
    char path[4096];
    DIR *dir;
    struct dirent *e;
    nlogs = 0;
    snprintf(path, sizeof path, "%s/logs", dataDir);
    if (!(dir = opendir(path))) return;
    while ((e = readdir(dir)) && nlogs < 32) {
        size_t len = strlen(e->d_name);
        if (len > 4 && len < sizeof logNames[0] && !strcmp(e->d_name + len - 4, ".log"))
            snprintf(logNames[nlogs++], sizeof logNames[0], "%s", e->d_name);
    }
    closedir(dir);
    qsort(logNames, (size_t)nlogs, sizeof logNames[0], newest_first);
}

static void load_tail(int index) {
    char path[4096];
    FILE *f;
    long size, from;
    size_t n;
    selectedLog = index;
    logTail[0] = 0;
    if (index < 0 || index >= nlogs) return;
    snprintf(path, sizeof path, "%s/logs/%s", dataDir, logNames[index]);
    if (!(f = fopen(path, "rb"))) return;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    from = size > (long)sizeof logTail - 1 ? size - (long)sizeof logTail + 1 : 0;
    fseek(f, from, SEEK_SET);
    n = fread(logTail, 1, sizeof logTail - 1, f);
    logTail[n] = 0;
    fclose(f);
}

/* ---- Play ----------------------------------------------------------------------------------------------- */
static void play(void) {
    char **argv, stamp[64], logs[4096];
    const char *dir = import_game_dir(gameRoot);
    SDL_PropertiesID props;
    SDL_IOStream *log;
    time_t now = time(NULL);
    struct tm tm;
    int i;
    if (game || !dir) return;
    if (profileLock < 0) return; /* the Play screen already shows why (backupNote, in red) */
    if (launcher_backup_saves(dataDir, 10, backupNote, sizeof backupNote) < 0) {
        snprintf(notice, sizeof notice, "Not starting: %s", backupNote);
        return;
    }
    if (!(argv = launcher_play_args(self, dataDir, dir, &settings))) {
        snprintf(notice, sizeof notice, "The game arguments are too long.");
        return;
    }
    snprintf(logs, sizeof logs, "%s/logs", dataDir);
    import_mkdirs(logs);
    gmtime_r(&now, &tm);
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H-%M-%SZ", &tm);
    snprintf(gameLog, sizeof gameLog, "%s/%s.log", logs, stamp);
    if (!(log = SDL_IOFromFile(gameLog, "w"))) {
        snprintf(notice, sizeof notice, "Cannot write the log %s: %s", gameLog, SDL_GetError());
        return;
    }
    SDL_IOprintf(log, "# chroisen2r launcher: started");
    for (i = 0; argv[i]; i++) SDL_IOprintf(log, " %s", argv[i]);
    SDL_IOprintf(log, "\n# %s\n", backupNote);
    SDL_FlushIO(log);
    props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_REDIRECT);
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_POINTER, log);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_REDIRECT);
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_POINTER, log);
    game = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    SDL_CloseIO(log);
    if (!game) snprintf(notice, sizeof notice, "Cannot start the game: %s", SDL_GetError());
    else snprintf(notice, sizeof notice, "Game running. See Logs for this session.");
    printf("launcher: play %s\n", game ? gameLog : SDL_GetError());
    fflush(stdout);
}

static void poll_game(void) {
    int code = 0;
    if (!game || !SDL_WaitProcess(game, false, &code)) return;
    SDL_DestroyProcess(game);
    game = NULL;
    lastExit = code;
    scan_logs();
    if (code) {
        snprintf(notice, sizeof notice, "The game stopped with exit code %d. The log is below.", code);
        screen = SCREEN_LOGS;
        load_tail(0);
    } else snprintf(notice, sizeof notice, "The game exited normally.");
    printf("launcher: game exited %d\n", code);
    fflush(stdout);
}

/* ---- screens ----------------------------------------------------------------------------------------- */
static void progress_bar(double value, const char *label) {
    mu_Rect r, fill;
    char text[160];
    r = row(fontBody.height + 16);
    snprintf(text, sizeof text, "%s   %d%%", label, (int)(value * 100 + 0.5));
    label_at(&fontBody, text, r.x, r.y + fontBody.height / 2, TEXT);
    r.y += fontBody.height + 8;
    r.h = 5;
    fill = r;
    fill.w = (int)(r.w * (value < 0 ? 0 : value > 1 ? 1 : value));
    mu_draw_rect(ctx, r, BORDER);
    mu_draw_rect(ctx, fill, ACCENT);
}

static void job_progress(void) {
    static const char *const stages[] = {
        "", "Checking the APK (SHA-256)", "Checking files", "Importing game files", "Done", "Failed"};
    int stage = __atomic_load_n(&job.stage, __ATOMIC_ACQUIRE);
    if (job_running()) progress_bar(job.progress, stages[stage]);
}

static void notice_line(void) {
    if (notice[0])
        paragraph(notice, strstr(notice, "Cannot") || strstr(notice, "not ") || strstr(notice, "stopped") ||
                                  strstr(notice, "failed") || strstr(notice, "missing")
                              ? BAD
                              : GOOD);
}

static void screen_welcome(void) {
    mu_Rect r;
    notice_line();
    {
        if (!notice[0] && strcmp(gameStatus, "No game files yet.")) paragraph(gameStatus, BAD);
        paragraph("Choose your Android copy of The Chronicles of Chroisen 2 (APK 1.0.6).", TEXT);
        paragraph("The launcher checks the APK and copies the game files. It never changes or uploads your APK.", DIM);
        if (!worker) {
            r = row(88);
            if (primary(mu_rect(r.x, r.y + 12, 240, 60), "Choose APK...", 1)) {
                static const SDL_DialogFileFilter filter[] = {{"Android app (*.apk)", "apk"}};
                if (!script) SDL_ShowOpenFileDialog(dialog_done, NULL, window, filter, 1, NULL, false);
            }
            label_at(&fontBody, "or drop the APK here", r.x + 264, r.y + 42, DIM);
            if (ncandidates) section("Found nearby");
            for (int i = 0; i < ncandidates; i++) {
                char label[200];
                const char *base = strrchr(candidates[i], '/');
                snprintf(label, sizeof label, "Use %s", base ? base + 1 : candidates[i]);
                mu_push_id(ctx, &i, sizeof i);
                if (action(row(40), label, 0, 0)) start_job(JOB_IMPORT, candidates[i]);
                mu_pop_id(ctx);
            }
        }
    }
    if (worker) job_progress();
}

#ifdef C2R_APP_SHELL /* Saves, Mods and News screens (tools/src/port-build.ts sets it with port/app) */
#include "launcher-tabs.inc"
#else
static int app_ui_take_path(const char *path) { return (void)path, 0; }
static void app_ui_logs(mu_Rect title) { (void)title; }
static void app_ui_screen(void) { screen = SCREEN_PLAY; }
#endif

/* The emblem and the labels scale together, independent of the artwork crop. */
static void menu_plate(mu_Rect r, const char *name, int target, int enabled) {
    int state = IDLE;
    int hit = enabled && control(name, inset(r, 6), 0, &state);
    if (state == PRESSED) r.y += 2;
    mu_draw_icon(ctx, target == SCREEN_PLAY && enabled ? IC_CRIMSON : IC_PLATE, r, TEXT);
    if (state && (!keyboard || state == FOCUSED)) mu_draw_icon(ctx, IC_LIGHT, r, TEXT);
    Font *f = text_width_n(&fontMenu, name, -1) < r.w * 3 / 5 ? &fontMenu : &fontStrong;
    mu_Rect shadow = r;
    shadow.y += 2;
    centered(f, name, shadow, mu_color(0, 0, 0, 220));
    centered(f, name, r, enabled ? TEXT : DIM);
    if (hit) {
        if (target == SCREEN_PLAY) play();
        else switch_screen(target);
    }
}

static int menu_center(void) {
    return (viewW + mu_min(viewH * 95 / 100, viewW * 57 / 100)) / 2;
}

static void screen_play(void) {
    const char *caption = game              ? "Game running..."
                          : profileLock < 0 ? "Play (locked)"
                          : worker          ? "Checking..."
                                            : "Play";
    int w = mu_min(420, mu_min(viewW * 36 / 100, viewH * 60 / 100));
    int h = w / 5;
    int cx = menu_center();
    int x = cx - w / 2;
#ifdef C2R_APP_SHELL
    const int count = 4;
#else
    const int count = 2;
#endif
    int y = (viewH - count * h) / 2;
    if (!nOldSaves || game) mu_draw_icon(ctx, IC_CREST, mu_rect(x, y - h, w, h), TEXT);
    menu_plate(mu_rect(x, y, w, h), caption, SCREEN_PLAY, gameReady && !worker && !game && profileLock >= 0);
#ifdef C2R_APP_SHELL
    menu_plate(mu_rect(x, y + h, w, h), "Saves", SCREEN_SAVES, 1);
    menu_plate(mu_rect(x, y + 2 * h, w, h), "Mods", SCREEN_MODS, 1);
#endif
    menu_plate(mu_rect(x, y + (count - 1) * h, w, h), "Settings", SCREEN_SETTINGS, 1);
    mu_draw_icon(ctx, IC_POINT, mu_rect(x, y + count * h, w, h), TEXT);
}

static int show_quick_check(void) {
    return (nOldSaves && !game) ||
           (jobKind == JOB_IMPORT && !worker && notice[0] && !strcmp(notice, job.message));
}

static void home_notices(void) {
    if (worker) job_progress();
    if (show_quick_check()) {
        const char *suffix = strstr(gameStatus, " of Chroisen2 ");
        char files[128];
        snprintf(files, sizeof files, "%.*s", suffix ? (int)(suffix - gameStatus) : -1, gameStatus);
        label_at(&fontSmall, files, margin, row(18).y + 9, DIM);
    }
    if (nOldSaves && !game) {
        char label[80];
        for (int i = 0; i < nOldSaves; ++i) {
            mu_Rect pathBox = mu_rect(margin + 20, 0, contentW - 40, 0);
            int lines = wrap(&fontSmall, oldSaves[i], pathBox, DIM, 0);
            mu_Rect offer = row(68 + lines);
            mu_draw_rect(ctx, offer, SURFACE);
            label_at(&fontStrong, "Saves from an earlier Chroisen2R were found", offer.x + 20, offer.y + 22, LIGHT);
            label_at(&fontSmall, "Your current saves will be backed up first.", offer.x + 20, offer.y + 44, TEXT);
            pathBox.y = offer.y + 56;
            wrap(&fontSmall, oldSaves[i], pathBox, DIM, 1);
            snprintf(label, sizeof label,
                     i ? "Import saves from the old Chroisen2R (%d)" : "Import saves from the old Chroisen2R", i + 1);
            if (profileLock >= 0 && action(mu_rect(offer.x + offer.w - 336, offer.y + 12, 320, 40), label, 1, 0)) {
                if (launcher_import_old_saves(dataDir, oldSaves[i], 10, notice, sizeof notice)) {
                    nOldSaves = 0;
                    launcher_load(dataDir, &settings);
#ifdef C2R_APP_SHELL
                    appNMods = -1;
#endif
                }
                printf("launcher: %s\n", notice);
                fflush(stdout);
            }
        }
    }

    notice_line();
    if (backupNote[0]) paragraph(backupNote, profileLock < 0 ? BAD : DIM);
    if (lastExit >= 0 && !game && notice[0] && action(row(40), "Logs", 0, IC_LOG)) switch_screen(SCREEN_LOGS);
}

static void choice_row(const char *title, const char *const *labels, int count, int *value) {
    mu_Rect r = row(48);
    divider(r);
    int choice = choices(r, title, labels, count, *value, 1);
    if (choice != *value) {
        *value = choice;
        launcher_save(dataDir, &settings);
    }
}

static void fullscreen(void);

static void screen_settings(void) {
    static const char *const scales[] = {"1x", "2x", "3x", "4x"}, *const filters[] = {"nearest", "linear"},
                             *const onOff[] = {"windowed", "fullscreen"};
    notice_line();
    if (worker) job_progress();
    mu_Rect display = row(44);
    label_at(&fontSection, "Display", display.x, display.y + 24, LIGHT);
    char resolution[64];
    snprintf(resolution, sizeof resolution, "%d × %d", 800 * settings.scale, 480 * settings.scale);
    label_at(&fontSmall, resolution, display.x + 120, display.y + 24, DIM);
    int advanced = action(mu_rect(display.x + display.w - 368, display.y + 3, 140, 38), "Advanced", 0, 0);
    if (action(mu_rect(display.x + display.w - 220, display.y + 3, 220, 38), "Launcher fullscreen", 0,
               SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN ? IC_RESTORE : IC_FULL)) fullscreen();
    divider(display);
    int scale = settings.scale - 1;
    choice_row("Window size", scales, 4, &scale);
    if (settings.scale != scale + 1) settings.scale = scale + 1, launcher_save(dataDir, &settings);
    choice_row("Display mode", onOff, 2, &settings.fullscreen);
    choice_row("Scaling", launcherScaleModes, 3, &settings.scaleMode);
    choice_row("Filter", filters, 2, &settings.linear);
    mu_Rect sound = row(44);
    label_at(&fontSection, "Audio", sound.x, sound.y + 24, LIGHT);
    divider(sound);
    label_at(&fontSmall, "Mute", sound.x + sound.w - 146, sound.y + 24, TEXT);
    if (toggle(mu_rect(sound.x + sound.w - 110, sound.y + 4, 110, 36), "Mute", settings.mute ? "Unmute" : "Mute",
               settings.mute, 1)) {
        settings.mute = !settings.mute;
        launcher_save(dataDir, &settings);
    }
    for (int i = 0; i < 2; i++) {
        int *v = i ? &settings.effects : &settings.music;
        const char *name = i ? "Effects volume" : "Music volume";
        mu_Rect r = row(48);
        divider(r);
        label_at(&fontBody, name, r.x + 16, r.y + 24, TEXT);
        int next = slide(mu_rect(r.x + r.w - 496, r.y + 6, 488, 36), name, *v, 0, 100, 5, 1);
        if (next != *v) *v = next, launcher_save(dataDir, &settings);
    }
    section("Keyboard");
    paragraph("Click in the game to use touch controls. Press F11 for fullscreen.", DIM);
    for (int a = 0; a < BIND_ACTIONS; ++a) {
        char keys[160] = "", label[64];
        for (int k = 0; k < BIND_KEYS && settings.keys[a][k][0]; ++k)
            snprintf(keys + strlen(keys), sizeof keys - strlen(keys), "%s%s", k ? ", " : "", settings.keys[a][k]);
        mu_Rect r = row(48);
        divider(r);
        label_at(&fontStrong, launcherActions[a], r.x + 16, r.y + 24, TEXT);
        label_at(&fontBody, rebinding == a ? "press a key..." : keys, r.x + 160, r.y + 24, rebinding == a ? LIGHT : DIM);
        snprintf(label, sizeof label, "Rebind %s", launcherActions[a]);
        if (action(mu_rect(r.x + r.w - 304, r.y + 6, 144, 36), label, rebinding == a, 0)) rebinding = a;
        snprintf(label, sizeof label, "Reset %s", launcherActions[a]);
        if (action(mu_rect(r.x + r.w - 152, r.y + 6, 136, 36), label, 0, 0)) {
            char names[BIND_ACTIONS][BIND_KEYS][32];
            host_bindings(NULL, names);
            memcpy(settings.keys[a], names[a], sizeof names[a]);
            launcher_save(dataDir, &settings);
        }
    }
    section("Advanced");
    if (advanced) {
        page->scroll.y += ctx->last_rect.y - page->body.y;
        if (keyboard) keyboard = mu_get_id(ctx, "Logs", 4);
    }
    paragraph(gameStatus, gameReady ? GOOD : BAD);
    actions(2, 216);
    if (button("Logs")) switch_screen(SCREEN_LOGS);
    if (button("Open data folder")) open_folder(dataDir);
    if (!worker) {
        actions(2, 216);
        if (button("Verify game files")) start_job(JOB_VERIFY_DEEP, NULL);
        if (button("Re-import APK...")) {
            static const SDL_DialogFileFilter filter[] = {{"Android app (*.apk)", "apk"}};
            if (!script) SDL_ShowOpenFileDialog(dialog_done, NULL, window, filter, 1, NULL, false);
        }
    }
    section("Save backups");
    paragraph("The newest 10 copies are kept. Playing or restoring creates a backup first.", DIM);
    char names[5][40], label[32];
    int n = launcher_list_backups(dataDir, names, 5);
    for (int b = 0; b < n; ++b) {
        mu_Rect r = row(48);
        divider(r);
        label_at(&fontBody, names[b], r.x + 16, r.y + 24, TEXT);
        snprintf(label, sizeof label, "Restore %d", b + 1);
        if (!game && profileLock >= 0 && action(mu_rect(r.x + r.w - 152, r.y + 6, 136, 36), label, 0, 0)) {
            launcher_restore_backup(dataDir, names[b], 10, notice, sizeof notice);
            printf("launcher: %s\n", notice);
            fflush(stdout);
        }
    }
    actions(1, 216);
    if (button("Open backups folder")) {
        char path[4096];
        snprintf(path, sizeof path, "%s/backups", dataDir);
        open_folder(path);
    }
}

static void screen_logs(void) {
    mu_Rect title = row(64);
    notice_line();
    if (action(mu_rect(title.x + title.w - 384, title.y + 20, 184, 40), "Open logs folder", 0, IC_FOLDER)) {
        char path[4096];
        snprintf(path, sizeof path, "%s/logs", dataDir);
        open_folder(path);
    }
    app_ui_logs(title);
    label_at(&fontSection, "Recent sessions", title.x, title.y + 40, LIGHT);
    divider(title);
    if (lastExit >= 0 && !notice[0]) {
        char status[40];
        snprintf(status, sizeof status, "Last exit %d", lastExit);
        label_at(&fontSmall, status, title.x + 184, title.y + 40, lastExit ? BAD : DIM);
    }
    if (!nlogs) {
        paragraph("No game logs yet. Each Play writes one.", DIM);
        return;
    }
    int count = mu_min(6, nlogs);
    int h = wrap(&fontSmall, logTail, mu_rect(0, 0, contentW - 288, 0), GOOD, 0);
    mu_Rect r = row(mu_max(h + 40, mu_max(count * 46, page->body.h - 96)));
    for (int i = 0; i < count; i++) {
        mu_Rect entry = mu_rect(r.x, r.y + i * 46, 232, 40);
        int state;
        if (control(logNames[i], entry, 0, &state)) load_tail(i);
        cut_box(entry, surface(state, i == selectedLog ? ACTIVE : SURFACE, HOVER));
        mu_push_clip_rect(ctx, inset(entry, 4));
        icon(IC_LOG, entry.x + 10, entry.y + 20, 18, i == selectedLog ? LIGHT : DIM);
        label_at(&fontSmall, logNames[i], entry.x + 36, entry.y + 20, i == selectedLog ? TEXT : DIM);
        mu_pop_clip_rect(ctx);
    }
    mu_Rect body = mu_rect(r.x + 248, r.y, r.w - 248, r.h);
    mu_draw_rect(ctx, body, SURFACE);
    wrap(&fontSmall, logTail, inset(body, 20), GOOD, 1);
}

static void switch_screen(int target) {
    screen = target;
    keyboard = 0;
    notice[0] = 0;
    rebinding = -1;
    if (page) page->scroll.y = 0;
    if (!game && profileLock >= 0) backupNote[0] = 0;
    if (screen == SCREEN_LOGS) scan_logs(), load_tail(nlogs ? 0 : -1);
#ifdef C2R_APP_SHELL
    appDeleteAsk = -1;
    if (screen == SCREEN_MODS || screen == SCREEN_PLAY) appNMods = -1;
    if (screen == SCREEN_SAVES) app_scan_imports();
#endif
}

static void fullscreen(void) { SDL_SetWindowFullscreen(window, !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)); }

static void panel_link(int target, const char *title) {
    mu_Rect r = mu_rect(header.x + header.w - 132, header.y + 12, 132, 40);
    if (action(r, title, 0, IC_ARROW)) switch_screen(target);
}

/* Notices can scroll independently without moving the menu or covering Play. */
static mu_Rect message_box(int width, int height) {
    panelLeft = 0;
    int offer = nOldSaves && !game;
    int messages = notice[0] || backupNote[0] || offer || worker;
    int boxW = offer ? mu_min(width - 40, 922) : mu_min(width / 2, 556);
    mu_Rect area = mu_rect(0, 0, boxW - 44, 0);
    int textH = wrap(&fontBody, notice, area, TEXT, 0) + wrap(&fontBody, backupNote, area, DIM, 0);
    int boxH = 50 + textH + (worker ? 48 : 0) + (lastExit >= 0 && !game ? 48 : 0);
    if (show_quick_check()) boxH += 26;
    if (offer) boxH = mu_min(height / 4 - 6, 162);
    mu_Rect box = mu_rect(offer ? (width - boxW) / 2 : 16, 10, boxW, mu_clamp(boxH, 80, height / 3));
    mu_Rect body = inset(box, 14);
    margin = body.x + 8;
    contentW = body.w - 16;
    if (messages) mu_draw_icon(ctx, IC_FRAME, box, mu_color(255, 255, 255, 244));
    return body;
}

/* Keep the frame and navigation outside microui's scrolling clip. */
static mu_Rect panel_frame(int current, int width, int height) {
    int w = mu_clamp(width * 68 / 100, 770, 868);
    int h = height - 52;
    if (current == SCREEN_WELCOME) h = mu_min(h, 278 + ncandidates * 48 + (notice[0] ? 76 : 0));
    if (current == SCREEN_SAVES && nOldSaves) w = mu_min(width - 60, 934);
    int right = mu_min(width - 30, (width + height * 18 / 10) / 2 - 30);
    mu_Rect frame = mu_rect(right - w, (height - h) / 2, w, h);
    panelLeft = frame.x;
    mu_Rect body = mu_rect(frame.x + 22, frame.y + 84, frame.w - 44, frame.h - 108);
    margin = body.x + 16;
    contentW = body.w - 32;
    mu_draw_rect(ctx, mu_rect(0, 0, width, height), mu_color(7, 3, 10, 139));
    mu_draw_icon(ctx, IC_FRAME, frame, mu_color(255, 255, 255, 248));
    header = mu_rect(margin, frame.y + 14, contentW, 64);
    static const char *const titles[] = {"Welcome to Chroisen2R", "", "Settings", "Logs", "Saves", "Mods", "What's new"};
    int cx = header.x + header.w / 2;
    mu_draw_icon(ctx, IC_POINT, mu_rect(cx - 116, header.y - 24, 232, 46), TEXT);
    centered(current == SCREEN_WELCOME ? &fontSection : &fontTitle, titles[current], header, TEXT);
    mu_draw_rect(ctx, mu_rect(margin, header.y + 64, contentW, 1), mu_color(145, 108, 102, 255));
#ifdef C2R_APP_SHELL
    if (current == SCREEN_SAVES) panel_link(SCREEN_MODS, "Mods");
    if (current == SCREEN_MODS || current == SCREEN_SETTINGS || current == SCREEN_WELCOME)
        panel_link(SCREEN_NEWS, "News");
#endif
    if ((current == SCREEN_NEWS || current == SCREEN_LOGS) && gameReady) panel_link(SCREEN_SETTINGS, "Settings");
    if (current == SCREEN_WELCOME && action(mu_rect(header.x, header.y + 12, 132, 40), "Logs", 0, IC_LOG))
        switch_screen(SCREEN_LOGS);
    if (current != SCREEN_WELCOME) {
        mu_Rect back = mu_rect(header.x, header.y + 12, 132, 40);
        int state;
        if (named_control(gameReady ? "Play" : "Setup", "Back", back, 0, &state))
            switch_screen(gameReady ? SCREEN_PLAY : SCREEN_WELCOME);
        mu_draw_icon(ctx, IC_BUTTON, back, state ? TEXT : DIM);
        if (state) cut_box(inset(back, 2), ACTIVE);
        centered(&fontBody, "‹   Back", back, TEXT);
    }
    return body;
}

static void frame(int width, int height) {
    static char shownNotice[sizeof notice];
    static int oldScreen = -1;
    viewW = width;
    viewH = height;
    nbuttons = 0;
    mu_begin(ctx);
    if (!gameReady && screen != SCREEN_LOGS && screen != SCREEN_NEWS) screen = SCREEN_WELCOME;
    mu_Rect bounds = mu_rect(0, 0, width, height);
    mu_get_container(ctx, "launcher")->rect = bounds;
    mu_begin_window_ex(ctx, "launcher", bounds, MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOFRAME | MU_OPT_NOSCROLL);
    now = SDL_GetTicks();
    int current = screen;
    int home = current == SCREEN_PLAY;
    if (current != oldScreen || strcmp(shownNotice, notice)) {
        if (page && (current != oldScreen || notice[0])) page->scroll.y = 0;
        snprintf(shownNotice, sizeof shownNotice, "%s", notice);
        oldScreen = current;
    }
    mu_Rect body = home ? message_box(width, height) : panel_frame(current, width, height);
    if (home) screen_play();
    mu_layout_set_next(ctx, body, 0);
    mu_begin_panel_ex(ctx, "page", MU_OPT_NOFRAME);
    page = mu_get_current_container(ctx);
    if (current == screen) {
        if (current == SCREEN_WELCOME) screen_welcome();
        else if (home) home_notices();
        else if (current == SCREEN_SETTINGS) screen_settings();
        else if (current >= SCREEN_SAVES) app_ui_screen();
        else screen_logs();
    }
    if (!home) row(12);
    mu_end_panel(ctx);
    if (home) {
        mu_Rect version = mu_rect(menu_center() - 140, height - 56, 280, 40);
        const char *tag = "Chroisen2R " C2R_VERSION_TEXT;
#ifdef C2R_APP_SHELL
        int state;
        if (control("News", version, 0, &state)) switch_screen(SCREEN_NEWS);
        if (state) tag = "News   ·   Chroisen2R " C2R_VERSION_TEXT;
        int x = version.x + (version.w - text_width_n(&fontSmall, tag, -1) - 28) / 2;
        icon(IC_NEWS, x, version.y + 20, 18, state ? LIGHT : DIM);
        label_at(&fontSmall, tag, x + 28, version.y + 20, state ? LIGHT : GOOD);
#else
        centered(&fontSmall, tag, version, DIM);
#endif
    }
    mu_end_window(ctx);
    mu_end(ctx);
    activate = 0;
    adjusting = 0;
}

static void render(void) {
    mu_Command *cmd = NULL;
    drawnLength = 0;
    SDL_SetRenderDrawColor(renderer, 12, 5, 11, 255);
    SDL_RenderClear(renderer);
    backdrop(renderer, panelLeft);
    while (mu_next_command(ctx, &cmd)) {
        if (cmd->type == MU_COMMAND_TEXT)
            draw_text(cmd->text.font ? cmd->text.font : &fontBody, cmd->text.str, cmd->text.pos.x, cmd->text.pos.y,
                      cmd->text.color);
        else if (cmd->type == MU_COMMAND_RECT) {
            SDL_FRect r = pixels(cmd->rect.rect);
            SDL_SetRenderDrawColor(renderer, cmd->rect.color.r, cmd->rect.color.g, cmd->rect.color.b,
                                   cmd->rect.color.a);
            SDL_RenderFillRect(renderer, &r);
        } else if (cmd->type == MU_COMMAND_ICON) paint_icon(renderer, &cmd->icon);
        else if (cmd->type == MU_COMMAND_CLIP) {
            SDL_Rect r = clip_pixels(cmd->clip.rect);
            SDL_SetRenderClipRect(renderer, cmd->clip.rect.w >= 0x1000000 ? NULL : &r);
        }
    }
    SDL_SetRenderClipRect(renderer, NULL);
    drawn[drawnLength] = 0;
}

static void navigate(SDL_Keycode key, int shift) {
    int at = 0;
    while (at < nlastButtons && lastButtons[at].id != keyboard) at++;
    if (key == SDLK_F11)
        fullscreen();
    else if (key == SDLK_ESCAPE) {
        keyboard = 0;
        if (screen != SCREEN_PLAY) switch_screen(gameReady ? SCREEN_PLAY : SCREEN_WELCOME);
    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) {
        if (at < nlastButtons)
            activate = keyboard;
        else if (!keyboard && gameReady && screen == SCREEN_PLAY && !worker)
            play();
    } else if (page && (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN || key == SDLK_HOME || key == SDLK_END)) {
        keyboard = 0;
        if (key == SDLK_HOME || key == SDLK_END)
            page->scroll.y = key == SDLK_HOME ? 0 : page->content_size.y;
        else
            page->scroll.y += (key == SDLK_PAGEUP ? -1 : 1) * (page->body.h - 64);
    } else if (nlastButtons &&
               (key == SDLK_TAB || key == SDLK_UP || key == SDLK_LEFT || key == SDLK_DOWN || key == SDLK_RIGHT)) {
        int direction = key == SDLK_UP || key == SDLK_LEFT || (key == SDLK_TAB && shift) ? -1 : 1;
        if (at < nlastButtons && lastButtons[at].slider && (key == SDLK_LEFT || key == SDLK_RIGHT)) {
            adjusting = direction;
            return;
        }
        if (at == nlastButtons && direction > 0) at = -1;
        at = (at + direction + nlastButtons) % nlastButtons;
        keyboard = lastButtons[at].id;
        bring_into_view(&lastButtons[at]);
    }
}

/* ---- script ------------------------------------------------------------------------------------------ */
enum { SCRIPT_DEVICE = 0xc2c2 };
static int scriptWait, scriptFailures, clickPhase, clickTries;
static char pendingClick[96]; /* a `click` whose button is being scrolled into view */
static float clickX, clickY;
static char shotPath[4096];
static const char *shotDir = ".";

static void push_mouse(SDL_EventType type, float x, float y) {
    SDL_Event e;
    SDL_zero(e);
    x *= inputScale;
    y *= inputScale;
    e.type = type;
    e.common.timestamp = SDL_GetTicksNS();
    if (type == SDL_EVENT_MOUSE_MOTION) {
        e.motion.windowID = SDL_GetWindowID(window), e.motion.which = SCRIPT_DEVICE;
        e.motion.x = x, e.motion.y = y;
    } else {
        e.button.windowID = SDL_GetWindowID(window), e.button.which = SCRIPT_DEVICE;
        e.button.button = SDL_BUTTON_LEFT, e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN, e.button.clicks = 1;
        e.button.x = x, e.button.y = y;
    }
    SDL_PushEvent(&e);
}

/* Presses the button labelled pendingClick, first scrolling the launcher page until it is fully visible (a
   player would use the wheel; a press outside the window would leave microui's mouse state stuck). */
static int click_step(void) {
    int i;
    /* Named controls have both a stable action key and a displayed label. */
    for (i = 0; i < nlastButtons; ++i)
        if (!strcmp(lastButtons[i].label, pendingClick) || !strcmp(lastButtons[i].key, pendingClick)) break;
    if (i == nlastButtons) {
        printf("script: FAIL no button \"%s\" on screen %s\n", pendingClick, SCREEN_NAMES[screen]);
        scriptFailures++;
        pendingClick[0] = 0;
        return 1;
    }
    if (bring_into_view(&lastButtons[i])) {
        if (clickTries++ < 20) return 1;
        clickTries = 0;
        printf("script: FAIL cannot scroll \"%s\" into view\n", pendingClick);
        scriptFailures++;
        pendingClick[0] = 0;
        return 1;
    }
    clickX = (float)lastButtons[i].rect.x + (float)lastButtons[i].rect.w / 2;
    clickY = (float)lastButtons[i].rect.y + (float)lastButtons[i].rect.h / 2;
    push_mouse(SDL_EVENT_MOUSE_MOTION, clickX, clickY);
    clickPhase = 1;
    pendingClick[0] = 0;
    clickTries = 0;
    return 1;
}

/* Runs script lines until one has to wait for later frames. 0 when the script quits or ends. */
static int script_step(void) {
    char text[1024], word[32], arg[1000];
    if (clickPhase) {
        push_mouse(clickPhase == 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, clickX, clickY);
        clickPhase = clickPhase == 1 ? 2 : 0;
        return 1;
    }
    if (pendingClick[0]) return click_step();
    if (scriptWait > 0) return scriptWait--, 1;
    if (scriptWait < 0) {
        if (scriptWait == -1 && worker) return 1;
        if (scriptWait == -2 && game) return 1;
        scriptWait = 0;
    }
    while (fgets(text, sizeof text, script)) {
        int n;
        arg[0] = 0;
        text[strcspn(text, "\r\n")] = 0;
        n = sscanf(text, "%31s %999[^\n]", word, arg);
        if (n < 1 || word[0] == '#') continue;
        printf("script: %s\n", text);
        fflush(stdout);
        if (!strcmp(word, "wait")) return scriptWait = atoi(arg), 1;
        if (!strcmp(word, "size")) {
            int w, h;
            if (sscanf(arg, "%dx%d", &w, &h) != 2 || !SDL_SetWindowSize(window, w, h)) scriptFailures++;
            return 1;
        }
        if (!strcmp(word, "wait-job")) return scriptWait = -1, 1;
        if (!strcmp(word, "wait-game")) return scriptWait = -2, 1;
        if (!strcmp(word, "click")) {
            snprintf(pendingClick, sizeof pendingClick, "%s", arg);
            return click_step();
        }
        if (!strcmp(word, "key")) {
            SDL_Event e;
            SDL_Keycode key = SDL_GetKeyFromName(arg);
            int down;
            for (down = 1; down >= 0; down--) {
                SDL_zero(e);
                e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                e.key.windowID = SDL_GetWindowID(window), e.key.which = SCRIPT_DEVICE;
                e.key.key = key, e.key.down = down != 0;
                SDL_PushEvent(&e);
            }
            return 1;
        }
        if (!strcmp(word, "pad")) {
            SDL_GamepadButton button = SDL_GetGamepadButtonFromString(arg);
            SDL_Event e;
            SDL_zero(e);
            e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            e.gbutton.which = SCRIPT_DEVICE;
            e.gbutton.button = (Uint8)button;
            if (button == SDL_GAMEPAD_BUTTON_INVALID || !SDL_PushEvent(&e)) {
                printf("script: FAIL gamepad button %s\n", arg);
                scriptFailures++;
            }
            return 1;
        }
        if (!strcmp(word, "choose")) {
            const char *one[] = {arg, NULL};
            dialog_done(NULL, one, 0);
            return 1;
        }
        if (!strcmp(word, "drop")) {
            static char path[1000];
            SDL_Event e;
            snprintf(path, sizeof path, "%s", arg);
            SDL_zero(e);
            e.type = SDL_EVENT_DROP_FILE;
            e.drop.windowID = SDL_GetWindowID(window);
            e.drop.data = path;
            SDL_PushEvent(&e);
            return 1;
        }
        if (!strcmp(word, "expect")) {
            if (!strstr(drawn, arg))
                printf("script: FAIL expected \"%s\" on screen %s\n", arg, SCREEN_NAMES[screen]), scriptFailures++;
            continue;
        }
        if (!strcmp(word, "expect-screen")) {
            if (strcmp(arg, SCREEN_NAMES[screen]))
                printf("script: FAIL screen is %s, expected %s\n", SCREEN_NAMES[screen], arg), scriptFailures++;
            continue;
        }
        if (!strcmp(word, "shot")) {
            if (arg[0] == '/')
                snprintf(shotPath, sizeof shotPath, "%s", arg);
            else
                snprintf(shotPath, sizeof shotPath, "%s/%s", shotDir, arg);
            return 1;
        }
        if (!strcmp(word, "log")) continue;
        if (!strcmp(word, "quit")) return 0;
        printf("script: FAIL unknown command %s\n", word);
        scriptFailures++;
    }
    return 0;
}

static void save_shot(void) {
    SDL_Surface *surface = SDL_RenderReadPixels(renderer, NULL);
    if (!surface || !SDL_SaveBMP(surface, shotPath))
        printf("script: FAIL screenshot %s: %s\n", shotPath, SDL_GetError()), scriptFailures++;
    else
        printf("launcher: shot %s (%dx%d) screen %s\n", shotPath, surface->w, surface->h, SCREEN_NAMES[screen]);
    fflush(stdout);
    SDL_DestroySurface(surface);
    shotPath[0] = 0;
}

/* ---- main loop ---------------------------------------------------------------------------------------- */
int launcher_ui(const char *selfPath, const char *data, const char *scriptPath, const char *shots) {
    int running = 1, w, h;
    self = selfPath, dataDir = data, shotDir = shots;
    if (scriptPath && !(script = fopen(scriptPath, "r"))) return fprintf(stderr, "cannot open %s\n", scriptPath), 2;
    if (import_mkdirs(dataDir)) return fprintf(stderr, "cannot create the data folder %s\n", dataDir), 1;
    launcher_load(dataDir, &settings);
    profileLock = launcher_lock_profile(dataDir, backupNote, sizeof backupNote);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD))
        return fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()), 1;
    if (script) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    window = SDL_CreateWindow("Chroisen2R " C2R_VERSION_TEXT " launcher", 1600, 960,
                              SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE |
                                  (script ? SDL_WINDOW_NOT_FOCUSABLE : 0));
    renderer = window ? SDL_CreateRenderer(window, NULL) : NULL;
    if (!renderer || FT_Init_FreeType(&ft) || !load_art(renderer)) {
        fprintf(stderr, "launcher window: %s\n", renderer ? "cannot load launcher art or FreeType" : SDL_GetError());
        return 1;
    }
    SDL_SetRenderVSync(renderer, script ? 0 : 1); /* scripts: no vsync, as the game's --sdl-no-input */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    pendingLock = SDL_CreateMutex();
    ctx = calloc(1, sizeof *ctx);
    mu_init(ctx);
    ctx->text_width = text_width_n;
    ctx->text_height = text_height;
    ctx->style->font = &fontBody;
    ctx->style->padding = 0;
    ctx->style->spacing = 8;
    ctx->style->scrollbar_size = 8;
    ctx->style->colors[MU_COLOR_TEXT] = TEXT;
    ctx->style->colors[MU_COLOR_SCROLLBASE] = SURFACE;
    ctx->style->colors[MU_COLOR_SCROLLTHUMB] = mu_color(86, 70, 74, 255);
    SDL_SetWindowMinimumSize(window, 800, 480);
    gameRoot = dataDir;
    check_game();
    scan_candidates();
    nOldSaves = launcher_find_old_saves(self, dataDir, oldSaves, 4);
    screen = gameReady ? SCREEN_PLAY : SCREEN_WELCOME;
    printf("launcher: %s %s, data %s, game %s%s%s\n", "Chroisen2R", C2R_VERSION_TEXT, dataDir,
           gameReady ? "ready" : "missing", profileLock < 0 ? ", " : "",
           profileLock < 0 ? backupNote : "");
    if (nOldSaves) printf("launcher: old saves found: %s\n", oldSaves[0]);
    fflush(stdout);
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            int scripted =
                (e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SCRIPT_DEVICE) ||
                ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
                 e.button.which == SCRIPT_DEVICE) ||
                ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) && e.key.which == SCRIPT_DEVICE) ||
                (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.which == SCRIPT_DEVICE);
            int input = e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                        e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_KEY_DOWN ||
                        e.type == SDL_EVENT_KEY_UP || e.type == SDL_EVENT_MOUSE_WHEEL || e.type == SDL_EVENT_TEXT_INPUT;
            if (script && (input || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) && !scripted) continue;
            if (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                e.type == SDL_EVENT_MOUSE_WHEEL)
                keyboard = 0;
            switch (e.type) {
            case SDL_EVENT_QUIT:
                running = 0;
                break;
            case SDL_EVENT_MOUSE_MOTION:
                mu_input_mousemove(ctx, (int)(e.motion.x / inputScale), (int)(e.motion.y / inputScale));
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                mu_input_scroll(ctx, 0, (int)(e.wheel.y * -30));
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
                        mu_input_mousedown(ctx, (int)(e.button.x / inputScale), (int)(e.button.y / inputScale),
                                           MU_MOUSE_LEFT);
                    else
                        mu_input_mouseup(ctx, (int)(e.button.x / inputScale), (int)(e.button.y / inputScale),
                                         MU_MOUSE_LEFT);
                }
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                SDL_OpenGamepad(e.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                switch (e.gbutton.button) {
                case SDL_GAMEPAD_BUTTON_START:
                    if (screen == SCREEN_PLAY && gameReady && !worker) play();
                    break;
                case SDL_GAMEPAD_BUTTON_SOUTH:
                    navigate(SDLK_RETURN, 0);
                    break;
                case SDL_GAMEPAD_BUTTON_EAST:
                    navigate(SDLK_ESCAPE, 0);
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
                    navigate(SDLK_LEFT, 0);
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
                    navigate(SDLK_RIGHT, 0);
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_UP:
                    navigate(SDLK_UP, 0);
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
                    navigate(SDLK_DOWN, 0);
                    break;
                case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
                    navigate(SDLK_PAGEUP, 0);
                    break;
                case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
                    navigate(SDLK_PAGEDOWN, 0);
                    break;
                }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (rebinding < 0 && (!e.key.repeat || (e.key.key >= SDLK_RIGHT && e.key.key <= SDLK_UP)))
                    navigate(e.key.key, e.key.mod & SDL_KMOD_SHIFT);
                if (rebinding >= 0) {
                    if (e.key.key != SDLK_UNKNOWN && e.key.key != SDLK_F11) {
                        memset(settings.keys[rebinding], 0, sizeof settings.keys[rebinding]);
                        snprintf(settings.keys[rebinding][0], 32, "%s", SDL_GetKeyName(e.key.key));
                        launcher_save(dataDir, &settings);
                    }
                    rebinding = -1;
                }
                break;
            case SDL_EVENT_DROP_FILE:
                if (e.drop.data && !worker && !game) start_job(JOB_IMPORT, e.drop.data);
                break;
            default:
                break;
            }
        }
        take_pending();
        finish_job();
        poll_game();
        SDL_GetWindowSize(window, &w, &h);
        int pw, ph;
        SDL_GetCurrentRenderOutputSize(renderer, &pw, &ph);
        if (w <= 0 || h <= 0 || pw <= 0 || ph <= 0) {
            SDL_Delay(25);
            continue;
        }
        float fit = mu_min(w / 1200.f, h / 720.f);
        inputScale = mu_max(fit, mu_min(1.f, mu_min(w / 1000.f, h / 600.f)));
        float scale = inputScale * pw / w;
        if (!resize_fonts(scale, mu_min(32, (int)(mu_min(w / 36, h / 21) / inputScale)))) return 1;
        frame((int)SDL_roundf(w / inputScale), (int)SDL_roundf(h / inputScale));
        render();
        memcpy(lastButtons, buttons, nbuttons * sizeof *buttons);
        nlastButtons = nbuttons;
        if (shotPath[0]) save_shot();
        SDL_RenderPresent(renderer);
        if (script && !script_step() && !worker && !game) running = 0;
        SDL_Delay(script ? 5 : game || worker ? 50 : 10);
    }
    if (worker) SDL_WaitThread(worker, NULL);
    if (script) printf("launcher: script %s, %d failure(s)\n", scriptFailures ? "FAIL" : "PASS", scriptFailures);
    FT_Done_FreeType(ft);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    free(ctx);
    SDL_Quit();
    return script && scriptFailures ? 1 : 0;
}
#endif
