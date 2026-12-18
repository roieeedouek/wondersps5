/* (longshot v4.0.0, host/romfs_index.c, GPL-3.0-or-later) The RomFS index's reader: romfs_index.h says what it is,
   nx2/nup.py (write_index) has the format and writes it. Changed for Wondershot: a .nup path kept relative to the
   index's folder, no sandbox handle, and errors worded for Wondershot's player. */
#include "romfs_index.h"
#include "romfs.h"   /* (HOS_ROMFS_PATH, hos_romfs_fold: declarations only) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#endif

#define HEADER 0x40
#define ENTRY 32
#define PATH_CAP HOS_ROMFS_PATH

struct HosRomfsIndex {
    uint8_t *raw;
    const uint8_t *table;
    const char *names;
    uint32_t count, names_n;
    uint32_t *folded;   /* (the entries by their names in lower case: hos_romfs_index_case) */
    char nup[PATH_CAP];
    RomfsFile file;
    int recovered;   /* (hos_romfs_index_recovered) */
};

static uint64_t rd64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- files: opened read-only, read at an offset (no shared cursor: any thread may read) */
#ifdef _WIN32
/* path (UTF-8) as Windows takes it: wide; when long (240 units or more: MAX_PATH less a file name), made whole by
   GetFullPathNameW (a relative path, ".." and "/" resolved, as Windows itself does for a short one) and given its
   extended form, \\?\C:\... or, on a share, \\?\UNC\server\share\... (Windows then takes it as it is). Already
   extended or a device's (\\?\, \\.\): as it is */
int romfs_os_wide(const char *path, wchar_t *w, size_t cap) {
    wchar_t plain[PATH_CAP + 8], full[PATH_CAP + 8];
    const int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, plain, PATH_CAP + 8);
    if (n <= 0) return 0;
    const int special = plain[0] == L'\\' && plain[1] == L'\\' && (plain[2] == L'?' || plain[2] == L'.');
    if (n - 1 < 240 || special) {
        if ((size_t)n > cap) return 0;
        memcpy(w, plain, (size_t)n * sizeof *w);
        return 1;
    }
    const DWORD got = GetFullPathNameW(plain, PATH_CAP + 8, full, NULL);
    if (!got || got >= PATH_CAP + 8) return 0;
    const int unc = full[0] == L'\\' && full[1] == L'\\';
    const wchar_t *prefix = unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
    const wchar_t *rest = unc ? full + 2 : full;
    if (wcslen(prefix) + wcslen(rest) + 1 > cap) return 0;
    wcscpy(w, prefix);
    wcscat(w, rest);
    return 1;
}
RomfsFile romfs_os_open(const char *path) {
    wchar_t w[PATH_CAP + 8];
    if (!romfs_os_wide(path, w, PATH_CAP + 8)) return ROMFS_NO_FILE;
    /* (overlapped: each read waits for its own, so threads reading one handle at once are not served one at a time. Read
       access only: nothing here ever writes the player's .nup. No FILE_SHARE_DELETE, so Windows refuses to move it while
       the game runs rather than the next start failing) */
    return CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
}
/* (an overlapped read on a handle others read too waits on an event of its own: one a call, made and closed with it, a
   few microseconds against the read; a thread's own kept one would outlive its thread) */
int64_t romfs_os_read(RomfsFile f, uint64_t off, void *buf, uint64_t n) {
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ev) return -1;
    uint64_t done = 0;
    int64_t result = 0;
    while (done < n) {
        OVERLAPPED ov = {0};
        const uint64_t o = off + done;
        ov.Offset = (DWORD)o, ov.OffsetHigh = (DWORD)(o >> 32);
        ov.hEvent = ev;
        DWORD got = 0, want = (DWORD)(n - done > 0x40000000 ? 0x40000000 : n - done);
        if (!ReadFile(f, (uint8_t *)buf + done, want, &got, &ov) &&
            (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(f, &ov, &got, TRUE))) {
            if (GetLastError() != ERROR_HANDLE_EOF) result = -1;
            break;
        }
        if (!got) break;
        done += got;
    }
    CloseHandle(ev);
    return result < 0 ? -1 : (int64_t)done;
}
int64_t romfs_os_size(RomfsFile f) {
    LARGE_INTEGER s;
    return GetFileSizeEx(f, &s) ? (int64_t)s.QuadPart : -1;
}
void romfs_os_close(RomfsFile f) { CloseHandle(f); }
/* whether anything is at path (a file or a folder), even one that cannot be opened */
static int os_exists(const char *path) {
    wchar_t w[PATH_CAP + 8];
    return romfs_os_wide(path, w, PATH_CAP + 8) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}
