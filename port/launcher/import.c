/* the launcher's APK import (see import.h). Same rules as tools/src/apk-import.ts: retail 1.0.6 SHA-256 and size;
   entries = every file under assets/ plus res/raw/soundNNN.wav (isOriginalAssetEntry); path segments
   [A-Za-z0-9_.-], never "." or ".."; CRC-32 and size per entry; a staging folder, then the folder rename, then the
   manifest rename as the commit point; game/.import.lock holds the pid and a dead owner's lock is taken over. */
/* Paths and messages are bounded (the data folder is at most 3000 bytes); truncating snprintf is intended. */
#pragma GCC diagnostic ignored "-Wformat-truncation"
#include "import.h"
#include "apk.h"
#include "sha256.h"
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

static const char REF_SHA[] = "c439a0f488a1ae4f8a531b79c230999383abeb551df05014d6731edf3b3aaf8e";
static const char REF_LIB_SHA[] = "fee0332947eae9c4697362cc3cdc2d55f904dbfbe45c2295244b430a7b013988";
static const char GAME_LIB[] = "lib/armeabi/libchroisen2native.so";
static const char *const REQUIRED[] = {"assets/SeoulNamsanL.ttf", "assets/image/logo.dat", "res/raw/sound000.wav"};

typedef struct { char *path; long size; char sha[65]; } File;

static void set_stage(ImportJob *job, int stage, double progress) {
    job->progress = progress;
    __atomic_store_n(&job->stage, stage, __ATOMIC_RELEASE);
}

static int fail(ImportJob *job, const char *status, const char *fmt, const char *arg) {
    snprintf(job->status, sizeof job->status, "%s", status);
    snprintf(job->message, sizeof job->message, fmt, arg);
    return 0;
}

static int is_asset(const char *n) {
    size_t len = strlen(n);
    if (!strncmp(n, "assets/", 7)) return len > 7 && n[len - 1] != '/';
    return len == 20 && !strncmp(n, "res/raw/sound", 13) && n[13] >= '0' && n[13] <= '9' && n[14] >= '0' &&
           n[14] <= '9' && n[15] >= '0' && n[15] <= '9' && !strcmp(n + 16, ".wav");
}

/* originalAssetDestinations' rules: segments of [A-Za-z0-9_.-], never "." or "..", sound id < 256. */
static int safe_path(const char *n) {
    const char *seg = n, *p;
    for (p = n;; p++) {
        if (*p == '/' || !*p) {
            size_t len = (size_t)(p - seg);
            if (!len || (len == 1 && seg[0] == '.') || (len == 2 && seg[0] == '.' && seg[1] == '.')) return 0;
            if (!*p) break;
            seg = p + 1;
        } else if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' ||
                     *p == '.' || *p == '-'))
            return 0;
    }
    return strncmp(n, "res/raw/sound", 13) || atoi(n + 13) < 256;
}

static unsigned char *read_all(const char *path, long *size) {
    FILE *f = fopen(path, "rb");
    unsigned char *data = NULL;
    if (!f) return NULL;
    if (!fseek(f, 0, SEEK_END) && (*size = ftell(f)) >= 0 && !fseek(f, 0, SEEK_SET) &&
        (data = malloc((size_t)*size + 1)) && fread(data, 1, (size_t)*size, f) != (size_t)*size)
        free(data), data = NULL;
    fclose(f);
    return data;
}

static int sha_file(const char *path, char out[65]) {
    static unsigned char buf[1 << 16];
    Sha256 sha;
    size_t n;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    sha256_init(&sha);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sha256_update(&sha, buf, n);
    fclose(f);
    sha256_hex_final(&sha, out);
    return 1;
}

