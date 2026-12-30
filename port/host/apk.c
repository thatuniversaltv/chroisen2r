/* minimal zip central-directory reader for the user's APK. Host code.
   Entries are indexed once (sorted by name) and inflated on demand with zlib.
   --apk may also name a folder imported by tools/src/apk-import.ts (<userdata>/game/<version>),
   whose files keep the APK entry names; entries are then read as plain files. */
#include "apk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

typedef struct { char *name; uint32_t offset, csize, size, crc; uint16_t method, flags; } Entry;
/* The largest entry of the 1.0.6 APK is 7.4 MB. An entry that claims more than this is not read. */
#define ENTRY_MAX (64u << 20)
static FILE *zip;
static long zipSize;
static Entry *entries;
static size_t count;
static char *root; /* set when apk_open was given an imported folder */

/* Entry name -> file under root. Names are APK entry names; refuse absolute and ".." names. */
static int root_path(const char *name, char *path, size_t size) {
    int n;
    if (!name[0] || name[0] == '/' || strstr(name, "..") || strchr(name, '\\')) return 0;
    n = snprintf(path, size, "%s/%s", root, name);
    return n > 0 && (size_t)n < size;
}

static long root_size(const char *name) {
    char path[4096];
    struct stat st;
    return root_path(name, path, sizeof path) && !stat(path, &st) && S_ISREG(st.st_mode) ? (long)st.st_size : -1;
}

static unsigned char *root_read(const char *name, long *size) {
    char path[4096];
    long n = root_size(name);
    unsigned char *out;
    FILE *file;
    if (n < 0 || n > ENTRY_MAX || !root_path(name, path, sizeof path) || !(file = fopen(path, "rb"))) return NULL;
    out = malloc((size_t)n + 1u);
    if (out && (fread(out, 1, (size_t)n, file) != (size_t)n || fgetc(file) != EOF || ferror(file))) { free(out); out = NULL; }
    fclose(file);
    if (!out) return NULL;
    out[n] = 0;
    if (size) *size = n;
    return out;
}

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }
static int by_name(const void *a, const void *b) { return strcmp(((const Entry *)a)->name, ((const Entry *)b)->name); }

int apk_open(const char *path) {
    unsigned char tail[65536 + 22], *cd, *p;
    long size, start, n, i;
    uint32_t cdsize, cdoff, total;
    struct stat st;
    apk_close();
    if (!stat(path, &st) && S_ISDIR(st.st_mode)) return (root = strdup(path)) != NULL;
    if (!(zip = fopen(path, "rb"))) return 0;
    if (fseek(zip, 0, SEEK_END) || (size = ftell(zip)) < 22) return apk_close(), 0;
    zipSize = size;
    start = size > (long)sizeof tail ? size - (long)sizeof tail : 0;
    fseek(zip, start, SEEK_SET);
    n = (long)fread(tail, 1, (size_t)(size - start), zip);
    for (i = n - 22; i >= 0 && le32(tail + i) != 0x06054b50u; i--) {}
    if (i < 0) return apk_close(), 0;
    total = le16(tail + i + 10);
    cdsize = le32(tail + i + 12);
    cdoff = le32(tail + i + 16);
    /* The directory has to lie inside the file; sizes come from the file and are not trusted. */
    if ((uint64_t)cdoff + cdsize > (uint64_t)size) return apk_close(), 0;
    if (!(cd = malloc((size_t)cdsize + 1u)) || !(entries = calloc(total + 1u, sizeof *entries))) return free(cd), apk_close(), 0;
    fseek(zip, (long)cdoff, SEEK_SET);
    if (fread(cd, 1, cdsize, zip) != cdsize) return free(cd), apk_close(), 0;
    for (p = cd; count < total && (size_t)(cd + cdsize - p) >= 46 && le32(p) == 0x02014b50u; count++) {
        uint16_t nlen = le16(p + 28), xlen = le16(p + 30), clen = le16(p + 32);
        Entry *e = &entries[count];
        if ((size_t)(cd + cdsize - p) < 46u + nlen + xlen + clen || !(e->name = malloc(nlen + 1u))) break;
        e->flags = le16(p + 8);
        e->method = le16(p + 10);
        e->crc = le32(p + 16);
        e->csize = le32(p + 20);
        e->size = le32(p + 24);
        e->offset = le32(p + 42);
        memcpy(e->name, p + 46, nlen);
        e->name[nlen] = 0;
        p += 46 + nlen + xlen + clen;
    }
    free(cd);
    qsort(entries, count, sizeof *entries, by_name);
    if (!count) apk_close();
    return count > 0;
}

void apk_close(void) {
    size_t i;
    if (zip) fclose(zip);
    zip = NULL;
    zipSize = 0;
    for (i = 0; i < count; i++) free(entries[i].name);
    free(entries);
    entries = NULL;
    count = 0;
    free(root);
    root = NULL;
}

size_t apk_count(void) { return root ? 0 : count; }

const char *apk_entry(size_t index, uint32_t *size, uint32_t *crc, unsigned *flags) {
    if (root || index >= count) return NULL;
    if (size) *size = entries[index].size;
    if (crc) *crc = entries[index].crc;
    if (flags) *flags = entries[index].flags;
    return entries[index].name;
}

static Entry *find(const char *name) {
    Entry key;
    key.name = (char *)name;
    return bsearch(&key, entries, count, sizeof *entries, by_name);
}

long apk_size(const char *name) {
    Entry *e;
    if (root) return root_size(name);
    e = find(name);
    return e ? (long)e->size : -1;
}

unsigned char *apk_read(const char *name, long *size) {
    Entry *e;
    unsigned char local[30], *in, *out;
    if (size) *size = 0;
    if (root) return root_read(name, size);
    if (!(e = find(name))) return NULL;
    /* Refuse what the file cannot hold: a stored entry is as long as its data, no entry is huge,
       and the data lies inside the file. */
    if ((e->method != 0 && e->method != 8) || (e->method == 0 && e->csize != e->size)) return NULL;
    if (e->size > ENTRY_MAX || (uint64_t)e->offset + 30 + e->csize > (uint64_t)zipSize) return NULL;
    if (fseek(zip, (long)e->offset, SEEK_SET)) return NULL;
    if (fread(local, 1, 30, zip) != 30 || le32(local) != 0x04034b50u) return NULL;
    if ((uint64_t)e->offset + 30 + le16(local + 26) + le16(local + 28) + e->csize > (uint64_t)zipSize) return NULL;
    fseek(zip, (long)e->offset + 30 + le16(local + 26) + le16(local + 28), SEEK_SET);
    out = malloc((size_t)e->size + 1u);
    in = e->method ? malloc((size_t)e->csize + 1u) : out;
    if (!out || !in || fread(in, 1, e->csize, zip) != e->csize) { free(out); if (in != out) free(in); return NULL; }
    if (e->method == 8) {
        z_stream z;
        int ok;
        memset(&z, 0, sizeof z);
        if (inflateInit2(&z, -MAX_WBITS) != Z_OK) { free(in); free(out); return NULL; }
        z.next_in = in; z.avail_in = e->csize; z.next_out = out; z.avail_out = e->size;
        ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == e->size;
        inflateEnd(&z);
        free(in);
        if (!ok) { free(out); return NULL; }
    }
    out[e->size] = 0;
    if (size) *size = (long)e->size;
    return out;
}
