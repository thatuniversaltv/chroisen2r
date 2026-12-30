/* runs the natively compiled matched source behind a fake JavaVM/JNIEnv (host code, not
   recovered).

   The game sees JNI_OnLoad and the six native methods of decomp/module-00/jni-start-clet-n.c (startCletN,
   handleCletEventN, timerCallbackN, chargeN, NetLitsenCallbackN, TouchBackBtnN) and calls back into
   "Java" through the JNIEnv function table, which this file implements: getResource/getResourceSize
   from the user's APK, DrawText/GetStrLen/GetStrWidth (text.c), GamePlaySound/GameStopSound,
   setTimer; ads, purchases, phone ids, terms and the dead server are stubs.

   usage: chroisen2-port [--apk FILE|DIR] [--saves DIR] [--out DIR] [--script FILE | --sdl-script FILE] [--ticks N]
                         [--headless] [--realtime] [--sdl-shot FILE.bmp] [--sdl-no-input] [-v]
                         [--window WxH] [--fullscreen] [--scale-mode MODE[,FILTER]] [--bindings FILE] [--volume M[,E]]
                         [--width N|auto]
   With no arguments, or with --launcher, it runs the launcher (port/launcher/launcher.h); the window settings are parsed in
   host-settings.c. With --testapi the script also takes the test API commands (port/host/testapi.c);
   `--script -` then reads them from stdin.
   Script commands (one per line, # comments): tick N | press X Y | drag X Y | release X Y |
   tap X Y [TICKS] | hold X Y [TICKS] | key CODE | hash FILE | back | shot NAME | log TEXT | quit */
#include "apk.h"
#include "../mods/port-mods.h"
#include "../mods/input-host.h"
#include "backend.h"
#include "viewport.h" /* canvas width */
#ifdef C2R_LAUNCHER /* set by tools/src/port-build.ts when it compiles port/launcher */
#include "launcher.h"
#if __has_include("app.h") /* the app shell's headless commands (port/app/app-cli.c) */
#include "app.h"
#define C2R_APP 1
#endif
#endif
#include "testapi.h"
#include "text.h"
#include <execinfo.h>
#include <jni.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

extern jint JNI_OnLoad(JavaVM *vm, void *reserved);
extern void Java_com_wine_chroisen2eng_Native_startCletN(JNIEnv *, jobject, jshortArray, jint, jint);
extern void Java_com_wine_chroisen2eng_Native_timerCallbackN(JNIEnv *, jobject);
extern void Java_com_wine_chroisen2eng_Native_handleCletEventN(JNIEnv *, jobject, jbyte, jint, jint);
extern jint Java_com_wine_chroisen2eng_Native_TouchBackBtnN(JNIEnv *, jobject);
extern void Java_com_wine_chroisen2eng_Native_NetLitsenCallbackN(JNIEnv *, jobject, jbyteArray, jint);
extern int m_ScreenBufferWidth; /* the game's textBmp is m_ScreenBufferWidth * 96 bytes (LoadFont) */

/* the canvas is PORT_HEIGHT high and W wide, W fixed for the process (viewport.h): 800 for headless runs,
   scripts, the test API and replays unless --width says otherwise; the window's aspect for interactive runs. */
enum { H = PORT_HEIGHT };
static int W = PORT_DEFAULT_WIDTH, requestedWidth = -1; /* -1 default, 0 auto, else --width N */
static jshort *framebuffer;
int port_width(void) { return W; }
static const char *saveDir = "out/port/saves", *outDir = "out/port/frames";
static int timerDelay = -1, nativeDelay = -1, verbose;
static unsigned long long virtualMs = 1385000000000ull; /* fixed epoch for reproducible replays */
static int realtime;
static unsigned long long ticks;

/* ---- Java objects: byte arrays and strings ------------------------------------------------- */
typedef struct Array { int length; unsigned char *data; } Array;

static Array *new_array(int length, const void *data) {
    Array *a = calloc(1, sizeof *a);
    a->length = length;
    a->data = calloc(1, (size_t)length + 1);
    if (data) memcpy(a->data, data, (size_t)length);
    return a;
}
static void free_array(Array *a) { if (a) free(a->data), free(a); }

