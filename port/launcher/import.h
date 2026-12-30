/* the launcher's import of the player's APK, in C. It writes the same import as tools/src/apk-import.ts;
   the zip is read with port/host/apk.c.
   POSIX only for now (mkdir/rename/O_EXCL/kill/nftw); Windows needs _wmkdir/MoveFileEx/LockFile equivalents.

   Layout: <data>/game/1.0.6/<APK entry name> plus <data>/game/manifest.json (schema 1, byte-for-
   byte the JSON.stringify(manifest, null, 2) + "\n" of the TypeScript importer, so either accepts the other's). */
#ifndef C2R_LAUNCHER_IMPORT_H
#define C2R_LAUNCHER_IMPORT_H

#define IMPORT_VERSION "1.0.6"
#define IMPORT_APK_SIZE 48696449L

enum ImportStage { IMPORT_IDLE, IMPORT_HASHING, IMPORT_CHECKING, IMPORT_EXTRACTING, IMPORT_DONE, IMPORT_FAILED };

/* Shared with a UI thread: the worker writes, the UI polls. `stage` is written last (atomically) so `message`,
   `verdict` and `status` are complete once it reads IMPORT_DONE or IMPORT_FAILED. */
typedef struct {
    int stage;
    double progress;     /* 0..1 within the stage */
    char verdict[24];    /* identify: ok, not-zip, bundle, not-chroisen2, repacked, other-build, unreadable */
    char status[16];     /* import: imported, unchanged, repaired; verify: ok, failed */
    char message[1024];  /* what the player sees */
    char sha256[65];     /* of the APK, once hashed */
} ImportJob;

/* Is this the supported APK? Hashes it (progress in job) and, when it is not, says what it looks like.
   1 when supported. Leaves stage at IMPORT_HASHING/IMPORT_CHECKING (callers set the final stage). */
int import_identify(const char *apk, ImportJob *job);
/* Identify, then import into <dataDir>/game (idempotent: `unchanged` writes nothing; a damaged import is
   `repaired`). deep: the unchanged check compares SHA-256 too. force: always re-extract. 1 on success. */
int import_apk(const char *apk, const char *dataDir, int deep, int force, ImportJob *job);
/* Quick (type and size of every file) or deep (also SHA-256) check of <dataDir>/game. 1 when valid. */
int import_startup(const char *dataDir, ImportJob *job);
int import_verify(const char *dataDir, int deep, ImportJob *job);
/* "<dataDir>/game/1.0.6" when the manifest names that root (no file check); NULL otherwise. Static buffer. */
const char *import_game_dir(const char *dataDir);
/* Creates a folder and its parents. 0 on success. */
int import_mkdirs(const char *path);

#endif
