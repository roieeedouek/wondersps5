/* (longshot v4.0.0, host/romfs.c, GPL-3.0-or-later; changed for Wondershot) romfs.h says what and why. The decoded-file
   cache is Longshot's; the folder fallback is gone (a folder is read by the code that always read it) and there are two
   mounts, the game's RomFS and the add-on's. */
#include "romfs.h"
#include "romfs_index.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif
#include <stdio.h>

/* one zstd frame (src, n) decoded into dst (cap bytes): the bytes it holds, or (size_t)-1 (zs.c: the host's libzstd) */
size_t hos_zs_frame(void *dst, size_t cap, const void *src, size_t n);
/* the first cap bytes a frame holds, from its start (src, n: enough of it for them): how many, or (size_t)-1 (zs.c) */
size_t hos_zs_frame_head(void *dst, size_t cap, const void *src, size_t n);
void hos_log(const char *fmt, ...);   /* (hos_thread.c) */

/* ---- the mounts */
#define MOUNTS 2
static struct {
    char root[HOS_ROMFS_PATH];
    size_t n;   /* (the root's length, no separator at its end) */
    HosRomfsIndex *ix;
} mounts[MOUNTS];
static int nmounts;

int hos_romfs_mount(const char *root, const char *index_path, char *why, size_t cap) {
    size_t n = strlen(root);
    while (n && (root[n - 1] == '/' || root[n - 1] == '\\')) n--;
    if (nmounts == MOUNTS || !n || n >= HOS_ROMFS_PATH) {
        if (why && cap) snprintf(why, cap, "romfs_index_bad: %s: too many mounts, or too long a folder path", root);
        return 0;
    }
    HosRomfsIndex *ix = hos_romfs_index_open(index_path, why, cap);
    if (!ix) return 0;
    memcpy(mounts[nmounts].root, root, n);
    mounts[nmounts].root[n] = 0;
    mounts[nmounts].n = n;
    mounts[nmounts].ix = ix;
    nmounts++;
    hos_log("romfs: %u files read in place from %s, as %s", hos_romfs_index_count(ix), hos_romfs_index_nup(ix), root);
    if (hos_romfs_index_recovered(ix))
        hos_log("romfs: the .nup was not where the game's index named it: this is the one .nup inside the game folder that is the one "
                "it was built from%s", hos_romfs_index_recovered(ix) == 2 ? "; the index names it now" : " (the index could not be updated)");
    return 1;
}

void hos_romfs_unmount_all(void) {
    while (nmounts) hos_romfs_index_close(mounts[--nmounts].ix);
}

/* the mount path lies in, and its part under the root ("" the root itself); NULL when in none */
static const HosRomfsIndex *under(const char *path, const char **rel) {
    for (int m = 0; m < nmounts; m++) {
        size_t i = 0;
        for (; i < mounts[m].n; i++) {
            const char a = mounts[m].root[i] == '\\' ? '/' : mounts[m].root[i], b = path[i] == '\\' ? '/' : path[i];
            if (a != b) break;
        }
        if (i != mounts[m].n || (path[i] && path[i] != '/' && path[i] != '\\')) continue;
        while (path[i] == '/' || path[i] == '\\') i++;
        *rel = path + i;
        return mounts[m].ix;
    }
    return NULL;
}

int hos_romfs_indexed(const char *path) {
    const char *rel;
    return nmounts && under(path, &rel) != NULL;
}

/* rel in ix: 1 a file (*e), 2 a folder, 0 neither. On Windows a name in another case is found too, as in a folder */
static int find(const HosRomfsIndex *ix, const char *rel, HosRomfsEntry *e) {
    int kind = hos_romfs_index_find(ix, rel, e);
#ifdef _WIN32
    char spelled[HOS_ROMFS_PATH];
    if (!kind && hos_romfs_index_case(ix, rel, spelled, sizeof spelled)) kind = hos_romfs_index_find(ix, spelled, e);
#endif
    return kind;
}