/* Live local references, released on DeleteLocalRef (the game drops most of them). */
static void **refs;
static int nrefs, refsCapacity;
static void *track(void *p) {
    if (p) {
        if (nrefs == refsCapacity) {
            int capacity = refsCapacity ? refsCapacity * 2 : 256;
            void **grown = realloc(refs, (size_t)capacity * sizeof *refs);
            if (!grown) abort();
            refs = grown;
            refsCapacity = capacity;
        }
        refs[nrefs++] = p;
    }
    return p;
}
static void drop(void *p) {
    int i;
    for (i = 0; i < nrefs; i++)
        if (refs[i] == p) {
            free_array(p);
            refs[i] = refs[--nrefs];
            return;
        }
}

/* JNI local references expire when a native callback returns, even when the
   original does not explicitly DeleteLocalRef its returned text/resource arrays.
   The only NewGlobalRef in this bridge retains the sentinel Java activity. */
static void clear_local_refs(void) {
    while (nrefs) free_array(refs[--nrefs]);
}

static struct JNINativeInterface fns;
static JNIEnv env = &fns;

/* ---- method table ------------------------------------------------------------------------- */
static const char *names[64];
static unsigned stats[64];
static int method_id(const char *name) {
    int i;
    for (i = 1; i < 64 && names[i]; i++) if (!strcmp(names[i], name)) return i;
    if (i < 64) names[i] = strdup(name);
    return i < 64 ? i : 0;
}

static unsigned char *asset(const char *name, long *size) {
    char path[512];
    snprintf(path, sizeof path, "assets/%s", name);
    return apk_read(path, size);
}

static void sound(const char *name, int a, int b) {
    static char seen[256][32];
    static int nseen;
    int i;
    for (i = 0; i < nseen && strcmp(seen[i], name); i++) {}
    if (i == nseen && nseen < 256) {
        snprintf(seen[nseen++], 32, "%s", name);
        if (verbose) fprintf(stderr, "[sound] first %s (%d, %d) at tick %llu\n", name, a, b, ticks);
    }
    backend_sound(name, a, b);
}

/* ---- the retired game server -------------------------------------------------------------- */
/* In-process stand-in. A reply is the request's 8-byte header with the reply size, status 0 and a result word.
   31 login: result 1 and the account id at 12 (24 B); 1 register: result 1 (12 B); 32 ad mode: result 0 (12 B).
   Kinds 4, 14 and 15 go to offline-server.c; other kinds stay unanswered and are logged. */
extern int port_offline_reply(const unsigned char *request, int size, unsigned char *reply, int capacity);
static unsigned char reply[1024]; /* kind 4 replies are 1,016 B */
static int replySize;
static unsigned serverLog[256];
static int server_send(const unsigned char *request, int size) {
    static const struct { int kind, size, result; } table[] = {{1, 12, 1}, {31, 24, 1}, {32, 12, 0}};
    int kind = size > 6 ? request[6] : -1, i;
    if (kind >= 0 && kind < 256 && !serverLog[kind]++)
        fprintf(stderr, "[server] first request kind %d (%d B) at tick %llu\n", kind, size, ticks);
    for (i = 0; i < 3; i++)
        if (table[i].kind == kind) {
            memset(reply, 0, sizeof reply);
            memcpy(reply, request, 8);
            reply[2] = (unsigned char)table[i].size;
            reply[3] = 0;
            reply[7] = 0;
            reply[8] = (unsigned char)table[i].result;
            if (kind == 31) memcpy(reply + 12, "c2rport", 7);
            replySize = table[i].size;
        }
    /* dungeon entry/result (14/15) and the account balance (4), port/host/offline-server.c */
    if (!replySize) replySize = port_offline_reply(request, size, reply, (int)sizeof reply);
    return size;
}
static void server_deliver(void) {
    Array *a;
    if (!replySize) return;
    a = new_array(replySize, reply);
    replySize = 0;
    Java_com_wine_chroisen2eng_Native_NetLitsenCallbackN(&env, (jobject)1, (jbyteArray)a, a->length);
    free_array(a);
    clear_local_refs();
}