/* path written whole, by way of path.part, or not at all: 1 when done */
static int os_write_whole(const char *path, const void *data, size_t n) {
    char part[PATH_CAP + 8];
    wchar_t w[PATH_CAP + 8], wp[PATH_CAP + 8];
    if ((size_t)snprintf(part, sizeof part, "%s.part", path) >= sizeof part || !romfs_os_wide(path, w, PATH_CAP + 8) ||
        !romfs_os_wide(part, wp, PATH_CAP + 8))
        return 0;
    HANDLE f = CreateFileW(wp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD put = 0;
    const int ok = WriteFile(f, data, (DWORD)n, &put, NULL) && put == n && FlushFileBuffers(f);
    CloseHandle(f);
    if (ok && MoveFileExW(wp, w, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 1;
    DeleteFileW(wp);
    return 0;
}
#else
RomfsFile romfs_os_open(const char *path) { return open(path, O_RDONLY | O_CLOEXEC); }
int64_t romfs_os_read(RomfsFile f, uint64_t off, void *buf, uint64_t n) {
    uint64_t done = 0;
    while (done < n) {
        const ssize_t got = pread(f, (uint8_t *)buf + done, (size_t)(n - done > 0x40000000 ? 0x40000000 : n - done), (off_t)(off + done));
        if (got < 0) return -1;
        if (!got) break;
        done += (uint64_t)got;
    }
    return (int64_t)done;
}
int64_t romfs_os_size(RomfsFile f) {
    struct stat st;
    return fstat(f, &st) ? -1 : (int64_t)st.st_size;
}
void romfs_os_close(RomfsFile f) { close(f); }
static int os_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}
static int os_write_whole(const char *path, const void *data, size_t n) {
    char part[PATH_CAP + 8];
    if ((size_t)snprintf(part, sizeof part, "%s.part", path) >= sizeof part) return 0;
    const int f = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (f < 0) return 0;
    const int ok = write(f, data, n) == (ssize_t)n && fsync(f) == 0;
    close(f);
    if (ok && rename(part, path) == 0) return 1;
    unlink(part);
    return 0;
}
#endif

static int fail(char *why, size_t cap, const char *text, const char *path) {
    if (why && cap) snprintf(why, cap, text, path);
    return 0;
}

static const char *name_of(const HosRomfsIndex *ix, uint32_t k, size_t *len);
static int compare(const char *a, size_t an, const char *b, size_t bn);

/* a and b compared as the same letters in either case (ASCII: what Windows' file names fold) */
static int compare_folded(const char *a, size_t an, const char *b, size_t bn) {
    for (size_t i = 0; i < an && i < bn; i++) {
        const int x = hos_romfs_fold((unsigned char)a[i]), y = hos_romfs_fold((unsigned char)b[i]);
        if (x != y) return x - y;
    }
    return (an > bn) - (an < bn);
}

/* Every entry within the index and the .nup (of nup_size bytes), of a sane size, the names in strict order (a lookup
   is a binary search): what a damaged or a hand-made index would break */
static const HosRomfsIndex *sorting;   /* (qsort has no context argument: the index being checked or folded, at open only) */
static int by_offset(const void *a, const void *b) {
    const uint64_t x = rd64(sorting->table + (size_t)*(const uint32_t *)a * ENTRY), y = rd64(sorting->table + (size_t)*(const uint32_t *)b * ENTRY);
    return (x > y) - (x < y);
}

static int entries_sane(const HosRomfsIndex *ix, uint64_t nup_size) {
    const char *prev = NULL;
    size_t prev_n = 0;
    for (uint32_t k = 0; k < ix->count; k++) {
        const uint8_t *e = ix->table + (size_t)k * ENTRY;
        const uint64_t off = rd64(e), size = rd64(e + 8), stored = rd64(e + 16);
        const size_t name_n = (size_t)(e[28] | e[29] << 8);
        if ((uint64_t)rd32(e + 24) + name_n > ix->names_n || !name_n || e[30] > 1 || e[31]) return 0;
        /* (a raw file is its bytes; a zstd one is decoded whole in memory, at most 1 GB, its frame at most a little
           larger than its content: raw blocks of 128 KB take 3 bytes each, the header 18) */
        const uint64_t extent = e[30] ? stored : size;
        if (e[30] && (size > (1ull << 30) || stored > size + (size >> 15) + 64)) return 0;
        if (extent > nup_size || off > nup_size - extent) return 0;
        const char *name = ix->names + rd32(e + 24);
        if (prev && compare(prev, prev_n, name, name_n) >= 0) return 0;
        prev = name, prev_n = name_n;
    }
    /* (entries at one offset are one file's: a stand-in shares its frame whole. Two of other sizes, lengths or codecs
       there would read one's bytes as the other's. Empty files read nothing and may be anywhere: left out of the sort,
       so one between two others at their offset hides no pair. builder/crates/game-files/src/romfs.rs's `refused` makes
       these very checks at build time) */
    uint32_t *at = (uint32_t *)malloc(sizeof *at * (ix->count ? ix->count : 1));
    if (!at) return 0;
    uint32_t sized = 0;
    for (uint32_t k = 0; k < ix->count; k++)
        if (rd64(ix->table + (size_t)k * ENTRY + 8)) at[sized++] = k;
    sorting = ix;
    qsort(at, sized, sizeof *at, by_offset);
    int ok = 1;
    for (uint32_t k = 1; ok && k < sized; k++) {
        const uint8_t *a = ix->table + (size_t)at[k - 1] * ENTRY, *b = ix->table + (size_t)at[k] * ENTRY;
        if (rd64(a) == rd64(b) && (memcmp(a + 8, b + 8, 16) || a[30] != b[30])) ok = 0;
    }
    free(at);
    return ok;
}

static int by_folded(const void *a, const void *b) {
    size_t an, bn;
    const char *x = name_of(sorting, *(const uint32_t *)a, &an), *y = name_of(sorting, *(const uint32_t *)b, &bn);
    const int c = compare_folded(x, an, y, bn);
    return c ? c : (*(const uint32_t *)a > *(const uint32_t *)b) - (*(const uint32_t *)a < *(const uint32_t *)b);
}

/* the entries in folded order (each index is opened once, by one thread: hos_main.c, a test) */
static int fold(HosRomfsIndex *ix) {
    ix->folded = (uint32_t *)malloc(sizeof *ix->folded * (ix->count ? ix->count : 1));
    if (!ix->folded) return 0;
    for (uint32_t k = 0; k < ix->count; k++) ix->folded[k] = k;
    sorting = ix;
    qsort(ix->folded, ix->count, sizeof *ix->folded, by_folded);
    sorting = NULL;
    return 1;
}

/* The index names a .nup inside the game folder relative to that folder, so the folder can be moved: resolved here
   against the index's own folder, never the working directory. 0 when it does not fit */
static int resolve_nup(const char *index_path, char *nup) {
    const int absolute = nup[0] == '/' || nup[0] == '\\' || (nup[0] && nup[1] == ':');
    if (absolute) return 1;
    size_t dir = strlen(index_path);
    while (dir && index_path[dir - 1] != '/' && index_path[dir - 1] != '\\') dir--;
    char whole[PATH_CAP];
    if ((size_t)snprintf(whole, sizeof whole, "%.*s%s", (int)dir, index_path, nup) >= sizeof whole) return 0;
    memcpy(nup, whole, strlen(whole) + 1);
    return 1;
}

/* ---- the .nup, found again inside the game folder when the path the index names is gone (the folder was moved and the
   index named the .nup by a path from before, or the .nup was moved into the folder afterwards). Only a file that is the
   very .nup the index was made from is taken: a .nup of that size whose header holds the same TOC SHA-256 (which holds
   every file's own SHA-256), and only when exactly one is there. A name alone proves nothing. nx2/nup.py (find_nups) does the
   same search with the same limits for the Builder. Links are not followed (a game folder may hold a junction to a whole
   dump); the install's own folders at its top are not entered. */
#define SCAN_DEPTH 8
#define SCAN_ENTRIES 50000
typedef struct {
    uint64_t size;
    const uint8_t *toc;   /* (32 bytes) */
    int found, seen, complete;
    char rel[PATH_CAP];   /* (the first one found: its path under the folder, '/' between parts) */
} Scan;

static int ends_with_nup(const char *name) {
    const size_t n = strlen(name);
    return n >= 4 && name[n - 4] == '.' && hos_romfs_fold((unsigned char)name[n - 3]) == 'n' &&
           hos_romfs_fold((unsigned char)name[n - 2]) == 'u' && hos_romfs_fold((unsigned char)name[n - 1]) == 'p';
}

static int skipped_at_top(const char *name) {
    static const char *const own[] = {"romfs", "dlc", "wide_ui", "cache", "cache.hdr-aside", "shader_overrides", "build-workspace",
                                      "logs", "user", "prompts", "mods"};
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) {
        size_t k = 0;
        while (own[i][k] && name[k] && hos_romfs_fold((unsigned char)name[k]) == own[i][k]) k++;
        if (!own[i][k] && !name[k]) return 1;
    }
    return 0;
}

/* an open file is a .nup of that size with that TOC hash (its header's SHA-256 at +0x18): the one an index was made from */
static int is_that_nup(RomfsFile f, uint64_t size, const uint8_t *toc) {
    uint8_t head[0x80];
    return romfs_os_size(f) == (int64_t)size && romfs_os_read(f, 0, head, sizeof head) == (int64_t)sizeof head &&
           !memcmp(head, "NUP\x01", 4) && !memcmp(head + 0x18, toc, 32);
}

static void join(char *out, size_t cap, const char *dir, const char *name) {
    const size_t n = strlen(dir);
    snprintf(out, cap, "%s%s%s", dir, n && (dir[n - 1] == '/' || dir[n - 1] == '\\') ? "" : "/", name);
}

static void walk(const char *dir, const char *rel, int depth, Scan *sc);

/* one entry of dir (rel: dir under the folder searched, with its '/'): a folder is entered, a .nup of the right size looked into */
static void entry(const char *dir, const char *rel, const char *name, int is_dir, int is_file, uint64_t size, int depth, Scan *sc) {
    if (sc->seen++ >= SCAN_ENTRIES) {
        sc->complete = 0;
        return;
    }
    char path[PATH_CAP], under[PATH_CAP];
    join(path, sizeof path, dir, name);
    if ((size_t)snprintf(under, sizeof under, "%s%s", rel, name) >= sizeof under) return;
    if (is_dir) {
        char inside[PATH_CAP];
        if (depth < SCAN_DEPTH && !(depth == 0 && skipped_at_top(name)) && (size_t)snprintf(inside, sizeof inside, "%s/", under) < sizeof inside)
            walk(path, inside, depth + 1, sc);
    } else if (is_file && size == sc->size && ends_with_nup(name)) {
        RomfsFile f = romfs_os_open(path);
        if (f == ROMFS_NO_FILE) return;
        if (is_that_nup(f, sc->size, sc->toc) && sc->found++ == 0) snprintf(sc->rel, sizeof sc->rel, "%s", under);
        romfs_os_close(f);
    }
}

#ifdef _WIN32
static void walk(const char *dir, const char *rel, int depth, Scan *sc) {
    char pattern[PATH_CAP];
    wchar_t w[PATH_CAP + 8];
    join(pattern, sizeof pattern, dir, "*");
    if (!romfs_os_wide(pattern, w, PATH_CAP + 8)) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(w, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char name[PATH_CAP];
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL))
            continue;
        const int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry(dir, rel, name, is_dir, !is_dir, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow, depth, sc);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
#else
static void walk(const char *dir, const char *rel, int depth, Scan *sc) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char path[PATH_CAP];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        join(path, sizeof path, dir, e->d_name);
        if (lstat(path, &st) || S_ISLNK(st.st_mode)) continue;
        entry(dir, rel, e->d_name, S_ISDIR(st.st_mode), S_ISREG(st.st_mode), (uint64_t)st.st_size, depth, sc);
    }
    closedir(d);
}
#endif