int import_mkdirs(const char *path) {
    char buf[4096];
    char *p;
    if (snprintf(buf, sizeof buf, "%s", path) >= (int)sizeof buf) return -1;
    for (p = buf + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            if (mkdir(buf, 0755) && errno != EEXIST) return -1;
            *p = '/';
        }
    return mkdir(buf, 0755) && errno != EEXIST ? -1 : 0;
}

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st, (void)type, (void)ftw;
    return remove(path);
}
static void remove_tree(const char *path) {
    struct stat st;
    if (!lstat(path, &st)) nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

/* ---- manifest (the JSON.stringify(.., null, 2) layout of tools/src/apk-import.ts) ---- */
static void list_sha(const File *files, size_t n, char out[65]) {
    Sha256 sha;
    char line[1200];
    size_t i;
    sha256_init(&sha);
    for (i = 0; i < n; i++) {
        int len = snprintf(line, sizeof line, "%s\t%ld\t%s\n", files[i].path, files[i].size, files[i].sha);
        sha256_update(&sha, line, (size_t)len);
    }
    sha256_hex_final(&sha, out);
}

static int write_manifest(const char *path, const char *apkSha, long apkSize, const File *files, size_t n, long total) {
    char list[65], stamp[40];
    struct timeval tv;
    struct tm tm;
    size_t i;
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    list_sha(files, n, list);
    gettimeofday(&tv, NULL);
    gmtime_r(&tv.tv_sec, &tm);
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &tm);
    fprintf(f,
            "{\n  \"schema\": 1,\n  \"kind\": \"chroisen2r-game-import\",\n  \"game\": {\n    \"version\": \"%s\",\n"
            "    \"apkSha256\": \"%s\",\n    \"apkSize\": %ld\n  },\n  \"root\": \"%s\",\n  \"layout\": \"apk-entries\",\n"
            "  \"fileCount\": %zu,\n  \"totalBytes\": %ld,\n  \"listSha256\": \"%s\",\n  \"files\": [\n",
            IMPORT_VERSION, apkSha, apkSize, IMPORT_VERSION, n, total, list);
    for (i = 0; i < n; i++)
        fprintf(f, "    {\n      \"path\": \"%s\",\n      \"size\": %ld,\n      \"sha256\": \"%s\"\n    }%s\n", files[i].path,
                files[i].size, files[i].sha, i + 1 < n ? "," : "");
    fprintf(f, "  ],\n  \"importedAt\": \"%s.%03dZ\"\n}\n", stamp, (int)(tv.tv_usec / 1000));
    return fclose(f) ? -1 : 0;
}

static void free_files(File *files, size_t n) {
    size_t i;
    for (i = 0; files && i < n; i++) free(files[i].path);
    free(files);
}

/* Reads back a manifest (ours or the TypeScript importer's): the APK hash and file list; checks schema, kind,
   layout, root, fileCount and listSha256. 0 when invalid. */
static size_t read_manifest(const char *path, char apkSha[65], File **out) {
    long size, count = -1;
    char *text = (char *)read_all(path, &size), *p, want[65], got[65], root[32];
    size_t n = 0, cap = 0;
    File *files = NULL;
    *out = NULL;
    if (!text) return 0;
    text[size] = 0;
    if (!strstr(text, "\"schema\": 1,") || !strstr(text, "\"kind\": \"chroisen2r-game-import\"") ||
        !strstr(text, "\"layout\": \"apk-entries\"") || !(p = strstr(text, "\"apkSha256\": \"")) ||
        sscanf(p + 14, "%64[0-9a-f]", apkSha) != 1 || !(p = strstr(text, "\"root\": \"")) ||
        sscanf(p + 9, "%31[0-9.]", root) != 1 || strcmp(root, IMPORT_VERSION) || !(p = strstr(text, "\"fileCount\": ")) ||
        sscanf(p + 13, "%ld", &count) != 1 || !(p = strstr(text, "\"listSha256\": \"")) ||
        sscanf(p + 15, "%64[0-9a-f]", want) != 1)
        goto bad;
    for (p = strstr(text, "\"files\": ["); p && (p = strstr(p, "\"path\": \"")); n++) {
        char name[1024], sha[65];
        long fsize;
        if (sscanf(p, "\"path\": \"%1023[^\"]\",\n \"size\": %ld,\n \"sha256\": \"%64[0-9a-f]\"", name, &fsize, sha) != 3 ||
            !safe_path(name))
            goto bad;
        if (n == cap) {
            File *more = realloc(files, (cap = cap ? cap * 2 : 1024) * sizeof *files);
            if (!more) goto bad;
            files = more;
        }
        files[n].path = strdup(name), files[n].size = fsize;
        memcpy(files[n].sha, sha, 65);
        p += 9;
    }
    list_sha(files, n, got);
    if (!n || (long)n != count || strcmp(got, want)) goto bad;
    free(text);
    *out = files;
    return n;
bad:
    free(text);
    free_files(files, n);
    return 0;
}