/* Returns the Java result; *object tells the caller whether it is a jobject. */
static long call(jmethodID id, va_list ap, int *object) {
    const char *n = names[(long)id];
    long size;
    *object = 0;
    stats[(long)id]++;
    if (!strcmp(n, "getResourceSize")) {
        Array *s = va_arg(ap, Array *);
        unsigned char *b = asset((const char *)s->data, &size);
        free(b);
        return b ? size : 0;
    }
    if (!strcmp(n, "getResource")) {
        Array *s = va_arg(ap, Array *), *a;
        unsigned char *b = asset((const char *)s->data, &size);
        *object = 1;
        if (verbose > 1) fprintf(stderr, "[resource] tick %llu %s %ld B\n", ticks, (const char *)s->data, b ? size : -1L);
        if (!b) {
            fprintf(stderr, "[resource] missing %s\n", (const char *)s->data);
            return 0;
        }
        a = calloc(1, sizeof *a);
        a->length = (int)size;
        a->data = b;
        return (long)track(a);
    }
    if (!strcmp(n, "DrawText")) {
        Array *s = va_arg(ap, Array *), *a;
        int x = va_arg(ap, int), color = va_arg(ap, int), background = va_arg(ap, int);
        int alignment = va_arg(ap, int), kind = va_arg(ap, int), length;
        unsigned char *rgba = text_draw(s->data, s->length, x, color, background, alignment, kind,
                                        m_ScreenBufferWidth, &length);
        if (verbose > 2) fprintf(stderr, "[text] tick %llu \"%.*s\" x%d c%d b%d a%d k%d -> %d B\n", ticks, s->length,
                                 (const char *)s->data, x, color, background, alignment, kind, length);
        *object = 1;
        if (!rgba) return 0;
        a = calloc(1, sizeof *a);
        a->length = length;
        a->data = rgba;
        return (long)track(a);
    }
    if (!strcmp(n, "GetStrLen")) return text_strlen();
    if (!strcmp(n, "GetStrWidth")) {
        Array *s = va_arg(ap, Array *);
        int kind = va_arg(ap, int), flag = va_arg(ap, int);
        return text_width(s->data, s->length, kind, flag);
    }
    if (!strcmp(n, "setTimer")) { timerDelay = nativeDelay = va_arg(ap, int); return 0; }
    if (!strcmp(n, "GamePlaySound")) {
        Array *s = va_arg(ap, Array *);
        int a = va_arg(ap, int), b = va_arg(ap, int);
        sound((const char *)s->data, a, b);
        return 0;
    }
    if (!strcmp(n, "GameStopSound")) { backend_sound(NULL, 0, 0); return 0; }
    if (!strcmp(n, "getPhoneNumber") || !strcmp(n, "getPhoneModel")) {
        const char *text = !strcmp(n, "getPhoneModel") ? "C2R-PORT" : "00000000000";
        Array *a = new_array(40, NULL); /* zero-filled: the game copies up to 40 bytes */
        memcpy(a->data, text, strlen(text));
        *object = 1;
        return (long)track(a);
    }
    if (!strcmp(n, "GetTerms")) return 1; /* terms already accepted */
    if (!strcmp(n, "connect")) return 1;
    if (!strcmp(n, "sendmsg")) {
        Array *a = va_arg(ap, Array *);
        int size = va_arg(ap, int);
        return server_send(a->data, size);
    }
    /* GetLanguage/GetLanguageChange 0 (English package), connect/sendmsg: dead server, ads, IAP,
       achievements, vibration, brightness: no-ops. */
    if (verbose > 1) fprintf(stderr, "[java] %s (stub)\n", n);
    return 0;
}

static jobject JNICALL NewGlobalRef(JNIEnv *e, jobject o) { return o; }
static void JNICALL DeleteLocalRef(JNIEnv *e, jobject o) { if (o && (long)o != 1) drop(o); }
static jclass JNICALL GetObjectClass(JNIEnv *e, jobject o) { return (jclass)1; }
static jmethodID JNICALL GetMethodID(JNIEnv *e, jclass c, const char *n, const char *s) {
    return (jmethodID)(long)method_id(n);
}
static jstring JNICALL NewStringUTF(JNIEnv *e, const char *s) {
    return (jstring)track(new_array((int)strlen(s), s));
}
static jsize JNICALL GetArrayLength(JNIEnv *e, jarray a) { return a ? ((Array *)a)->length : 0; }
static jbyteArray JNICALL NewByteArray(JNIEnv *e, jsize n) { return (jbyteArray)track(new_array(n, NULL)); }
static void JNICALL SetByteArrayRegion(JNIEnv *e, jbyteArray a, jsize at, jsize n, const jbyte *b) {
    memcpy(((Array *)a)->data + at, b, (size_t)n);
}
static jbyte *JNICALL GetByteArrayElements(JNIEnv *e, jbyteArray a, jboolean *c) {
    if (c) *c = 0;
    return (jbyte *)((Array *)a)->data;
}
static void JNICALL ReleaseByteArrayElements(JNIEnv *e, jbyteArray a, jbyte *b, jint m) {}
static jshort *JNICALL GetShortArrayElements(JNIEnv *e, jshortArray a, jboolean *c) {
    if (c) *c = 0;
    return (jshort *)a;
}
static void JNICALL CallVoidMethod(JNIEnv *e, jobject o, jmethodID id, ...) {
    va_list ap;
    int obj;
    va_start(ap, id);
    call(id, ap, &obj);
    va_end(ap);
}
static jint JNICALL CallIntMethod(JNIEnv *e, jobject o, jmethodID id, ...) {
    va_list ap;
    int obj;
    long r;
    va_start(ap, id);
    r = call(id, ap, &obj);
    va_end(ap);
    return (jint)r;
}
static jobject JNICALL CallObjectMethod(JNIEnv *e, jobject o, jmethodID id, ...) {
    va_list ap;
    int obj;
    long r;
    va_start(ap, id);
    r = call(id, ap, &obj);
    va_end(ap);
    return obj ? (jobject)r : NULL;
}