/* the .nup inside the index's own folder: how many of them there are (the first's path under the folder in sc->rel), or -1
   when there were too many files to look at them all (none is then taken: another could be there) */
static int find_in_folder(const char *index_path, uint64_t size, const uint8_t *toc, Scan *sc) {
    char dir[PATH_CAP];
    size_t n = strlen(index_path);
    while (n && index_path[n - 1] != '/' && index_path[n - 1] != '\\') n--;
    if (n >= sizeof dir) return 0;
    memcpy(dir, index_path, n);
    dir[n] = 0;
    if (!n) strcpy(dir, ".");
    memset(sc, 0, sizeof *sc);
    sc->size = size, sc->toc = toc, sc->complete = 1;
    walk(dir, "", 0, sc);
    return sc->complete ? sc->found : -1;
}

/* the index with its .nup named rel (from the index's folder), every entry as it was: written by way of a .part file, or
   not at all. 1 when written. Failing (a folder that cannot be written to) costs nothing: the .nup is found again next time */
static int name_nup_in_file(const char *index_path, const uint8_t *raw, size_t n, const char *rel) {
    const size_t path_n = strlen(rel), old_at = (HEADER + (size_t)rd32(raw + 0x38) + 7) / 8 * 8, new_at = (HEADER + path_n + 7) / 8 * 8;
    if (path_n >= PATH_CAP || old_at > n) return 0;
    const size_t total = new_at + (n - old_at);
    uint8_t *out = (uint8_t *)calloc(1, total);
    if (!out) return 0;
    memcpy(out, raw, HEADER);
    out[0x38] = (uint8_t)path_n, out[0x39] = (uint8_t)(path_n >> 8), out[0x3a] = (uint8_t)(path_n >> 16), out[0x3b] = (uint8_t)(path_n >> 24);
    memcpy(out + HEADER, rel, path_n);
    memcpy(out + new_at, raw + old_at, n - old_at);
    const int ok = os_write_whole(index_path, out, total);
    free(out);
    return ok;
}