/* Checks every file against the manifest; the first problem goes to job->message. Progress over files. */
static int check_files(const char *gameDir, const File *files, size_t n, int deep, ImportJob *job) {
    char path[4096], sha[65];
    struct stat st;
    size_t i;
    for (i = 0; i < n; i++) {
        job->progress = (double)i / (double)n;
        /* Starting offline allows custom assets. Explicit Verify still checks the manifest. */
        if (deep < 0 && !strncmp(files[i].path, "assets/", 7)) continue;
        snprintf(path, sizeof path, "%s/%s", gameDir, files[i].path);
        if (lstat(path, &st) || !S_ISREG(st.st_mode) || st.st_size != files[i].size ||
            (deep && (!sha_file(path, sha) || strcmp(sha, files[i].sha)))) {
            snprintf(job->message, sizeof job->message, "%s: missing or changed", files[i].path);
            return 0;
        }
    }
    return 1;
}

const char *import_game_dir(const char *dataDir) {
    static char dir[4096];
    char path[4096], sha[65];
    File *files;
    size_t n;
    snprintf(path, sizeof path, "%s/game/manifest.json", dataDir);
    if (!(n = read_manifest(path, sha, &files))) return NULL;
    free_files(files, n);
    snprintf(dir, sizeof dir, "%s/game/%s", dataDir, IMPORT_VERSION);
    return dir;
}

static int verify(const char *dataDir, int deep, ImportJob *job) {
    char path[4096], sha[65];
    File *files;
    size_t n;
    int ok;
    set_stage(job, IMPORT_CHECKING, 0);
    snprintf(path, sizeof path, "%s/game/manifest.json", dataDir);
    if (!(n = read_manifest(path, sha, &files))) {
        fail(job, "failed", "no valid game/manifest.json in %s", dataDir);
        set_stage(job, IMPORT_FAILED, 1);
        return 0;
    }
    snprintf(path, sizeof path, "%s/game/%s", dataDir, IMPORT_VERSION);
    ok = check_files(path, files, n, deep, job);
    free_files(files, n);
    snprintf(job->status, sizeof job->status, "%s", ok ? "ok" : "failed");
    if (ok)
        snprintf(job->message, sizeof job->message, "%s check passed: %zu files of Chroisen2 %s.", deep < 0 ? "Startup" : deep ? "Deep" : "Quick",
                 n, IMPORT_VERSION);
    set_stage(job, ok ? IMPORT_DONE : IMPORT_FAILED, 1);
    return ok;
}

int import_identify(const char *apk, ImportJob *job) {
    static unsigned char buf[1 << 20];
    struct stat st;
    Sha256 sha;
    long done = 0;
    size_t n, i;
    FILE *f;
    char libSha[65];
    unsigned char *lib;
    long libSize;
    set_stage(job, IMPORT_HASHING, 0);
    job->sha256[0] = 0;
    if (stat(apk, &st) || !S_ISREG(st.st_mode) || !(f = fopen(apk, "rb"))) {
        snprintf(job->verdict, sizeof job->verdict, "unreadable");
        return fail(job, "failed", "Cannot read %s.", apk);
    }
    sha256_init(&sha);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        sha256_update(&sha, buf, n);
        done += (long)n;
        job->progress = st.st_size ? (double)done / (double)st.st_size : 1;
    }
    fclose(f);
    sha256_hex_final(&sha, job->sha256);
    if (done == IMPORT_APK_SIZE && !strcmp(job->sha256, REF_SHA)) {
        snprintf(job->verdict, sizeof job->verdict, "ok");
        snprintf(job->message, sizeof job->message, "The Chronicles of Chroisen 2, version %s.", IMPORT_VERSION);
        return 1;
    }
    set_stage(job, IMPORT_CHECKING, 0);
    if (!apk_open(apk)) {
        snprintf(job->verdict, sizeof job->verdict, "not-zip");
        return fail(job, "failed", "%s", "This file is not an APK (no ZIP directory).");
    }
    for (i = 0; i < apk_count(); i++) {
        const char *name = apk_entry(i, NULL, NULL, NULL);
        size_t len = strlen(name);
        if (len > 4 && !strcasecmp(name + len - 4, ".apk")) {
            snprintf(job->verdict, sizeof job->verdict, "bundle");
            fail(job, "failed", "This is an app bundle (XAPK/APKM/APKS) holding %s. Extract the base APK and choose that.",
                 name);
            apk_close(); /* frees name */
            return 0;
        }
    }
    if (apk_size(GAME_LIB) < 0) {
        apk_close();
        snprintf(job->verdict, sizeof job->verdict, "not-chroisen2");
        return fail(job, "failed", "%s", "This APK is not The Chronicles of Chroisen 2.");
    }
    lib = apk_read(GAME_LIB, &libSize);
    apk_close();
    if (lib) sha256_hex(lib, (size_t)libSize, libSha);
    if (lib && !strcmp(libSha, REF_LIB_SHA)) {
        free(lib);
        snprintf(job->verdict, sizeof job->verdict, "repacked");
        return fail(job, "failed",
                    "This is a modified or re-signed copy of Chroisen2 %s (game code matches, the APK does not). "
                    "Use the unmodified APK.",
                    IMPORT_VERSION);
    }
    free(lib);
    snprintf(job->verdict, sizeof job->verdict, "other-build");
    return fail(job, "failed",
                "This is a Chroisen2 build the port does not support. Supported: %s (SHA-256 "
                "c439a0f488a1ae4f8a531b79c230999383abeb551df05014d6731edf3b3aaf8e).",
                IMPORT_VERSION);
}