static jint JNICALL GetEnv(JavaVM *vm, void **out, jint v) { *out = &env; return 0; }
static jint JNICALL Attach(JavaVM *vm, JNIEnv **out, void *a) { *out = &env; return 0; }
static struct JNIInvokeInterface vmfns;
static JavaVM vm = &vmfns;

static void note_site(const char *shim, void *site);
extern char __executable_start[];

/* ---- interposed matched definitions (weakened in the matched objects by tools/src/port-build.ts) ---- */
/* Call sites seen by the layout shim below (printed with -v; resolve with
   addr2line -e chroisen2-port -f -i <offset>). */
static struct { const char *shim; void *site; unsigned calls; } sites[64];
static void note_site(const char *shim, void *site) {
    int i;
    for (i = 0; i < 64 && sites[i].shim; i++)
        if (sites[i].site == site && sites[i].shim == shim) { sites[i].calls++; return; }
    if (i < 64) sites[i].shim = shim, sites[i].site = site, sites[i].calls = 1;
}
/* WINE_SetTimer argument layout (App_Main, TimerCB): callers pass (timer, long long interval, int), the
   definition reads (int id, int unused, long long interval). AAPCS places the 64-bit value in r2:r3 for
   both, so ARM sees the interval; on i386 the definition would read its high word (0). */
extern void WINE_SetTimer(int id, int unused, long long interval);
void C2R_WINE_SetTimerCallerLayout(void *timer, long long interval, int zero) {
    note_site("WINE_SetTimer layout", __builtin_return_address(0));
    WINE_SetTimer((int)(long)timer, zero, interval);
}
/* Saves go to the host save folder instead of /data/data/com.wine.chroisen2eng. */
const char *getDocumentFolder(void) { return saveDir; }

/* Deterministic clock for replays: MC_knlCurrentTime = time() * 1000 + clock() % 1000. Retail Android
   clock() counts CPU microseconds; here it carries the virtual millisecond. */
time_t time(time_t *out) {
    time_t now;
    if (realtime) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        now = ts.tv_sec;
    } else now = (time_t)(virtualMs / 1000);
    if (out) *out = now;
    return now;
}
clock_t clock(void) {
    if (realtime) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return (clock_t)(ts.tv_nsec / 1000000);
    }
    return (clock_t)(virtualMs % 1000);
}

/* The clock the game reads (MC_knlCurrentTime), for mods. */
static uint64_t port_now_ms(void) {
    if (realtime) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
    }
    return virtualMs;
}