HosRomfsIndex *hos_romfs_index_open(const char *index_path, char *why, size_t cap) {
    HosRomfsIndex *ix = (HosRomfsIndex *)calloc(1, sizeof *ix);
    if (!ix) return NULL;
    ix->file = ROMFS_NO_FILE;
    RomfsFile f = romfs_os_open(index_path);
    const int64_t n = f == ROMFS_NO_FILE ? -1 : romfs_os_size(f);
    ix->raw = n >= HEADER && n < (1ll << 31) ? (uint8_t *)malloc((size_t)n) : NULL;
    const int whole = ix->raw && romfs_os_read(f, 0, ix->raw, (uint64_t)n) == n;
    if (f != ROMFS_NO_FILE) romfs_os_close(f);
    const uint8_t *r = ix->raw;
    if (!whole || memcmp(r, "LSRI", 4) || rd32(r + 4) != 1) {
        fail(why, cap, "romfs_index_bad: %s is not a game files index of this version: build the game again", index_path);
        goto bad;
    }
    ix->count = rd32(r + 8);
    const uint32_t path_n = rd32(r + 0x38);
    ix->names_n = rd32(r + 0x3c);
    const uint64_t table_at = (HEADER + (uint64_t)path_n + 7) / 8 * 8, names_at = table_at + (uint64_t)ix->count * ENTRY;
    if (path_n >= PATH_CAP || names_at + ix->names_n != (uint64_t)n) {
        fail(why, cap, "romfs_index_bad: %s is damaged: build the game again", index_path);
        goto bad;
    }
    memcpy(ix->nup, r + HEADER, path_n);
    ix->nup[path_n] = 0;
    ix->table = r + table_at;
    ix->names = (const char *)r + names_at;
    if (!entries_sane(ix, rd64(r + 0x10))) {
        fail(why, cap, "romfs_index_bad: %s is damaged: build the game again", index_path);
        goto bad;
    }
    if (!fold(ix)) {
        fail(why, cap, "romfs_index_bad: %s: no memory for its table", index_path);
        goto bad;
    }
    /* (the .nup it was made from: its size and its TOC's SHA-256, which its header holds at +0x18) */
    if (!resolve_nup(index_path, ix->nup)) {
        fail(why, cap, "romfs_index_bad: %s: the .nup's path is too long. Build the game again in the Wondershot Builder", index_path);
        goto bad;
    }
    ix->file = romfs_os_open(ix->nup);
    Scan scan;
    int found_inside = 0;
    if (ix->file == ROMFS_NO_FILE && !os_exists(ix->nup)) {
        /* (the path the index names is gone: look for the very .nup inside the game folder, and take it only when it is the one) */
        const int found = find_in_folder(index_path, rd64(r + 0x10), r + 0x18, &scan);
        size_t dir = strlen(index_path);
        while (dir && index_path[dir - 1] != '/' && index_path[dir - 1] != '\\') dir--;
        if (found > 1) {
            fail(why, cap, "nup_ambiguous: the .nup this game was built from is not at\n%s\nand more than one copy of it is inside "
                           "the game folder, so none is picked for you.\n\nOpen the Wondershot Builder, choose the one to use and "
                           "press Relink. The game is not built again.", ix->nup);
            goto bad;
        }
        if (found == 1 && (size_t)snprintf(ix->nup, sizeof ix->nup, "%.*s%s", (int)dir, index_path, scan.rel) < sizeof ix->nup) {
            ix->file = romfs_os_open(ix->nup);
            found_inside = ix->file != ROMFS_NO_FILE;
        }
    }
    if (ix->file == ROMFS_NO_FILE) {
        if (os_exists(ix->nup))
            fail(why, cap, "nup_unreadable: Wondershot reads the game's files from your .nup, and it cannot be opened (is it in use, "
                           "or are you allowed to read it?):\n%s", ix->nup);
        else
            fail(why, cap, "nup_missing: Wondershot reads the game's files from your .nup, and it cannot be found:\n%s\n\n"
                           "It is not inside the game folder either. Open the Wondershot Builder, choose your .nup and press "
                           "Relink: the game is not built again.", ix->nup);
        goto bad;
    }
    if (!is_that_nup(ix->file, rd64(r + 0x10), r + 0x18)) {
        fail(why, cap, "nup_replaced: this is not the .nup the game was built from (it was replaced, or is incomplete):\n%s\n\n"
                       "Put the original back, or open the Wondershot Builder, choose the right .nup and press Relink. "
                       "If it is another game version, Rebuild.", ix->nup);
        goto bad;
    }
    /* (found in the folder: named from now on, so the next start does not look) */
    if (found_inside) ix->recovered = name_nup_in_file(index_path, r, (size_t)n, scan.rel) ? 2 : 1;
    return ix;
bad:
    hos_romfs_index_close(ix);
    return NULL;
}