static int by_path(const void *a, const void *b) { return strcmp(((const File *)a)->path, ((const File *)b)->path); }

/* Extracts every asset entry into staging; fills files (sorted by name, as apk.c lists them). */
static int extract(const char *staging, File **outFiles, size_t *outCount, long *outTotal, ImportJob *job) {
    size_t i, count = apk_count(), n = 0, r;
    long total = 0, all = 0;
    File *files = calloc(count + 1, sizeof *files);
    if (!files) return fail(job, "failed", "%s", "out of memory");
    for (i = 0; i < count; i++) {
        uint32_t size;
        const char *name = apk_entry(i, &size, NULL, NULL);
        if (is_asset(name)) all += (long)size;
    }
    for (i = 0; i < count; i++) {
        uint32_t size, crc;
        unsigned flags;
        const char *name = apk_entry(i, &size, &crc, &flags);
        unsigned char *data = NULL;
        long got = -1;
        char path[4096];
        FILE *f;
        if (!is_asset(name)) continue;
        if (!safe_path(name)) { fail(job, "failed", "unsafe entry name %s", name); goto bad; }
        if (n && !strcmp(files[n - 1].path, name)) { fail(job, "failed", "duplicate entry %s", name); goto bad; }
        if (!(flags & 1)) data = apk_read(name, &got);
        if (!data || got != (long)size || (uint32_t)crc32(0, data, (uInt)size) != crc) {
            free(data);
            fail(job, "failed", "damaged entry %s (size or CRC-32)", name);
            goto bad;
        }
        snprintf(path, sizeof path, "%s/%s", staging, name);
        *strrchr(path, '/') = 0;
        if (import_mkdirs(path)) { free(data); fail(job, "failed", "cannot create %s", path); goto bad; }
        path[strlen(path)] = '/';
        if (!(f = fopen(path, "wbx")) || fwrite(data, 1, size, f) != size || fclose(f)) {
            free(data);
            fail(job, "failed", "cannot write %s", path);
            goto bad;
        }
        files[n].path = strdup(name), files[n].size = (long)size;
        sha256_hex(data, size, files[n++].sha);
        total += (long)size;
        free(data);
        job->progress = all ? (double)total / (double)all : 1;
    }
    for (r = 0; r < sizeof REQUIRED / sizeof *REQUIRED; r++) {
        File key;
        key.path = (char *)REQUIRED[r];
        if (!bsearch(&key, files, n, sizeof *files, by_path)) { fail(job, "failed", "missing entry %s", REQUIRED[r]); goto bad; }
    }
    *outFiles = files, *outCount = n, *outTotal = total;
    return 1;
bad:
    free_files(files, n);
    return 0;
}

static int take_lock(const char *lock, ImportJob *job) {
    int attempt, fd;
    char pidText[32];
    for (attempt = 0; (fd = open(lock, O_WRONLY | O_CREAT | O_EXCL, 0644)) < 0; attempt++) {
        long pid = 0;
        FILE *f;
        if (errno != EEXIST || attempt) return fail(job, "locked", "Could not take the import lock %s.", lock);
        if ((f = fopen(lock, "r"))) {
            if (fscanf(f, "%ld", &pid) != 1) pid = 0;
            fclose(f);
        }
        if (pid > 0 && (!kill((pid_t)pid, 0) || errno == EPERM))
            return fail(job, "locked", "Another import is running (%s).", lock);
        unlink(lock);
    }
    snprintf(pidText, sizeof pidText, "%ld\n", (long)getpid());
    if (write(fd, pidText, strlen(pidText)) < 0) {}
    close(fd);
    return 1;
}