/* ---- frames -------------------------------------------------------------------------------- */
static void put32(unsigned char *p, unsigned v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *type, const unsigned char *data, unsigned n) {
    unsigned char hdr[8];
    unsigned long crc = crc32(0, (const unsigned char *)type, 4);
    put32(hdr, n);
    memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, f);
    if (n) fwrite(data, 1, n, f), crc = crc32(crc, data, n);
    put32(hdr, (unsigned)crc);
    fwrite(hdr, 1, 4, f);
}
static int write_png_size(const char *path, const jshort *fb, int width, int height) {
    size_t stride = (size_t)width * 3 + 1;
    unsigned char ihdr[13] = {0}, *raw = malloc((size_t)height * stride), *packed = NULL;
    uLongf n = compressBound((uLong)(height * stride));
    FILE *f = NULL;
    int x, y, ok = 0;
    if (raw) {
        for (y = 0; y < height; y++) {
            unsigned char *row = raw + y * stride;
            row[0] = 0;
            for (x = 0; x < width; x++) {
                unsigned p = (unsigned short)fb[(size_t)y * width + x];
                row[1 + x * 3] = (unsigned char)((p >> 11 & 31) << 3 | (p >> 13));
                row[2 + x * 3] = (unsigned char)((p >> 5 & 63) << 2 | (p >> 9 & 3));
                row[3 + x * 3] = (unsigned char)((p & 31) << 3 | (p >> 2 & 7));
            }
        }
        packed = malloc(n);
    }
    if (packed && compress2(packed, &n, raw, (uLong)(height * stride), 6) == Z_OK && (f = fopen(path, "wb"))) {
        fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
        put32(ihdr, (unsigned)width);
        put32(ihdr + 4, (unsigned)height);
        ihdr[8] = 8;
        ihdr[9] = 2;
        chunk(f, "IHDR", ihdr, 13);
        chunk(f, "IDAT", packed, (unsigned)n);
        chunk(f, "IEND", NULL, 0);
        fclose(f);
        ok = 1;
    }
    free(raw);
    free(packed);
    return ok;
}
static int write_png(const char *path, const jshort *fb) { return write_png_size(path, fb, W, H); }
static void shot(const char *name) {
    char path[1024];
    unsigned long sum = adler32(0, (const unsigned char *)framebuffer, (uInt)((size_t)W * H * sizeof *framebuffer));
    snprintf(path, sizeof path, "%s/%s.png", outDir, name);
    write_png(path, framebuffer);
    printf("shot %s tick %llu adler32 %08lx\n", path, ticks, sum);
    if (port_mods_active()) {
        /* What a window would show after the "present" mods (upscaling), at a 2x target. */
        const uint16_t *out;
        int w, h, linear;
        if (port_mods_present((const uint16_t *)framebuffer, W, H, 2 * W, 2 * H, &out, &w, &h, &linear)) {
            snprintf(path, sizeof path, "%s/%s-present.png", outDir, name);
            write_png_size(path, (const jshort *)out, w, h);
            printf("present %s %dx%d linear %d adler32 %08lx\n", path, w, h, linear,
                   adler32(0, (const unsigned char *)out, (uInt)((size_t)w * h * 2)));
        }
    }
    fflush(stdout);
}

/* ---- driving the game ---------------------------------------------------------------------- */
static void game_event(int event, int x, int y) {
    Java_com_wine_chroisen2eng_Native_handleCletEventN(&env, (jobject)1, (jbyte)event, x, y);
    clear_local_refs();
}
void port_tick(void) {
    if (port_input_tick()) return; /* host keys, one per frame; pause / controls screen */
    if (testapi_enabled) testapi_tick_begin();
    server_deliver();
    port_mods_before_tick(game_event);
    Java_com_wine_chroisen2eng_Native_timerCallbackN(&env, (jobject)1);
    clear_local_refs();
    /* Mods see the game's requested period every tick (game_speed); unchanged when none is enabled. */
    timerDelay = port_mods_timer(nativeDelay);
    ticks++;
    virtualMs += timerDelay > 0 ? (unsigned)timerDelay : 10;
    port_mods_after_tick(port_now_ms());
    extern void bulk_fuse_draw(void);
    bulk_fuse_draw();
    extern void port_game_merchant_tick(uint64_t);
    port_game_merchant_tick(port_now_ms());
    extern void port_game_chro_after_tick(void); /* wallet balance shown after a load */
    port_game_chro_after_tick();
    clear_local_refs();
    if (testapi_enabled) testapi_tick_end();
}
void port_event(int event, int x, int y) {
    extern int bulk_fuse_input(int, int, int);
    if (bulk_fuse_input(event, x, y)) { clear_local_refs(); return; }
    extern int port_game_merchant_input(int, int, int, uint64_t);
    if (port_game_merchant_input(event, x, y, port_now_ms())) return;
    port_mods_input(event, x, y);
    Java_com_wine_chroisen2eng_Native_handleCletEventN(&env, (jobject)1, (jbyte)event, x, y);
    clear_local_refs();
    port_mods_after_event();
}
int port_back(void) {
    extern int bulk_fuse_input(int, int, int);
    if (bulk_fuse_input(2, -16, 0)) return 1;
    int result = Java_com_wine_chroisen2eng_Native_TouchBackBtnN(&env, (jobject)1);
    clear_local_refs();
    return result;
}
const unsigned short *port_framebuffer(void) { return (const unsigned short *)framebuffer; }
int port_present(const unsigned short **pixels, int *width, int *height, int *linear, int targetWidth, int targetHeight) {
    /* the pause/controls screen and adaptive_controls hints go on a copy, never on the game's frame. */
    const uint16_t *frame = port_input_compose((const uint16_t *)framebuffer, W, H);
    if (port_mods_present(frame, W, H, targetWidth, targetHeight, pixels, width, height, linear)) return 1;
    if (frame == (const uint16_t *)framebuffer) return 0;
    *pixels = frame, *width = W, *height = H, *linear = 0;
    return 1;
}
int port_timer_delay(void) {
    return testapi_enabled && testapi_speed > 1 && timerDelay > 0 ? timerDelay / testapi_speed : timerDelay;
}
/* Test API accessors (port/host/testapi.c). */
unsigned long long port_ticks(void) { return ticks; }
unsigned long long port_virtual_ms(void) { return virtualMs; }
const char *port_out_dir(void) { return outDir; }
int port_write_png(const char *path) { return write_png(path, framebuffer); }
const char *backend_shot_path;
int backend_no_input;