int hos_romfs_stat(const char *path, uint64_t *size) {
    const char *rel;
    const HosRomfsIndex *ix = under(path, &rel);
    if (!ix) return 0;
    HosRomfsEntry e;
    const int kind = find(ix, rel, &e);
    if (kind == 1 && size) *size = e.size;
    return kind;
}

int hos_romfs_spelling(const char *path, char *rel, size_t cap) {
    const char *r;
    const HosRomfsIndex *ix = under(path, &r);
    return ix && hos_romfs_index_case(ix, r, rel, cap);
}

int hos_romfs_list(const char *path, HosRomfsVisit fn, void *arg) {
    const char *rel;
    const HosRomfsIndex *ix = under(path, &rel);
    if (!ix) return -1;
#ifdef _WIN32
    char spelled[HOS_ROMFS_PATH];
    if (!hos_romfs_index_find(ix, rel, NULL) && hos_romfs_index_case(ix, rel, spelled, sizeof spelled)) rel = spelled;
#endif
    return hos_romfs_index_list(ix, rel, fn, arg);
}

/* ---- a zstd-stored file of the .nup, decoded: shared by every open of it, and kept a while after its last close (the game
   opens some files again and again), the closed ones under KEEP_CLOSED bytes, the least recently used let go first */
typedef struct Decoded {
    struct Decoded *next;
    const HosRomfsIndex *ix;
    uint64_t offset, stored;   /* (its frame's place and length in the .nup, and size: the key) */
    uint8_t *data;
    uint64_t size, used;   /* (used: when it was last closed) */
    int opens;
} Decoded;
#define KEEP_CLOSED (256ull << 20)
static uint64_t closed_bytes, held_bytes, closes;

struct HosRomfsFile {
    const HosRomfsIndex *ix;
    HosRomfsEntry e;
    Decoded *decoded;   /* (a zstd-stored one, decoded at its open) */
};

/* (the decoded files' list: taken at an open and a close of a zstd-stored file only, never by a read) */
static Decoded *decoded;
#ifdef _WIN32
static SRWLOCK decoded_lock = SRWLOCK_INIT;
#define LOCK() AcquireSRWLockExclusive(&decoded_lock)
#define UNLOCK() ReleaseSRWLockExclusive(&decoded_lock)
#else
static pthread_mutex_t decoded_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&decoded_lock)
#define UNLOCK() pthread_mutex_unlock(&decoded_lock)
#endif

/* (under the lock) the copy of e's frame, opened once more; NULL when none */
static Decoded *reopen(const HosRomfsIndex *ix, const HosRomfsEntry *e) {
    for (Decoded *d = decoded; d; d = d->next)
        if (d->ix == ix && d->offset == e->offset && d->stored == e->stored && d->size == e->size) {
            if (!d->opens++) closed_bytes -= d->size;
            return d;
        }
    return NULL;
}

/* e's file decoded, or the copy another open made; NULL when it cannot be read or decoded. Decoded outside the lock:
   two first opens at once may both decode, and the first to finish is kept */
static Decoded *decode(const HosRomfsIndex *ix, const HosRomfsEntry *e) {
    LOCK();
    Decoded *had = reopen(ix, e);
    UNLOCK();
    if (had) return had;
    uint8_t *frame = (uint8_t *)malloc(e->stored ? (size_t)e->stored : 1), *data = (uint8_t *)malloc((size_t)e->size + 1);
    const int ok = frame && data && hos_romfs_index_read_stored(ix, e, frame) &&
                   hos_zs_frame(data, (size_t)e->size, frame, (size_t)e->stored) == (size_t)e->size;
    free(frame);
    Decoded *mine = ok ? (Decoded *)malloc(sizeof *mine) : NULL;
    if (!mine) {
        free(data);
        hos_log("romfs: a file of the .nup at %llu (%llu bytes) could not be read or decoded",
                (unsigned long long)e->offset, (unsigned long long)e->size);
        return NULL;
    }
    *mine = (Decoded){NULL, ix, e->offset, e->stored, data, e->size, 0, 1};
    LOCK();
    if ((had = reopen(ix, e))) {
        UNLOCK();
        free(data), free(mine);
        return had;
    }
    mine->next = decoded, decoded = mine;
    held_bytes += e->size;
    UNLOCK();
    return mine;
}