int import_apk(const char *apk, const char *dataDir, int deep, int force, ImportJob *job) {
    char gameRoot[4096], gameDir[4096], lock[4096], manifest[4096], staging[4096], old[4096], tmp[4200], sha[65];
    File *files = NULL, *existing = NULL;
    size_t nfiles = 0, nexisting = 0;
    long total = 0;
    int ok = 0;
    old[0] = 0;
    job->status[0] = job->message[0] = 0;
    if (strlen(dataDir) > 3000) return set_stage(job, IMPORT_FAILED, 0), fail(job, "failed", "%s", "data folder path too long");
    if (!import_identify(apk, job)) {
        set_stage(job, IMPORT_FAILED, 0);
        return 0;
    }
    snprintf(gameRoot, sizeof gameRoot, "%s/game", dataDir);
    snprintf(gameDir, sizeof gameDir, "%s/%s", gameRoot, IMPORT_VERSION);
    snprintf(manifest, sizeof manifest, "%s/manifest.json", gameRoot);
    snprintf(lock, sizeof lock, "%s/.import.lock", gameRoot);
    if (import_mkdirs(gameRoot)) {
        fail(job, "failed", "Cannot create the data folder %s.", gameRoot);
        set_stage(job, IMPORT_FAILED, 0);
        return 0;
    }
    if (!take_lock(lock, job)) return set_stage(job, IMPORT_FAILED, 0), 0;
    set_stage(job, IMPORT_CHECKING, 0);
    if ((nexisting = read_manifest(manifest, sha, &existing)) && !strcmp(sha, job->sha256) && !force &&
        check_files(gameDir, existing, nexisting, deep, job)) {
        snprintf(job->status, sizeof job->status, "unchanged");
        snprintf(job->message, sizeof job->message, "Chroisen2 %s is already imported (%zu files).", IMPORT_VERSION,
                 nexisting);
        ok = 1;
        goto done;
    }
    set_stage(job, IMPORT_EXTRACTING, 0);
    if (!apk_open(apk)) { fail(job, "failed", "%s", "This file is not an APK (no ZIP directory)."); goto done; }
    snprintf(staging, sizeof staging, "%s/.staging-%ld", gameRoot, (long)getpid());
    remove_tree(staging);
    if (mkdir(staging, 0755)) { fail(job, "failed", "cannot create %s", staging); goto closed; }
    if (!extract(staging, &files, &nfiles, &total, job)) goto staged;
    snprintf(old, sizeof old, "%s/.old-%ld", gameRoot, (long)getpid());
    remove_tree(old);
    if (!access(gameDir, F_OK) && rename(gameDir, old)) { fail(job, "failed", "cannot move %s", gameDir); goto staged; }
    if (rename(staging, gameDir)) { fail(job, "failed", "cannot move %s", staging); goto staged; }
    snprintf(tmp, sizeof tmp, "%s.tmp-%ld", manifest, (long)getpid());
    if (write_manifest(tmp, job->sha256, IMPORT_APK_SIZE, files, nfiles, total) || rename(tmp, manifest)) {
        unlink(tmp);
        fail(job, "failed", "cannot write %s", manifest);
        goto staged;
    }
    snprintf(job->status, sizeof job->status, "%s", nexisting ? "repaired" : "imported");
    snprintf(job->message, sizeof job->message, "Imported Chroisen2 %s: %zu files, %ld bytes.", IMPORT_VERSION, nfiles,
             total);
    ok = 1;
staged:
    remove_tree(staging);
    if (old[0]) remove_tree(old);
closed:
    apk_close();
done:
    free_files(files, nfiles);
    free_files(existing, nexisting);
    unlink(lock);
    set_stage(job, ok ? IMPORT_DONE : IMPORT_FAILED, 1);
    return ok;
}

int import_verify(const char *dataDir, int deep, ImportJob *job) {
    return verify(dataDir, !!deep, job);
}
int import_startup(const char *dataDir, ImportJob *job) {
    return verify(dataDir, -1, job);
}