/* Print the adler32 and size of a save-folder file. */
static void hash_save(const char *name) {
    char path[1024];
    unsigned char buf[65536];
    unsigned long sum = adler32(0, NULL, 0);
    size_t n, total = 0;
    FILE *f;
    snprintf(path, sizeof path, "%s/%s", saveDir, name);
    if (!(f = fopen(path, "rb"))) { printf("hash %s missing at tick %llu\n", name, ticks); return; }
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sum = adler32(sum, buf, (uInt)n), total += n;
    fclose(f);
    printf("hash %s %zu B adler32 %08lx at tick %llu\n", name, total, sum, ticks);
    fflush(stdout);
}

static void ticks_n(int n) {
    while (n-- > 0) port_tick();
}

/* Script input and time: straight into the game on the virtual clock (--script), or through the SDL window in
   real time (--sdl-script: synthetic SDL events, so the backend's event translation is exercised too). */
static int viaSdl;
static void s_event(int event, int x, int y) {
    if (viaSdl) backend_inject(event, x, y);
    else port_event(event, x, y);
}
static void s_ticks(int n) {
    if (viaSdl) backend_run(n);
    else ticks_n(n);
}

/* a test run whose save folder disappears (an out dir reset under a live run) is invalid: the next
   "start again at the last save" reaches LoadData with no save0.dat, and retail's LoadData reads it without a
   check (size left uninitialized: SIGSEGV on i386, a garbage load on x86_64). Under --testapi the port stops
   with exit code 74 and says why instead of playing on without saves. */