static void release(Decoded *d) {
    Decoded *gone = NULL;   /* (let go of: freed outside the lock) */
    LOCK();
    if (!--d->opens) {
        d->used = ++closes;
        closed_bytes += d->size;
        while (closed_bytes > KEEP_CLOSED) {
            Decoded **oldest = NULL;
            for (Decoded **p = &decoded; *p; p = &(*p)->next)
                if (!(*p)->opens && (!oldest || (*p)->used < (*oldest)->used)) oldest = p;
            Decoded *o = *oldest;
            *oldest = o->next;
            closed_bytes -= o->size, held_bytes -= o->size;
            o->next = gone, gone = o;
        }
    }
    UNLOCK();
    while (gone) {
        Decoded *next = gone->next;
        free(gone->data), free(gone);
        gone = next;
    }
}

uint64_t hos_romfs_decoded_bytes(void) {
    LOCK();
    const uint64_t n = held_bytes;
    UNLOCK();
    return n;
}

/* ---- open files */
HosRomfsFile *hos_romfs_open(const char *path) {
    const char *rel;
    const HosRomfsIndex *ix = under(path, &rel);
    HosRomfsFile f = {ix, {0, 0, 0, 0}, NULL};
    if (!ix || find(ix, rel, &f.e) != 1) return NULL;
    if (f.e.zstd && !(f.decoded = decode(ix, &f.e))) return NULL;
    HosRomfsFile *out = (HosRomfsFile *)malloc(sizeof *out);
    if (out) *out = f;
    else if (f.decoded) release(f.decoded);
    return out;
}

uint64_t hos_romfs_file_size(const HosRomfsFile *f) { return f->e.size; }

int64_t hos_romfs_file_read(HosRomfsFile *f, uint64_t off, void *buf, uint64_t n) {
    if (off >= f->e.size) return 0;
    if (!f->decoded) return hos_romfs_index_read(f->ix, &f->e, off, buf, n);
    if (n > f->e.size - off) n = f->e.size - off;
    memcpy(buf, f->decoded->data + off, (size_t)n);
    return (int64_t)n;
}

void hos_romfs_file_close(HosRomfsFile *f) {
    if (!f) return;
    if (f->decoded) release(f->decoded);
    free(f);
}

uint8_t *hos_romfs_read(const char *path, size_t *n, size_t limit) {
    HosRomfsFile *f = hos_romfs_open(path);
    if (!f) return NULL;
    uint8_t *b = f->e.size <= limit ? (uint8_t *)malloc((size_t)f->e.size + 1) : NULL;
    if (b && hos_romfs_file_read(f, 0, b, f->e.size) != (int64_t)f->e.size) free(b), b = NULL;
    if (b) b[f->e.size] = 0, *n = (size_t)f->e.size;
    hos_romfs_file_close(f);
    return b;
}

int64_t hos_romfs_head(const char *path, void *buf, size_t n, uint64_t *size) {
    const char *rel;
    const HosRomfsIndex *ix = under(path, &rel);
    HosRomfsEntry e;
    if (!ix || find(ix, rel, &e) != 1) return -1;
    if (size) *size = e.size;
    if (n > e.size) n = (size_t)e.size;
    if (!e.zstd) return hos_romfs_index_read(ix, &e, 0, buf, n);
    /* (a zstd-stored file: its first bytes from its frame's first blocks, not the whole file decoded) */
    uint8_t *frame = (uint8_t *)malloc(256u << 10);
    const int64_t got = frame ? hos_romfs_index_read_frame(ix, &e, 0, frame, 256u << 10) : -1;
    const size_t k = got > 0 ? hos_zs_frame_head(buf, n, frame, (size_t)got) : (size_t)-1;
    free(frame);
    if (k != (size_t)-1) return (int64_t)k;
    HosRomfsFile *f = hos_romfs_open(path);
    if (!f) return -1;
    const int64_t r = hos_romfs_file_read(f, 0, buf, n);
    hos_romfs_file_close(f);
    return r;
}