void hos_romfs_index_close(HosRomfsIndex *ix) {
    if (!ix) return;
    if (ix->file != ROMFS_NO_FILE) romfs_os_close(ix->file);
    free(ix->folded);
    free(ix->raw);
    free(ix);
}

const char *hos_romfs_index_nup(const HosRomfsIndex *ix) { return ix->nup; }

int hos_romfs_index_recovered(const HosRomfsIndex *ix) { return ix->recovered; }

uint32_t hos_romfs_index_count(const HosRomfsIndex *ix) { return ix->count; }

/* rel as the index spells it: '/' between parts, no leading, trailing or doubled separator. Its length, or -1 */
static int normal(const char *rel, char *out) {
    size_t n = 0;
    for (const char *p = rel; *p; p++) {
        const char c = *p == '\\' ? '/' : *p;
        if (c == '/' && (n == 0 || out[n - 1] == '/')) continue;
        if (n + 1 >= PATH_CAP) return -1;
        out[n++] = c;
    }
    while (n && out[n - 1] == '/') n--;
    out[n] = 0;
    return (int)n;
}

static const char *name_of(const HosRomfsIndex *ix, uint32_t k, size_t *len) {
    const uint8_t *e = ix->table + (size_t)k * ENTRY;
    *len = (size_t)(e[28] | e[29] << 8);
    return ix->names + rd32(e + 24);
}