static int save_folder_gone(void) {
    struct stat st;
    if (stat(saveDir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    fprintf(stderr, "port: the save folder %s was removed during the run; stopping at tick %llu (exit 74)\n",
            saveDir, ticks);
    return 1;
}

/* Returns the run's exit code (`quit CODE` under --testapi). */
static int run_script(const char *path) {
    FILE *f = testapi_enabled && !strcmp(path, "-") ? stdin : fopen(path, "r");
    char line[512], word[32], arg[400];
    int a, b, c, code = 0;
    if (!f) { fprintf(stderr, "cannot open script %s\n", path); return 1; }
    /* --testapi reads with read(2) (no stdio read-ahead) so snapshot children resume at the next line. */
    while (testapi_enabled ? testapi_getline(fileno(f), line, sizeof line) : fgets(line, sizeof line, f) != NULL) {
        int n = sscanf(line, "%31s %d %d %d", word, &a, &b, &c);
        if (n < 1 || word[0] == '#') continue;
        if (testapi_enabled) {
            int handled;
            if (save_folder_gone()) {
                code = 74;
                break;
            }
            handled = testapi_command(line, &code);
            if (handled == 2) break;
            if (handled) continue;
        }
        if (!strcmp(word, "tick")) s_ticks(a);
        else if (!strcmp(word, "press")) s_event(23, a, b);
        else if (!strcmp(word, "drag")) s_event(25, a, b);
        else if (!strcmp(word, "release")) s_event(24, a, b);
        else if (!strcmp(word, "tap")) {
            s_event(23, a, b);
            s_ticks(n >= 4 ? c : 2);
            s_event(24, a, b);
        } else if (!strcmp(word, "hold")) {
            /* Android delivers move events while a finger stays down. */
            int t;
            s_event(23, a, b);
            for (t = 0; t < (n >= 4 ? c : 30); t++) s_ticks(1), s_event(25, a, b);
            s_event(24, a, b);
        } else if (!strcmp(word, "key")) s_event(2, a, 0), s_ticks(1), s_event(3, a, 0);
        else if (!strcmp(word, "keydown")) s_event(2, a, 0);
        else if (!strcmp(word, "keyup")) s_event(3, a, 0);
        else if (!strcmp(word, "back")) {
            if (viaSdl) backend_inject(-1, 0, 0);
            else port_back();
        }
        else if (!strcmp(word, "shot") && sscanf(line, "%*s %399s", arg) == 1) shot(arg);
        else if (!strcmp(word, "log")) printf("log tick %llu: %s", ticks, line + 4);
        else if (!strcmp(word, "clock")) printf("clock tick %llu ms %llu timer %d\n", ticks, virtualMs, timerDelay);
        else if (!strcmp(word, "hash") && sscanf(line, "%*s %399s", arg) == 1) hash_save(arg);
        else if (!strcmp(word, "quit")) break;
        else if (port_input_script(line)) {} /* hostkey, pad, padheld, padaxis, touchactivity, inputstate */
        else {
            fprintf(stderr, "script: unknown command %s", line);
            continue;
        }
        if (testapi_enabled) testapi_ack(word);
    }
    if (f != stdin) fclose(f);
    return code;
}

static void crashed(int sig) {
    void *frames[64];
    int n = backtrace(frames, 64);
    /* the backtrace goes out before the test API's crash event; a driver that stops reading at that
       event would otherwise lose it. */
    fprintf(stderr, "\n*** signal %d at tick %llu; backtrace:\n", sig, ticks);
    backtrace_symbols_fd(frames, n, 2);
    fflush(stderr);
    if (testapi_enabled) testapi_crash(sig);
    shot("crash");
    _exit(128 + sig);
}

int main(int argc, char **argv) {
    const char *apk = "inputs/original/chroisen2-1.0.6.apk", *script = NULL;
    int i, used, maxTicks = 0, headless = !C2R_HOST_SDL, code = 0;
    unsigned char *font;
    long fontSize;
#ifdef C2R_LAUNCHER
#if defined(C2R_APP) && C2R_HOST_SDL == 3
    if (argc == 1) realtime = 1;
    if (!app_prepare_game(&argc, &argv)) return 1;
#endif
    /* The launcher keeps the wall clock (time() above is the game's virtual clock unless realtime is set). */
    if (launcher_wanted(argc, argv)) return realtime = 1, launcher_entry(argc, argv);
#ifdef C2R_APP
    if (app_wanted(argc, argv)) return realtime = 1, app_entry(argc, argv);
#endif
#endif
    for (i = 1; i < argc; i++) {
        int setting;
        if (!strcmp(argv[i], "--apk") && i + 1 < argc) apk = argv[++i];
        else if (!strcmp(argv[i], "--saves") && i + 1 < argc) saveDir = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) outDir = argv[++i];
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) script = argv[++i];
        else if (!strcmp(argv[i], "--sdl-script") && i + 1 < argc) script = argv[++i], viaSdl = 1;
        else if (!strcmp(argv[i], "--ticks") && i + 1 < argc) maxTicks = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--headless")) headless = 1;
        else if (!strcmp(argv[i], "--realtime")) realtime = 1;
        else if (!strcmp(argv[i], "--sdl-shot") && i + 1 < argc) backend_shot_path = argv[++i];
        else if (!strcmp(argv[i], "--sdl-no-input")) backend_no_input = 1;
        else if (!strcmp(argv[i], "-v")) verbose++;
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) {
            const char *value = argv[++i];
            requestedWidth = !strcmp(value, "auto") ? 0 : atoi(value);
            if (requestedWidth && !port_viewport_valid(requestedWidth)) {
                fprintf(stderr, "--width %s: use auto or an even width in %d..%d that is not a multiple of 3\n", value,
                        PORT_ARG_MIN_WIDTH, PORT_ARG_MAX_WIDTH);
                return 2;
            }
        }
        else if ((used = port_mods_arg(argc, argv, i)) > 0) i += used - 1;
        else if ((setting = testapi_arg(argc, argv, &i)) < 0) return 2;
        else if (setting) {}
        else if ((setting = host_settings_arg(argc, argv, &i)) < 0) return 2;
        else if (!setting) { fprintf(stderr, "unknown argument %s\n", argv[i]); return 2; }
    }
    /* Scripts are replays on the virtual clock: never open a window or switch to real time for them. */
    if (script && !viaSdl) headless = 1;
    if (viaSdl && !C2R_HOST_SDL) { fprintf(stderr, "--sdl-script: this build has no SDL backend\n"); return 2; }
    signal(SIGSEGV, crashed);
    signal(SIGFPE, crashed);
    signal(SIGBUS, crashed);
    signal(SIGABRT, crashed);
    if (testapi_enabled) signal(SIGILL, crashed);
    if (!apk_open(apk)) { fprintf(stderr, "cannot read APK %s\n", apk); return 1; }
    if (!(font = apk_read("assets/SeoulNamsanL.ttf", &fontSize)) || !text_open(font, fontSize)) {
        fprintf(stderr, "cannot load assets/SeoulNamsanL.ttf from the APK\n");
        return 1;
    }
    mkdir(saveDir, 0755);
    mkdir(outDir, 0755);
    port_mods_open(saveDir, verbose);
    fns.NewGlobalRef = NewGlobalRef; fns.DeleteLocalRef = DeleteLocalRef;
    fns.GetObjectClass = GetObjectClass; fns.GetMethodID = GetMethodID;
    fns.NewStringUTF = NewStringUTF; fns.GetArrayLength = GetArrayLength;
    fns.NewByteArray = NewByteArray; fns.SetByteArrayRegion = SetByteArrayRegion;
    fns.GetByteArrayElements = GetByteArrayElements;
    fns.ReleaseByteArrayElements = ReleaseByteArrayElements;
    fns.GetShortArrayElements = GetShortArrayElements;
    fns.CallVoidMethod = CallVoidMethod; fns.CallIntMethod = CallIntMethod;
    fns.CallObjectMethod = CallObjectMethod;
    vmfns.GetEnv = GetEnv; vmfns.AttachCurrentThread = Attach;
    JNI_OnLoad(&vm, NULL);
    /* interactive windows choose the width from their size (auto) unless --width is given; everything
       else keeps 800. backend_open returns the width it made the window for (0 when it could not open). */
    if (requestedWidth < 0) requestedWidth = headless || viaSdl ? PORT_DEFAULT_WIDTH : 0;
    if (requestedWidth > 0) W = requestedWidth;
    if (!headless) {
        int opened = backend_open(requestedWidth, H, apk);
        if (!opened) {
            if (viaSdl) { fprintf(stderr, "--sdl-script needs a window\n"); return 1; }
            headless = 1;
        } else if (opened > 1) W = opened;
    }
    if (!headless) realtime = 1;
    /* One spare row: the original's interpolating scalers read one sample past the last row (framebuffer-guard.c). */
    if (!(framebuffer = calloc((size_t)W * (H + 1), sizeof *framebuffer))) return fprintf(stderr, "out of memory\n"), 1;
    if (W != PORT_DEFAULT_WIDTH || verbose) fprintf(stderr, "canvas %dx%d\n", W, H);
    /* The HUD coordinates in option.dat are absolute pixels: move the right-side controls to this width. */
    app_hud_width(saveDir, W);
    Java_com_wine_chroisen2eng_Native_startCletN(&env, (jobject)1, (jshortArray)framebuffer, W << 16 | H, 0);
    clear_local_refs();
    if (verbose) fprintf(stderr, "startCletN returned, timer=%d\n", timerDelay);
    if (testapi_enabled) testapi_start(script && !strcmp(script, "-"));
    if (script) {
        code = run_script(script);
        if (viaSdl) {
            backend_shot_next();
            backend_run(1);
            backend_close();
        }
    }
    else if (headless) {
        ticks_n(maxTicks ? maxTicks : 600);
        shot("last");
    } else backend_loop(maxTicks);
#if defined(C2R_APP) && C2R_HOST_SDL == 3
    if (app_restart_requested()) return app_restart_game();
#endif
    if (verbose) {
        for (i = 0; i < 64 && sites[i].shim; i++)
            fprintf(stderr, "  site %-18s 0x%lx %u calls\n", sites[i].shim,
                    (unsigned long)((char *)sites[i].site - __executable_start), sites[i].calls);
    }
    if (verbose)
        for (i = 1; i < 64 && names[i]; i++) fprintf(stderr, "  %-24s %u calls\n", names[i], stats[i]);
    return testapi_enabled ? testapi_finish(code) : code;
}