static int compare(const char *a, size_t an, const char *b, size_t bn) {
    const int c = memcmp(a, b, an < bn ? an : bn);
    return c ? c : (an > bn) - (an < bn);
}

/* the first entry whose name is not below key */
static uint32_t lower_bound(const HosRomfsIndex *ix, const char *key, size_t kn) {
    uint32_t lo = 0, hi = ix->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        size_t n;
        const char *name = name_of(ix, mid, &n);
        if (compare(name, n, key, kn) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static int starts(const HosRomfsIndex *ix, uint32_t k, const char *prefix, size_t pn) {
    size_t n;
    const char *name = k < ix->count ? name_of(ix, k, &n) : NULL;
    return name && n >= pn && !memcmp(name, prefix, pn);
}

int hos_romfs_index_find(const HosRomfsIndex *ix, const char *rel, HosRomfsEntry *out) {
    char key[PATH_CAP + 1];
    const int kn = normal(rel, key);
    if (kn < 0) return 0;
    if (kn == 0) return 2;
    const uint32_t k = lower_bound(ix, key, (size_t)kn);
    size_t n = 0;
    const char *name = k < ix->count ? name_of(ix, k, &n) : NULL;   /* (n set before it is read) */
    if (name && compare(name, n, key, (size_t)kn) == 0) {
        const uint8_t *e = ix->table + (size_t)k * ENTRY;
        if (out) out->offset = rd64(e), out->size = rd64(e + 8), out->stored = rd64(e + 16), out->zstd = e[30] == 1;
        return 1;
    }
    key[kn] = '/';
    return starts(ix, lower_bound(ix, key, (size_t)kn + 1), key, (size_t)kn + 1) ? 2 : 0;
}

int64_t hos_romfs_index_read(const HosRomfsIndex *ix, const HosRomfsEntry *e, uint64_t off, void *buf, uint64_t n) {
    if (e->zstd) return -1;
    if (off >= e->size) return 0;
    if (n > e->size - off) n = e->size - off;
    return romfs_os_read(ix->file, e->offset + off, buf, n);
}

int hos_romfs_index_read_stored(const HosRomfsIndex *ix, const HosRomfsEntry *e, void *buf) {
    return romfs_os_read(ix->file, e->offset, buf, e->stored) == (int64_t)e->stored;
}

int64_t hos_romfs_index_read_frame(const HosRomfsIndex *ix, const HosRomfsEntry *e, uint64_t off, void *buf, uint64_t n) {
    if (off >= e->stored) return 0;
    return romfs_os_read(ix->file, e->offset + off, buf, n > e->stored - off ? e->stored - off : n);
}

int hos_romfs_index_list(const HosRomfsIndex *ix, const char *rel, void (*fn)(void *arg, const char *name, int is_dir, uint64_t size),
                         void *arg) {
    char prefix[PATH_CAP + 1];
    int pn = normal(rel, prefix);
    if (pn < 0) return -1;
    if (pn) prefix[pn++] = '/';
    uint32_t k = lower_bound(ix, prefix, (size_t)pn);
    if (pn && !starts(ix, k, prefix, (size_t)pn)) return hos_romfs_index_find(ix, rel, NULL) == 2 ? 0 : -1;
    int count = 0;
    char last[PATH_CAP + 1] = "", name[PATH_CAP + 1];
    for (; starts(ix, k, prefix, (size_t)pn); k++) {
        size_t n;
        const char *full = name_of(ix, k, &n);
        const char *rest = full + pn;
        const size_t rn = n - (size_t)pn;
        const char *slash = (const char *)memchr(rest, '/', rn);
        const size_t len = slash ? (size_t)(slash - rest) : rn;
        if (len >= sizeof name) continue;
        memcpy(name, rest, len);
        name[len] = 0;
        if (slash) {   /* (a folder: its files are together, sorted; said once) */
            if (!strcmp(name, last)) continue;
            snprintf(last, sizeof last, "%s", name);
            fn(arg, name, 1, 0);
        } else {
            fn(arg, name, 0, rd64(ix->table + (size_t)k * ENTRY + 8));
        }
        count++;
    }
    return count;
}

/* the first entry in folded order whose name is not below key, folded */
static uint32_t folded_bound(const HosRomfsIndex *ix, const char *key, size_t kn) {
    uint32_t lo = 0, hi = ix->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        size_t n;
        const char *name = name_of(ix, ix->folded[mid], &n);
        if (compare_folded(name, n, key, kn) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

int hos_romfs_index_case(const HosRomfsIndex *ix, const char *rel, char *out, size_t cap) {
    char key[PATH_CAP + 2];
    const int kn = normal(rel, key);
    if (kn <= 0 || (size_t)kn >= cap) return 0;
    if (hos_romfs_index_find(ix, key, NULL)) {   /* (the very spelling first: two names may differ in case only) */
        memcpy(out, key, (size_t)kn + 1);
        return 1;
    }
    size_t n = 0;
    uint32_t at = folded_bound(ix, key, (size_t)kn);
    const char *name = at < ix->count ? name_of(ix, ix->folded[at], &n) : NULL;
    if (!name || compare_folded(name, n, key, (size_t)kn)) {
        /* (a folder: the first name under it, folded, gives the folder's spelling) */
        key[kn] = '/';
        at = folded_bound(ix, key, (size_t)kn + 1);
        name = at < ix->count ? name_of(ix, ix->folded[at], &n) : NULL;
        if (!name || n <= (size_t)kn || compare_folded(name, (size_t)kn + 1, key, (size_t)kn + 1)) return 0;
        n = (size_t)kn;
    }
    if (n >= cap) return 0;
    memcpy(out, name, n);
    out[n] = 0;
    return 1;
}
