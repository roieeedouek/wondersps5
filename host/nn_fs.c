/* nn::fs: mounts map to host folders.
     rom:      the game's RomFS, read-only: a folder, or (a direct-read build) the player's .nup mounted at that folder's
               path (romfs.h)
     save:     <user>/save/<uid>     (MountSaveData / MountSaveDataReadOnly)
     cache:    <user>/cache/<index>  (MountCacheStorage)
     temp:     <user>/temp           (MountTemporaryStorage)
   hos_romfs_dir and hos_user_dir are set by hos_main.c. Reads are positional (ReadFile with an offset), so any number
   of guest threads can read one file at once. Results: switchbrew "Error codes" (module 2 = fs). */
#include "hos.h"
#include "romfs.h"
#include "wonder_palette.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

/* (longshot) A game folder whose deepest file passes 260 characters (MAX_PATH: "E:\Games\...\romfs\Event\EventSetting\
   Ev..." at 262) is read too. The host paths here are up to HOS_FS_PATH bytes, and on Windows each file call goes through
   its wide function: the path converted from the game's UTF-8 strings and, when it is
   long and absolute, given the extended-length prefix \\?\ (with its / made \ and a doubled separator made one), which
   Windows takes without its long-paths setting. Short paths are as they were. */
#define HOS_FS_PATH 1024
#ifdef _WIN32
static const wchar_t *fs_wide(const char *p, wchar_t *w, size_t cap) {
    const size_t n = strlen(p);
    const int already = p[0] == '\\' && p[1] == '\\' && p[2] == '?';
    const int unc = !already && p[0] == '\\' && p[1] == '\\';
    const int drive = p[0] && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
    const int extended = !already && n >= 240 && (drive || unc);
    size_t at = 0;
    if (extended) {
        wcscpy(w, unc ? L"\\\\?\\UNC" : L"\\\\?\\");
        at = wcslen(w);
        if (unc) p++;   /* (\\server\share -> \\?\UNC\server\share) */
    }
    if (MultiByteToWideChar(CP_UTF8, 0, p, -1, w + at, (int)(cap - at)) <= 0) w[0] = 0;
    if (extended) {
        /* (under the prefix Windows takes a path as it is: a / is no separator, and a doubled one is an invalid name
           (ERROR_INVALID_NAME), where a short path has both tidied. The game doubles one itself, in its streamed
           voices' "Voice/Resource//Stream/...": in a game folder long enough their files would be "not found" and the
           cutscenes silent. So here every / is a \, and a run of them one) */
        wchar_t *d = w + at;
        for (const wchar_t *q = w + at; *q; q++) {
            const wchar_t c = *q == L'/' ? L'\\' : *q;
            if (c == L'\\' && d > w + at && d[-1] == L'\\') continue;
            *d++ = c;
        }
        *d = 0;
    }
    return w;
}
#define FS_W(p) fs_wide((p), (wchar_t[HOS_FS_PATH + 8]){0}, HOS_FS_PATH + 8)
static void fs_find_data(const WIN32_FIND_DATAW *w, WIN32_FIND_DATAA *a) {
    a->dwFileAttributes = w->dwFileAttributes;
    a->ftCreationTime = w->ftCreationTime, a->ftLastAccessTime = w->ftLastAccessTime, a->ftLastWriteTime = w->ftLastWriteTime;
    a->nFileSizeHigh = w->nFileSizeHigh, a->nFileSizeLow = w->nFileSizeLow;
    a->dwReserved0 = w->dwReserved0, a->dwReserved1 = w->dwReserved1;
    if (WideCharToMultiByte(CP_UTF8, 0, w->cFileName, -1, a->cFileName, (int)sizeof a->cFileName, NULL, NULL) <= 0) a->cFileName[0] = 0;
    if (WideCharToMultiByte(CP_UTF8, 0, w->cAlternateFileName, -1, a->cAlternateFileName, (int)sizeof a->cAlternateFileName, NULL,
                            NULL) <= 0)
        a->cAlternateFileName[0] = 0;
}
static HANDLE fs_CreateFile(const char *p, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD how, DWORD flags, HANDLE t) {
    return CreateFileW(FS_W(p), access, share, sa, how, flags, t);
}
static DWORD fs_GetFileAttributes(const char *p) { return GetFileAttributesW(FS_W(p)); }
static BOOL fs_CreateDirectory(const char *p, LPSECURITY_ATTRIBUTES sa) { return CreateDirectoryW(FS_W(p), sa); }
static BOOL fs_DeleteFile(const char *p) { return DeleteFileW(FS_W(p)); }
static BOOL fs_RemoveDirectory(const char *p) { return RemoveDirectoryW(FS_W(p)); }
static BOOL fs_MoveFileEx(const char *a, const char *b, DWORD flags) { return MoveFileExW(FS_W(a), FS_W(b), flags); }
static HANDLE fs_FindFirstFile(const char *p, WIN32_FIND_DATAA *fd) {
    WIN32_FIND_DATAW w;
    const HANDLE h = FindFirstFileW(FS_W(p), &w);
    if (h != INVALID_HANDLE_VALUE) fs_find_data(&w, fd);
    return h;
}
static BOOL fs_FindNextFile(HANDLE h, WIN32_FIND_DATAA *fd) {
    WIN32_FIND_DATAW w;
    if (!FindNextFileW(h, &w)) return FALSE;
    fs_find_data(&w, fd);
    return TRUE;
}
#define CreateFileA fs_CreateFile
#define GetFileAttributesA fs_GetFileAttributes
#define CreateDirectoryA fs_CreateDirectory
#define DeleteFileA fs_DeleteFile
#define RemoveDirectoryA fs_RemoveDirectory
#define MoveFileExA fs_MoveFileEx
#define FindFirstFileA fs_FindFirstFile
#define FindNextFileA fs_FindNextFile
#endif
#ifndef _WIN32
#include "hos_atomic_file.h"
#include <sys/file.h>
#include <sys/stat.h>
#endif

const char *hos_romfs_dir, *hos_user_dir;
#ifdef WONDER_WITH_ONLINE
#include "wonder_online/online_ui.h"
#define SAVE_UID_WORD(arg, word) (wonder_profile_save_uid()[word])
#else
#define SAVE_UID_WORD(arg, word) G64(ARG(arg) + 8 * (word))
#endif
void hos_system_event_init(uint64_t key, int autoclear);

#define R_PATH_NOT_FOUND 0x202          /* fs::ResultPathNotFound */
#define R_PATH_EXISTS 0x402             /* fs::ResultPathAlreadyExists */
#define R_NOT_MOUNTED 0xCA02            /* fs::ResultInvalidMountName-ish: no such mount */
#define R_TARGET_NOT_FOUND 0x7D402      /* fs::ResultTargetNotFound (save data) */
/* (0xCA01: the out-of-memory code hos_mem.c and hos_svc.c return; by Horizon's numbering it is svc::ResultInvalidSize) */
#define R_OUT_OF_MEMORY 0xCA01          /* svc::ResultOutOfMemory: the guest buffer could not be committed (Windows) */

#define FS_PATH_MAX 0x302                /* (nn::fs paths: 0x300 bytes and the NUL; DirectoryEntry's name is 0x301) */

typedef struct { char name[32]; char root[HOS_FS_PATH]; int writable; } Mount;
static Mount mounts[16];
static int nmounts;
static SRWLOCK mount_lock = SRWLOCK_INIT;

static int mount(const char *name, const char *root, int writable) {   /* 0: the table is full (16 mounts) */
    AcquireSRWLockExclusive(&mount_lock);
    int i;
    for (i = 0; i < nmounts && strcmp(mounts[i].name, name); i++) {}
    if (i == nmounts) {   /* (longshot: a 17th name was written past the table) */
        if (nmounts == 16) {
            ReleaseSRWLockExclusive(&mount_lock);
            hos_log("fs: %s: not mounted (16 mounts already)", name);
            return 0;
        }
        nmounts++;
    }
    snprintf(mounts[i].name, sizeof mounts[i].name, "%s", name);
    snprintf(mounts[i].root, sizeof mounts[i].root, "%s", root);
    mounts[i].writable = writable;
    ReleaseSRWLockExclusive(&mount_lock);
    if (writable) CreateDirectoryA(root, NULL);
    hos_log("fs: mounted %s: -> %s", name, root);
    return 1;
}

int hos_mods_romfs(const char *rel, char *out, size_t cap);   /* mods.c */
int hos_mods_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t), void *arg);

/* (longshot) a guest path below its mount stays below it on the host: no "." or ".." part, no \\ or : (a drive or a
   Windows stream), no control characters; on Windows also no part ending in a dot or a space (Windows drops them) and
   no device name (CON, NUL, COM1, COM\u00b9, "NUL .txt"...) */
static int guest_path_ok(const char *rest) {
#ifdef _WIN32
    static const char *const devices[] = {"CON", "PRN", "AUX", "NUL", "COM", "LPT", "CONIN$", "CONOUT$", "CLOCK$"};
#endif
    for (const char *p = rest; *p;) {
        const char *e = strchr(p, '/');
        const size_t n = e ? (size_t)(e - p) : strlen(p);
        if ((n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return 0;
        for (size_t i = 0; i < n; i++)
            if ((unsigned char)p[i] < 32 || p[i] == '\\' || p[i] == ':') return 0;
#ifdef _WIN32
        if (n && (p[n - 1] == '.' || p[n - 1] == ' ')) return 0;
        for (size_t d = 0; d < sizeof devices / sizeof *devices; d++) {
            const size_t k = strlen(devices[d]);
            if (n < k || _strnicmp(p, devices[d], k)) continue;
            const char *after = p + k;
            if (k == 3 && (!strcmp(devices[d], "COM") || !strcmp(devices[d], "LPT"))) {
                /* (a digit, or a superscript 1, 2 or 3 in UTF-8, the game's code page: Windows takes those too) */
                if (after < p + n && *after >= '0' && *after <= '9') after++;
                else if (after + 1 < p + n && (unsigned char)after[0] == 0xC2 &&
                         ((unsigned char)after[1] == 0xB9 || (unsigned char)after[1] == 0xB2 || (unsigned char)after[1] == 0xB3))
                    after += 2;
                else continue;
            }
            while (after < p + n && *after == ' ') after++;   /* ("NUL .txt" is NUL too) */
            if (after == p + n || *after == '.') return 0;
        }
#endif
        p += n;
        while (*p == '/') p++;
    }
    return 1;
}

/* "mount:/a/b" -> host path (a mod's file instead of the RomFS one, when a mod has it: mods.c). Returns 0 if the mount
   is unknown, or the path leaves it (guest_path_ok). */
static int host_path(const char *guest_mem, char *out, size_t cap, int *writable) {
    /* (longshot) one copy of the path, read once: another guest thread may change guest memory between the check and
       the use */
    char guest[FS_PATH_MAX];
    if ((size_t)snprintf(guest, sizeof guest, "%s", guest_mem) >= sizeof guest) return 0;
    const char *colon = strchr(guest, ':');
    if (!colon) return 0;
    size_t n = (size_t)(colon - guest);
    int ok = 0;
    AcquireSRWLockShared(&mount_lock);
    for (int i = 0; i < nmounts; i++) {
        if (strlen(mounts[i].name) == n && !strncmp(mounts[i].name, guest, n)) {
            const char *rest = colon + 1;
            while (*rest == '/') rest++;
            if (!guest_path_ok(rest)) break;
            if (mounts[i].writable || !hos_mods_romfs(rest, out, cap))
                if ((size_t)snprintf(out, cap, "%s/%s", mounts[i].root, rest) >= cap) break;   /* (cut short: not this path) */
            if (writable) *writable = mounts[i].writable;
            ok = 1;
            break;
        }
    }
    ReleaseSRWLockShared(&mount_lock);
    for (char *p = out; ok && *p; p++) if (*p == '/') *p = '\\';
    return ok;
}

/* For other OS layer parts that open game files themselves (videos): "mount:/a/b" -> host path, 0 if unknown. */
int hos_fs_host_path(const char *guest, char *out, size_t cap) { return host_path(guest, out, cap, NULL); }

/* (longshot) a guest string: "" unless it lies in guest memory and ends within FS_PATH_MAX bytes */
static const char *gstr(uint64_t a) {
    if (!a || a >= (uint64_t)HOS_SPACE_END) return "";
    const uint64_t room = (uint64_t)HOS_SPACE_END - a;
    const char *s = (const char *)GP(a);
    const size_t max = room < FS_PATH_MAX ? (size_t)room : FS_PATH_MAX;
    return strnlen(s, max) < max ? s : "";
}

static void make_dirs(const char *path) {   /* every parent of path */
    char tmp[HOS_FS_PATH];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 3; *p; p++)
        if (*p == '\\') { *p = 0; CreateDirectoryA(tmp, NULL); *p = '\\'; }
}

/* ---- handles: a FileHandle / DirectoryHandle is one pointer-sized value; ours are table indices + 1 ----------- */
typedef struct { char name[HOS_FS_PATH]; int is_dir; uint64_t size; } ExtraEntry;   /* (a listed folder's mod-only entries) */
#ifndef _WIN32
/* A writable save handle edits a private copy. Close publishes a complete file,
   never a partial write. The host can still lose progress not yet closed by the
   game; it cannot replace an earlier save with the half-written copy. */
typedef struct {
    char path[HOS_FS_PATH], temp[HOS_FS_PATH];
    HANDLE original;  /* pin the source inode until publication, even across unlink/recreate */
    int dirty, failed;
} SaveWrite;
#endif
typedef struct {
#ifndef _WIN32
    SaveWrite *save;
#endif
    HosRomfsFile *rom;   /* (a file of a direct-read build's .nup: h is none) */
    uint8_t *morph;      /* (an optional private in-memory replacement for a cosmetic resource) */
    size_t morph_size;
    HANDLE h; int writable; HANDLE find; WIN32_FIND_DATAA fd; int find_done, is_dir; char path[HOS_FS_PATH];
    ExtraEntry *extras; int nextras, extra_pos;
} Handle;
static Handle *handles[4096];
static SRWLOCK handle_lock = SRWLOCK_INIT;

static uint64_t new_handle(Handle *h) {
    AcquireSRWLockExclusive(&handle_lock);
    for (int i = 0; i < 4096; i++)
        if (!handles[i]) { handles[i] = h; ReleaseSRWLockExclusive(&handle_lock); return (uint64_t)i + 1; }
    ReleaseSRWLockExclusive(&handle_lock);
    hos_fatal(NULL, "fs: out of handles");
    return 0;
}
static Handle *get_handle(Ctx *c, uint64_t id) {
    Handle *h = id && id <= 4096 ? handles[id - 1] : NULL;
    if (!h) hos_fatal(c, "fs: bad handle %#llx", (unsigned long long)id);
    return h;
}
static void free_handle(uint64_t id) {
    AcquireSRWLockExclusive(&handle_lock);
    if (id && id <= 4096) handles[id - 1] = NULL;
    ReleaseSRWLockExclusive(&handle_lock);
}

/* (longshot, ported from Hookshot 7d22d4fb, pixl27) Whether the game is writing a file now: one is open for writing and
   was written in the last second. Commit is nothing here, so a save goes straight into its files; every close
   (hos_relaunch.c hos_close_finish) waits up to 3 s for such a write to end before the process exits. The game's threads
   go on meanwhile */
static int writes_open;
static int64_t last_write_ns;
#ifndef _WIN32
static int save_writes_open, save_write_failed;
static SRWLOCK save_replace_lock = SRWLOCK_INIT;

static HANDLE save_write_open(const char *path, HANDLE in, SaveWrite **result) {
    SaveWrite *save = calloc(1, sizeof *save);
    if (!save) return INVALID_HANDLE_VALUE;
    snprintf(save->path, sizeof save->path, "%s", path);
    for (char *p = save->path; *p; ++p) if (*p == '\\') *p = '/';
    struct stat original, current;
    if (fstat(hos_file_fd(in), &original) || !S_ISREG(original.st_mode) ||
        lstat(save->path, &current) || current.st_dev != original.st_dev || current.st_ino != original.st_ino) {
        free(save);
        return INVALID_HANDLE_VALUE;
    }
    /* mkstemp creates it exclusively with mode 0600. Do not reuse a temporary
       file left by an interrupted process or follow a link. Keep it beside the
       destination so the rename works on any filesystem we can save to. */
    if (!hos_af_name(save->temp, sizeof save->temp, save->path, ".hosnew.XXXXXX")) {
        free(save);
        return INVALID_HANDLE_VALUE;
    }
    int fd = mkostemp(save->temp, O_CLOEXEC);
    if (fd < 0) {
        free(save);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = hos_file_from_fd(fd);
    if (h == INVALID_HANDLE_VALUE || !hos_af_copy_handle(in, h)) {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        DeleteFileA(save->temp);
        free(save);
        return INVALID_HANDLE_VALUE;
    }
    save->original = in;
    *result = save;
    return h;
}

static void save_write_close(Handle *fh) {
    SaveWrite *save = fh->save;
    int ok = !save->failed && (!save->dirty || FlushFileBuffers(fh->h));
    ok = CloseHandle(fh->h) && ok;
    if (ok && save->dirty) {
        /* A second writer's close or a guest delete/move must not be undone by
           publishing a copy of the old inode. Serialize our check and rename. */
        const int fd = hos_file_fd(save->original);
        struct stat original, current;
        /* Other game processes lock the same original inode. Closing it releases the lock. */
        ok = flock(fd, LOCK_EX) == 0 && fstat(fd, &original) == 0;
        if (ok) {
            AcquireSRWLockExclusive(&save_replace_lock);
            ok = !lstat(save->path, &current) && current.st_dev == original.st_dev &&
                 current.st_ino == original.st_ino && !chmod(save->temp, current.st_mode & 0777) &&
                 hos_af_move(save->temp, save->path);
            ReleaseSRWLockExclusive(&save_replace_lock);
        }
    }
    CloseHandle(save->original);
    if (!ok || !save->dirty) DeleteFileA(save->temp);
    if (!ok) {
        __atomic_store_n(&save_write_failed, 1, __ATOMIC_RELEASE);
        hos_log("fs: save update not published: %s", fh->path);
    }
    free(save);
    __atomic_sub_fetch(&save_writes_open, 1, __ATOMIC_RELEASE);
}
#endif
static void wrote_now(void) { __atomic_store_n(&last_write_ns, hos_now_ns(), __ATOMIC_RELAXED); }
static int fs_writing(void) {
#ifndef _WIN32
    if (__atomic_load_n(&save_writes_open, __ATOMIC_ACQUIRE)) return 1;
#endif
    return __atomic_load_n(&writes_open, __ATOMIC_RELAXED) > 0 &&
           hos_now_ns() - __atomic_load_n(&last_write_ns, __ATOMIC_RELAXED) < 1000000000LL;
}
void hos_fs_wait_writes_quiet(void) {
    const int64_t t0 = hos_now_ns();
    while (fs_writing() && hos_now_ns() - t0 < 3000000000LL) hos_sleep_ns(10000000);
}
void hos_fs_wait_writes(void) {
    const int64_t t0 = hos_now_ns();
    int waited = 0;
    while (fs_writing() && hos_now_ns() - t0 < 3000000000LL) waited = 1, hos_sleep_ns(10000000);
    if (waited) hos_log("stop: the game was writing a file: waited %.0f ms for it", (double)(hos_now_ns() - t0) / 1e6);
}

/* ---- mounts --------------------------------------------------------------------------------------------------- */
HLE(_ZN2nn2fs22QueryMountRomCacheSizeEPm) { G64(ARG(0)) = 0x10000; RET(0); }
/* (Wonder build) Add-on content: the DLC's RomFS is the folder "dlc" beside "romfs" (HOS_DLC_DIR over it). With it present the
   game is told it owns one add-on, index 1 (Mario Wonder's 010015100B515001: Meetup in Bellabel Park), and MountAddOnContent
   mounts that folder. The SDK's own functions are replaced: they would ask aoc:u, which this port does not serve. */
static const char *dlc_dir(void) {
    static char dir[1024];
    static int done;
    if (!done) {
        done = 1;
        const char *e = getenv("HOS_DLC_DIR");
        if (e && *e) snprintf(dir, sizeof dir, "%s", e);
        else if (hos_romfs_dir) {
            snprintf(dir, sizeof dir, "%s", hos_romfs_dir);
            size_t n = strlen(dir);
            while (n && (dir[n - 1] == '\\' || dir[n - 1] == '/')) dir[--n] = 0;
            while (n && dir[n - 1] != '\\' && dir[n - 1] != '/') n--;
            snprintf(dir + n, sizeof dir - n, "dlc");
        }
        if (dir[0] && hos_romfs_indexed(dir)) {   /* (direct reads: the add-on's index is mounted there) */
            if (hos_romfs_stat(dir, NULL) != 2) dir[0] = 0;
        } else {
            const DWORD a = dir[0] ? GetFileAttributesA(dir) : INVALID_FILE_ATTRIBUTES;
            if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) dir[0] = 0;
        }
        hos_log("aoc: %s", dir[0] ? dir : "no dlc folder beside the romfs: no add-on content");
    }
    return dir[0] ? dir : NULL;
}
HLE(_ZN2nn3aoc17CountAddOnContentEv) { RET(dlc_dir() ? 1 : 0); }
/* ListAddOnContent(int* indices, int offset, int count) -> how many written */
HLE(_ZN2nn3aoc16ListAddOnContentEPiii) {
    const int n = dlc_dir() && (int)ARG(1) == 0 && (int)ARG(2) > 0 ? 1 : 0;
    if (n) G32(ARG(0)) = 1;
    RET(n);
}
HLE(_ZN2nn3aoc21GetAddOnContentBaseIdEv) { RET(0x010015100B515000ull); }
HLE(_ZN2nn3aoc19PrepareAddOnContentEi) { RET(0); }
HLE(_ZN2nn3aoc28CheckAddOnContentMountStatusEv) { RET(0); }
HLE(_ZN2nn3aoc23NotifyMountAddOnContentENS_3ncm6DataIdE) { RET(0); }
HLE(_ZN2nn3aoc25NotifyUnmountAddOnContentENS_3ncm6DataIdE) { RET(0); }
HLE(_ZN2nn3aoc31GetAddOnContentListChangedEventEPNS_2os11SystemEventE) { hos_system_event_init(ARG(0), 1); RET(0); }
HLE(_ZN2nn3aoc37GetAddOnContentListChangedEventLegacyEPNS_2os11SystemEventE) { hos_system_event_init(ARG(0), 1); RET(0); }
HLE(_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi) { G64(ARG(0)) = 0x10000; RET(0); }
/* MountAddOnContent(char const* name, int index, void* cache, size_t size) */
HLE(_ZN2nn2fs17MountAddOnContentEPKciPvm) {
    const char *d = dlc_dir();
    hos_log("aoc: MountAddOnContent(%s, %d)", gstr(ARG(0)), (int)ARG(1));
    RET(d && (int)ARG(1) == 1 && mount(gstr(ARG(0)), d, 0) ? 0 : R_NOT_MOUNTED);
}
HLE(_ZN2nn2fs8MountRomEPKcPvm) {
    if (!hos_romfs_dir) hos_fatal(c, "fs: MountRom but no RomFS folder given (--romfs)");
    RET(mount(gstr(ARG(0)), hos_romfs_dir, 0) ? 0 : R_NOT_MOUNTED);
}
/* (longshot) MountRom(char const* name): the cacheless overload OoT uses (SDK 22). Left to the SDK it opens the
   file-system proxy over IPC and aborts on the empty reply. */
HLE(_ZN2nn2fs8MountRomEPKc) {
    if (!hos_romfs_dir) hos_fatal(c, "fs: MountRom but no RomFS folder given (--romfs)");
    RET(mount(gstr(ARG(0)), hos_romfs_dir, 0) ? 0 : R_NOT_MOUNTED);
}

/* (longshot) the folder the game's saves are mounted from, for the control bridge's saves (host/control.c) */
static char save_root[HOS_FS_PATH];
int hos_fs_save_root(char *out, size_t cap) {
    AcquireSRWLockShared(&mount_lock);
    const int have = save_root[0] != 0;
    if (have) snprintf(out, cap, "%s", save_root);
    ReleaseSRWLockShared(&mount_lock);
    return have;
}

static int user_mount(const char *name, const char *sub) {
    char root[HOS_FS_PATH];
    snprintf(root, sizeof root, "%s\\%s", hos_user_dir, sub);
    make_dirs(root);
    CreateDirectoryA(root, NULL);
    const int ok = mount(name, root, 1);
    if (ok && !strncmp(sub, "save\\", 5)) {
        AcquireSRWLockExclusive(&mount_lock);
        snprintf(save_root, sizeof save_root, "%s", root);
        ReleaseSRWLockExclusive(&mount_lock);
    }
    return ok;
}

/* nn::fs::IsSaveDataExisting(ApplicationId, account::Uid const&) -> bool */
HLE(_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE) {
    char root[HOS_FS_PATH];
    snprintf(root, sizeof root, "%s\\save\\%016llx%016llx", hos_user_dir, (unsigned long long)SAVE_UID_WORD(1, 1),
             (unsigned long long)SAVE_UID_WORD(1, 0));
    RET(GetFileAttributesA(root) != INVALID_FILE_ATTRIBUTES);
}
/* (longshot, Wonder Switch 2) the Uid-only overloads: always "exists", MountSaveData creates the folder.
   Without these the SDK's own code asks fsp-srv and asserts on the emulated empty reply. */
HLE(_ZN2nn2fs18IsSaveDataExistingERKNS_7account3UidE) { RET(1); }
/* nn::fs::EnsureSaveData(Uid const&) -> Result (Wonder's New game): success; MountSaveData makes the folder. The SDK's own
   path asks the account service (CheckUid) and then am::GetApplicationFunctions(), neither of which we serve. */
HLE(_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE) { RET(0); }
HLE(_ZN2nn2fs18IsSaveDataExistingEPbRKNS_7account3UidE) {
    *(uint8_t *)GP(ARG(0)) = 1;
    RET(0);
}
/* MountSaveData(char const*, account::Uid const&) */
HLE(_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE) {
    char sub[64];
    snprintf(sub, sizeof sub, "save\\%016llx%016llx", (unsigned long long)SAVE_UID_WORD(1, 1), (unsigned long long)SAVE_UID_WORD(1, 0));
    RET(user_mount(gstr(ARG(0)), sub) ? 0 : R_NOT_MOUNTED);
}
/* MountSaveDataReadOnly(char const*, ApplicationId, account::Uid const&) */
HLE(_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE) {
    char sub[64];
    snprintf(sub, sizeof sub, "save\\%016llx%016llx", (unsigned long long)SAVE_UID_WORD(2, 1), (unsigned long long)SAVE_UID_WORD(2, 0));
    RET(user_mount(gstr(ARG(0)), sub) ? 0 : R_NOT_MOUNTED);
}
HLE(_ZN2nn2fs21MountTemporaryStorageEPKc) { RET(user_mount(gstr(ARG(0)), "temp") ? 0 : R_NOT_MOUNTED); }
/* MountCacheStorage(char const*, int index) */
HLE(_ZN2nn2fs17MountCacheStorageEPKci) {
    char sub[32];
    snprintf(sub, sizeof sub, "cache\\%d", (int)ARG(1));
    RET(user_mount(gstr(ARG(0)), sub) ? 0 : R_NOT_MOUNTED);
}
/* CreateCacheStorage(int index, long size, long journal) */
HLE(_ZN2nn2fs18CreateCacheStorageEill) {
    char root[HOS_FS_PATH];
    snprintf(root, sizeof root, "%s\\cache\\%d\\", hos_user_dir, (int)ARG(0));
    make_dirs(root);
    RET(0);
}
HLE(_ZN2nn2fs18DeleteCacheStorageEi) { RET(0); }
/* The cache-storage list: report the indices that exist on disk. Handle: one value; info: {s32 index, pad[0x1C]} */
static int cache_list_pos;
HLE(_ZN2nn2fs20OpenCacheStorageListEPNS0_22CacheStorageListHandleE) { G64(ARG(0)) = 1; cache_list_pos = 0; RET(0); }
HLE(_ZN2nn2fs20ReadCacheStorageListEPiPNS0_16CacheStorageInfoENS0_22CacheStorageListHandleEi) {
    int n = 0, max = (int)ARG(3);
    for (; cache_list_pos < 16 && n < max; cache_list_pos++) {
        char root[HOS_FS_PATH];
        snprintf(root, sizeof root, "%s\\cache\\%d", hos_user_dir, cache_list_pos);
        if (GetFileAttributesA(root) != INVALID_FILE_ATTRIBUTES) {
            memset(GP(ARG(1) + 0x20 * n), 0, 0x20);
            G32(ARG(1) + 0x20 * n) = (uint32_t)cache_list_pos;
            n++;
        }
    }
    G32(ARG(0)) = (uint32_t)n;
    RET(0);
}
HLE(_ZN2nn2fs21CloseCacheStorageListENS0_22CacheStorageListHandleE) {}
HLE(_ZN2nn2fs7UnmountEPKc) {
    AcquireSRWLockExclusive(&mount_lock);
    for (int i = 0; i < nmounts; i++)
        if (!strcmp(mounts[i].name, gstr(ARG(0)))) { mounts[i] = mounts[--nmounts]; break; }
    ReleaseSRWLockExclusive(&mount_lock);
}
HLE(_ZN2nn2fs6CommitEPKc) {
#ifndef _WIN32
    if (!strcmp(gstr(ARG(0)), "save") && __atomic_exchange_n(&save_write_failed, 0, __ATOMIC_ACQ_REL)) {
        RET(0x2EE202);
        return;
    }
#endif
    RET(0);
}
HLE(_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE) {}

/* ---- files ---------------------------------------------------------------------------------------------------- */
int hos_blank_cached_icon(const char *guest, const char *host);   /* (totk_icon_cache.c: TOTK's fused weapon icons) */
/* HOS_FS_TRACE=1: every file opened (or not found) is logged */
static int fs_trace(void) {
    static int on = -1;
    if (on < 0) on = env_on("HOS_FS_TRACE");
    return on;
}
/* OpenFile(FileHandle*, char const* path, int mode): mode bit 0 read, bit 1 write, bit 2 append */
HLE(_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci) {
    char path[HOS_FS_PATH];
    int writable = 0;
    const char *g = gstr(ARG(1));
    void hos_wonder_scene_open(const char *p);   /* (nn_vi.c: Wonder's houses hold the frame cap at 60) */
    hos_wonder_scene_open(g);
    /* (mkw-recomp 16bc3bc: the host's file calls block, so the virtual core goes to another thread meanwhile, as
       Horizon would run another while this one waits for the file system. OoT's ARes loaders held it up to 250 ms.)
       (longshot) From before host_path: the first open of a button-prompt file builds it there (prompts.c,
       ~300 ms on Linux), and other threads that open it meanwhile wait in there for the build; with the core held
       through that, threads waiting for the core would run without one */
    const int away = hos_vcore_away();
    if (!host_path(g, path, sizeof path, &writable)) {
        if (away) hos_vcore_back();
        hos_log("fs: OpenFile(%s): unknown mount", g);
        RET(R_PATH_NOT_FOUND);
        return;
    }
    int want_write = (ARG(2) & 6) != 0;
    if (want_write && !writable) { if (away) hos_vcore_back(); RET(R_PATH_NOT_FOUND); return; }
    /* (mkw-recomp) HOS_NO_MOVIES=1: MKW's WebM movies (cup openings, billboards, emblems) are not found, and the
       game goes on without them (decoded by nn_video.c otherwise) */
    if (!want_write && env_on("HOS_NO_MOVIES")) {
        const size_t n = strlen(g);
        if (n > 5 && !_stricmp(g + n - 5, ".webm")) {
            static int logged;
            if (!logged++) hos_log("fs: OpenFile(%s): movies are left out (HOS_NO_MOVIES)", g);
            if (away) hos_vcore_back();
            RET(R_PATH_NOT_FOUND);
            return;
        }
    }
    { int hos_ultrawide_redirect(const char *guest, char *out, size_t cap);   /* (totk_ultrawide_ui.c: the HUD) */
      char alt[HOS_FS_PATH];
      if (!want_write && hos_ultrawide_redirect(g, alt, sizeof alt)) snprintf(path, sizeof path, "%s", alt); }
    if (!want_write && hos_blank_cached_icon(g, path)) { if (away) hos_vcore_back(); RET(R_PATH_NOT_FOUND); return; }
    int from_overlay = 0;
    {   /* HOS_FS_OVERLAY=<folder> (a test): a file of the game's data found there is read in place of the game's own */
        /* (read once: every OpenFile asked the environment; one atomic pointer, "" until read, so a thread sees the
           value or reads it itself) */
        static const char *overlay = "";
        const char *ov = __atomic_load_n(&overlay, __ATOMIC_RELAXED);
        if (ov && !*ov) {
            ov = getenv("HOS_FS_OVERLAY");
            /* (set but empty: no overlay. This changed: before, an empty one (only Linux can set it; Windows'
               _putenv("HOS_FS_OVERLAY=") unsets it) made alt "/<path>", each file looked up at the filesystem root) */
            if (ov && !*ov) ov = NULL;
            __atomic_store_n(&overlay, ov, __ATOMIC_RELAXED);
        }
        const char *rel = !want_write && ov ? strstr(g, ":/") : NULL;
        if (rel) {
            char alt[HOS_FS_PATH];
            snprintf(alt, sizeof alt, "%s/%s", ov, rel + 2);
            if (GetFileAttributesA(alt) != INVALID_FILE_ATTRIBUTES) {
                from_overlay = 1;
                hos_log("fs: OpenFile(%s): from the overlay", g);
                snprintf(path, sizeof path, "%s", alt);
            }
        }
    }
    const int indexed = !want_write && hos_romfs_indexed(path);
    HosRomfsFile *rom = indexed ? hos_romfs_open(path) : NULL;
    HANDLE h = indexed ? INVALID_HANDLE_VALUE
                       : CreateFileA(path, GENERIC_READ | (want_write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
#ifndef _WIN32
    SaveWrite *save = NULL;
#ifndef __PROSPERO__
    if (h != INVALID_HANDLE_VALUE && want_write && !strncmp(g, "save:/", 6)) {
        __atomic_add_fetch(&save_writes_open, 1, __ATOMIC_RELEASE);
        HANDLE temp = save_write_open(path, h, &save);
        if (!save) CloseHandle(h);
        h = temp;
        if (!save) __atomic_sub_fetch(&save_writes_open, 1, __ATOMIC_RELEASE);
    }
#else
    (void)save_write_open;
#endif
#endif
    uint8_t *morph = NULL;
    size_t morph_size = 0;
    if (!from_overlay && !want_write && !strcmp(g, WONDER_MORPH_PATH)) {
        LARGE_INTEGER file_size = {0};
        const uint64_t n = rom ? hos_romfs_file_size(rom) :
            h != INVALID_HANDLE_VALUE && GetFileSizeEx(h, &file_size) && file_size.QuadPart > 0
            ? (uint64_t)file_size.QuadPart : 0;
        uint8_t *compressed = n && n <= WONDER_MORPH_INPUT_LIMIT ? malloc((size_t)n) : NULL;
        if (compressed) {
            OVERLAPPED ov = {0};
            DWORD got = 0;
            if (rom ? hos_romfs_file_read(rom, 0, compressed, n) == (int64_t)n :
                    ReadFile(h, compressed, (DWORD)n, &got, &ov) && got == n)
                morph = hos_wonder_morph_frame(g, compressed, (size_t)n, &morph_size);
            free(compressed);
        }
        if (morph) hos_log("wonder: Hoppycat morph uses custom Yoshi body colours");
    }
    if (away) hos_vcore_back();
    if (h == INVALID_HANDLE_VALUE && !rom) {
        if (hos_trace || fs_trace()) hos_log("fs: OpenFile(%s): not found", g);
        RET(R_PATH_NOT_FOUND);
        return;
    }
    Handle *fh = (Handle *)calloc(1, sizeof *fh);
    fh->h = h;
    fh->rom = rom;
    fh->morph = morph;
    fh->morph_size = morph_size;
    fh->writable = want_write;
#ifndef _WIN32
    fh->save = save;
#endif
    if (want_write) __atomic_add_fetch(&writes_open, 1, __ATOMIC_RELAXED);
    snprintf(fh->path, sizeof fh->path, "%s", g);
    G64(ARG(0)) = new_handle(fh);
    if (hos_trace || fs_trace()) hos_log("fs: OpenFile(%s)", g);
    RET(0);
}

/* (oom: set to 1 when the buffer could not be committed, and nothing is read) */
static uint64_t read_at(Ctx *c, uint64_t id, int64_t off, uint64_t buf, uint64_t size, int *oom) {
    Handle *fh = get_handle(c, id);
    uint64_t done = 0;
    if (!hos_guest_range(buf, size)) return 0;   /* (longshot: the file's bytes go into guest memory only) */
    static int64_t delay_ns = -1, delay_after_ns;   /* HOS_FS_DELAY_MS=<ms>[,<after s>] (experiment): slower reads */
    if (delay_ns < 0) {
        const char *e = getenv("HOS_FS_DELAY_MS");
        delay_ns = e ? (int64_t)(atof(e) * 1e6) : 0;
        const char *a = e ? strchr(e, ',') : NULL;
        delay_after_ns = hos_now_ns() + (a ? (int64_t)(atof(a + 1) * 1e9) : 0);
    }
    if (delay_ns && hos_now_ns() >= delay_after_ns) {
        if (fs_trace()) hos_log("fs: read %s at %lld, %llu bytes", fh->path, (long long)off, (unsigned long long)size);
        hos_sleep_ns(delay_ns);
    }
    const int away = hos_vcore_away();   /* (as OpenFile: no core held through the read) */
    /* (the kernel's ReadFile does not fault pages in: a heap page nothing touched yet (hos_mem.c, committed on touch) is
       committed for it first, or the read fails with ERROR_NOACCESS. Refused (the commit limit, logged with the out-of-memory
       notice): nothing is read, and the caller reports an error rather than a short read) */
    if (size && !hos_commit(buf, size)) {
        if (away) hos_vcore_back();
        *oom = 1;
        return 0;
    }
    if (fh->morph) {
        if (off >= 0 && (uint64_t)off < fh->morph_size) {
            const size_t available = fh->morph_size - (size_t)off;
            done = size < available ? size : available;
            if (done) memcpy(GP(buf), fh->morph + off, (size_t)done);
        }
    } else if (fh->rom) {   /* (a positional read from the .nup, or from its decoded copy: no lock) */
        const int64_t got = off < 0 ? 0 : hos_romfs_file_read(fh->rom, (uint64_t)off, GP(buf), size);
        if (got < 0) hos_log("fs: read %s at %lld: the .nup could not be read", fh->path, (long long)off);
        done = got > 0 ? (uint64_t)got : 0;
    } else while (done < size) {
        OVERLAPPED ov = {0};
        int64_t o = off + (int64_t)done;
        ov.Offset = (DWORD)o;
        ov.OffsetHigh = (DWORD)(o >> 32);
        DWORD chunk = (DWORD)(size - done > 0x40000000 ? 0x40000000 : size - done), got = 0;
        if (!ReadFile(fh->h, GP(buf + done), chunk, &got, &ov) || !got) break;
        done += got;
    }
    if (away) hos_vcore_back();
    HOS_WRITTEN(GP(buf), (size_t)done);   /* (into guest memory: the GPU may read it) */
    {   /* HOS_FS_WATCH=<lo hex>:<hi hex> (debugging): reads into that guest range, with the file */
        static int on = -1;
        static unsigned long long wlo, whi;
        if (on < 0) on = getenv("HOS_FS_WATCH") && sscanf(getenv("HOS_FS_WATCH"), "%llx:%llx", &wlo, &whi) == 2;
        if (on && buf < whi && buf + done > wlo)
            hos_log("fs: read into watched memory: %s at %lld, %llu bytes to %#llx", fh->path, (long long)off,
                    (unsigned long long)done, (unsigned long long)buf);
    }
    return done;
}

/* ReadFile(FileHandle, long offset, void* buf, unsigned long size) -> Result (must read it all) */
HLE(_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm) {
    int oom = 0;
    uint64_t n = read_at(c, ARG(0), (int64_t)ARG(1), ARG(2), ARG(3), &oom);
    RET(oom ? R_OUT_OF_MEMORY : n == ARG(3) ? 0 : 0x2EE202);   /* fs::ResultOutOfRange */
}
/* ReadFile(unsigned long* read, FileHandle, long offset, void* buf, unsigned long size[, ReadOption const&]) */
HLE(_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm) {
    int oom = 0;
    G64(ARG(0)) = read_at(c, ARG(1), (int64_t)ARG(2), ARG(3), ARG(4), &oom);
    RET(oom ? R_OUT_OF_MEMORY : 0);
}
HLE(_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvmRKNS0_10ReadOptionE) {
    int oom = 0;
    G64(ARG(0)) = read_at(c, ARG(1), (int64_t)ARG(2), ARG(3), ARG(4), &oom);
    RET(oom ? R_OUT_OF_MEMORY : 0);
}
/* GetFileSize(long*, FileHandle) */
HLE(_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE) {
    LARGE_INTEGER sz = {0};   /* (longshot: a folder's handle has no size: 0, not the host stack's bytes) */
    const Handle *sized = get_handle(c, ARG(1));
    if (sized->morph) sz.QuadPart = (LONGLONG)sized->morph_size;
    else if (sized->rom) sz.QuadPart = (LONGLONG)hos_romfs_file_size(sized->rom);
    else GetFileSizeEx(sized->h, &sz);
    G64(ARG(0)) = (uint64_t)sz.QuadPart;
    RET(0);
}
/* WriteFile(FileHandle, long offset, void const* buf, unsigned long size, WriteOption const&) */
HLE(_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE) {
    Handle *fh = get_handle(c, ARG(0));
    OVERLAPPED ov = {0};
    ov.Offset = (DWORD)ARG(1);
    ov.OffsetHigh = (DWORD)(ARG(1) >> 32);
    DWORD put = 0;
    /* (longshot) from guest memory only, and the whole size: a DWORD cut wrote less than asked and said so */
    if (ARG(3) <= 0xFFFFFFFFu && hos_guest_range(ARG(2), ARG(3))) {
        if (ARG(3) && !hos_commit(ARG(2), ARG(3))) {   /* (as the read: refused, an error, not a short write) */
#ifndef _WIN32
            if (fh->save) fh->save->failed = 1;
#endif
            RET(R_OUT_OF_MEMORY);
            return;
        }
        wrote_now();
        WriteFile(fh->h, GP(ARG(2)), (DWORD)ARG(3), &put, &ov);
        wrote_now();
    }
#ifndef _WIN32
    if (fh->save) {
        fh->save->dirty |= ARG(3) != 0;
        fh->save->failed |= put != ARG(3);
    }
#endif
    RET(put == ARG(3) ? 0 : 0x2EE202);
}
HLE(_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl) {
    Handle *fh = get_handle(c, ARG(0));
    LARGE_INTEGER sz;
    sz.QuadPart = (LONGLONG)ARG(1);
    wrote_now();
    const int ok = SetFilePointerEx(fh->h, sz, NULL, FILE_BEGIN) && SetEndOfFile(fh->h);
#ifndef _WIN32
    if (fh->save) {
        fh->save->dirty = 1;
        fh->save->failed |= !ok;
    }
#endif
    RET(ok ? 0 : 0x2EE202);
}
HLE(_ZN2nn2fs9FlushFileENS0_10FileHandleE) {
    Handle *fh = get_handle(c, ARG(0));
    const int ok = fh->rom ? 1 : FlushFileBuffers(fh->h);
#ifndef _WIN32
    if (fh->save) fh->save->failed |= !ok;
#endif
    RET(ok ? 0 : 0x2EE202);
}
HLE(_ZN2nn2fs9CloseFileENS0_10FileHandleE) {
    Handle *fh = get_handle(c, ARG(0));
#ifndef _WIN32
    if (fh->save) {
        const int away = hos_vcore_away();
        save_write_close(fh);
        if (away) hos_vcore_back();
    } else
#endif
    if (fh->rom) hos_romfs_file_close(fh->rom);
    else CloseHandle(fh->h);
    if (fh->writable) __atomic_sub_fetch(&writes_open, 1, __ATOMIC_RELAXED);
    free_handle(ARG(0));
    free(fh->morph);
    free(fh);
}

/* CreateFile(char const*, long size) */
HLE(_ZN2nn2fs10CreateFileEPKcl) {
    char path[HOS_FS_PATH];
    int writable = 0;
    if (!host_path(gstr(ARG(0)), path, sizeof path, &writable) || !writable) { RET(R_PATH_NOT_FOUND); return; }
    make_dirs(path);
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { RET(GetLastError() == ERROR_FILE_EXISTS ? R_PATH_EXISTS : R_PATH_NOT_FOUND); return; }
    LARGE_INTEGER sz;
    sz.QuadPart = (LONGLONG)ARG(1);
    SetFilePointerEx(h, sz, NULL, FILE_BEGIN);
    SetEndOfFile(h);
    CloseHandle(h);
    RET(0);
}
HLE(_ZN2nn2fs10DeleteFileEPKc) {
    char path[HOS_FS_PATH];
    int writable = 0;
    if (!host_path(gstr(ARG(0)), path, sizeof path, &writable) || !writable) { RET(R_PATH_NOT_FOUND); return; }
#ifndef _WIN32
    AcquireSRWLockExclusive(&save_replace_lock);
#endif
    const int ok = DeleteFileA(path);
#ifndef _WIN32
    ReleaseSRWLockExclusive(&save_replace_lock);
#endif
    RET(ok ? 0 : R_PATH_NOT_FOUND);
}
HLE(_ZN2nn2fs15CreateDirectoryEPKc) {
    char path[HOS_FS_PATH];
    int writable = 0;
    if (!host_path(gstr(ARG(0)), path, sizeof path, &writable) || !writable) { RET(R_PATH_NOT_FOUND); return; }
    make_dirs(path);
    RET(CreateDirectoryA(path, NULL) ? 0 : GetLastError() == ERROR_ALREADY_EXISTS ? R_PATH_EXISTS : R_PATH_NOT_FOUND);
}
static void delete_tree(const char *dir) {
    char pat[HOS_FS_PATH];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char sub[HOS_FS_PATH];
            snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
            /* (longshot) a link (a symbolic link, a junction) goes itself: never what it points to */
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { if (!DeleteFileA(sub)) RemoveDirectoryA(sub); }
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) delete_tree(sub);
            else DeleteFileA(sub);
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryA(dir);
}
HLE(_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc) {
    char path[HOS_FS_PATH];
    int writable = 0;
    if (!host_path(gstr(ARG(0)), path, sizeof path, &writable) || !writable) { RET(R_PATH_NOT_FOUND); return; }
    /* (longshot) the folder named itself a link: the link goes, never what it points to (as for the links inside) */
#ifndef _WIN32
    AcquireSRWLockExclusive(&save_replace_lock);
#endif
    const DWORD at = GetFileAttributesA(path);
    if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (!DeleteFileA(path)) RemoveDirectoryA(path);
    } else {
        delete_tree(path);
    }
#ifndef _WIN32
    ReleaseSRWLockExclusive(&save_replace_lock);
#endif
    RET(0);
}
HLE(_ZN2nn2fs10RenameFileEPKcS2_) {
    char a[HOS_FS_PATH], b[HOS_FS_PATH];
    int w1 = 0, w2 = 0;
    if (!host_path(gstr(ARG(0)), a, sizeof a, &w1) || !host_path(gstr(ARG(1)), b, sizeof b, &w2) || !w1 || !w2) { RET(R_PATH_NOT_FOUND); return; }
#ifndef _WIN32
    AcquireSRWLockExclusive(&save_replace_lock);
#endif
    const int ok = MoveFileExA(a, b, MOVEFILE_REPLACE_EXISTING);
#ifndef _WIN32
    ReleaseSRWLockExclusive(&save_replace_lock);
#endif
    RET(ok ? 0 : R_PATH_NOT_FOUND);
}
/* a RomFS folder that only mods have: rom:/x -> some mod entry lies under x */
static void count_extra(void *arg, const char *name, int is_dir, uint64_t size) { (void)name, (void)is_dir, (void)size; ++*(int *)arg; }
static const char *rom_rel(const char *guest) {   /* the path inside the RomFS mount, or NULL */
    const char *colon = strchr(guest, ':');
    if (!colon || !hos_romfs_dir) return NULL;
    char root[HOS_FS_PATH];
    if (!host_path(guest, root, sizeof root, NULL)) return NULL;
    AcquireSRWLockShared(&mount_lock);
    int rom = 0;
    for (int i = 0; i < nmounts; i++)
        if (strlen(mounts[i].name) == (size_t)(colon - guest) && !strncmp(mounts[i].name, guest, (size_t)(colon - guest)))
            rom = !mounts[i].writable && !strcmp(mounts[i].root, hos_romfs_dir);
    ReleaseSRWLockShared(&mount_lock);
    if (!rom) return NULL;
    const char *rest = colon + 1;
    while (*rest == '/') rest++;
    return rest;
}
static int is_mod_dir(const char *guest) {
    const char *rel = rom_rel(guest);
    int n = 0;
    if (rel) hos_mods_dir_extras(rel, "<", count_extra, &n);   /* ("<": no such folder: every entry counts) */
    return n > 0;
}

/* GetEntryType(DirectoryEntryType*, char const*): 0 directory, 1 file */
HLE(_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc) {
    char path[HOS_FS_PATH];
    if (!host_path(gstr(ARG(1)), path, sizeof path, NULL)) { RET(R_PATH_NOT_FOUND); return; }
    hos_blank_cached_icon(gstr(ARG(1)), path);
    DWORD at;
    if (hos_romfs_indexed(path)) {
        const int kind = hos_romfs_stat(path, NULL);
        at = kind == 1 ? FILE_ATTRIBUTE_NORMAL : kind == 2 ? FILE_ATTRIBUTE_DIRECTORY : INVALID_FILE_ATTRIBUTES;
    } else at = GetFileAttributesA(path);
    if (at == INVALID_FILE_ATTRIBUTES && is_mod_dir(gstr(ARG(1)))) at = FILE_ATTRIBUTE_DIRECTORY;   /* (only in mods) */
    if (fs_trace())
        hos_log("fs: GetEntryType(%s): %s", gstr(ARG(1)), at == INVALID_FILE_ATTRIBUTES ? "not found"
                : (at & FILE_ATTRIBUTE_DIRECTORY) ? "directory" : "file");
    if (at == INVALID_FILE_ATTRIBUTES) { RET(R_PATH_NOT_FOUND); return; }
    G32(ARG(0)) = (at & FILE_ATTRIBUTE_DIRECTORY) ? 0 : 1;
    RET(0);
}

/* ---- directories: DirectoryEntry = { char name[0x301]; pad[3]; s8 type at 0x304 (0 directory, 1 file); pad[3]; s64 size at 0x308 } ---- */
static void add_extra(void *arg, const char *name, int is_dir, uint64_t size) {
    Handle *dh = (Handle *)arg;
    if (!(dh->nextras & 15)) dh->extras = (ExtraEntry *)realloc(dh->extras, sizeof *dh->extras * (size_t)(dh->nextras + 16));
    ExtraEntry *e = &dh->extras[dh->nextras++];
    snprintf(e->name, sizeof e->name, "%s", name);
    e->is_dir = is_dir, e->size = size;
}
HLE(_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci) {
    char path[HOS_FS_PATH], pat[HOS_FS_PATH];
    if (!host_path(gstr(ARG(1)), path, sizeof path, NULL)) { RET(R_PATH_NOT_FOUND); return; }
    snprintf(pat, sizeof pat, "%s\\*", path);
    Handle *dh = (Handle *)calloc(1, sizeof *dh);
    dh->is_dir = (int)ARG(2);   /* mode: 1 directories, 2 files, 3 both */
    int listed = -1;
    if (hos_romfs_indexed(path)) {   /* (direct reads: the folder's entries from the index, kept as the mods' are) */
        dh->find = INVALID_HANDLE_VALUE;
        listed = hos_romfs_list(path, add_extra, dh);
        dh->find_done = 1;
    } else {
        snprintf(dh->path, sizeof dh->path, "%s", pat);   /* (for GetDirectoryEntryCount) */
        dh->find = FindFirstFileA(pat, &dh->fd);
        if (dh->find == INVALID_HANDLE_VALUE) dh->find_done = 1;
        else listed = 0;
    }
    if (rom_rel(gstr(ARG(1)))) hos_mods_dir_extras(rom_rel(gstr(ARG(1))), path, add_extra, dh);
    if (fs_trace())
        hos_log("fs: OpenDirectory(%s, mode %d)%s, %d entries from mods", gstr(ARG(1)), (int)ARG(2),
                listed < 0 ? ": not found" : "", dh->nextras);
    if (listed < 0 && !dh->nextras) { free(dh->extras); free(dh); RET(R_PATH_NOT_FOUND); return; }
    G64(ARG(0)) = new_handle(dh);
    RET(0);
}
/* (longshot) A directory's listing is read, counted and closed under one lock: a CloseDirectory on another guest thread freed
   the handle (and its find handle) while a ReadDirectory or GetDirectoryEntryCount still walked it */
static SRWLOCK dir_lock = SRWLOCK_INIT;
/* ReadDirectory(long* count, DirectoryEntry* entries, DirectoryHandle, long max) */
HLE(_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl) {
    AcquireSRWLockExclusive(&dir_lock);
    Handle *dh = get_handle(c, ARG(2));
    int64_t n = 0, max = (int64_t)ARG(3);
    while (n < max && !dh->find_done) {
        WIN32_FIND_DATAA *fd = &dh->fd;
        int isdir = (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int want = (isdir && (dh->is_dir & 1)) || (!isdir && (dh->is_dir & 2));
        if (strcmp(fd->cFileName, ".") && strcmp(fd->cFileName, "..") && want) {
            uint64_t e = ARG(1) + 0x310 * n;
            memset(GP(e), 0, 0x310);
            snprintf((char *)GP(e), 0x301, "%s", fd->cFileName);
            *(uint8_t *)GP(e + 0x304) = isdir ? 0 : 1;
            G64(e + 0x308) = ((uint64_t)fd->nFileSizeHigh << 32) | fd->nFileSizeLow;
            n++;
        }
        if (!FindNextFileA(dh->find, &dh->fd)) dh->find_done = 1;
    }
    while (n < max && dh->find_done && dh->extra_pos < dh->nextras) {   /* then the mods' own entries */
        const ExtraEntry *x = &dh->extras[dh->extra_pos++];
        if (!((x->is_dir && (dh->is_dir & 1)) || (!x->is_dir && (dh->is_dir & 2)))) continue;
        uint64_t e = ARG(1) + 0x310 * n;
        memset(GP(e), 0, 0x310);
        snprintf((char *)GP(e), 0x301, "%s", x->name);
        *(uint8_t *)GP(e + 0x304) = x->is_dir ? 0 : 1;
        G64(e + 0x308) = x->size;
        n++;
    }
    ReleaseSRWLockExclusive(&dir_lock);
    G64(ARG(0)) = (uint64_t)n;
    RET(0);
}
/* (longshot) GetDirectoryEntryCount(long* count, DirectoryHandle): every entry the open mode lists, read or not */
HLE(_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE) {
    AcquireSRWLockExclusive(&dir_lock);
    Handle *dh = get_handle(c, ARG(1));
    int64_t n = 0;
    WIN32_FIND_DATAA fd;
    HANDLE f = dh->path[0] ? FindFirstFileA(dh->path, &fd) : INVALID_HANDLE_VALUE;
    if (f != INVALID_HANDLE_VALUE) {
        do {
            int isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..") &&
                ((isdir && (dh->is_dir & 1)) || (!isdir && (dh->is_dir & 2))))
                n++;
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    for (int i = 0; i < dh->nextras; i++)
        n += (dh->extras[i].is_dir && (dh->is_dir & 1)) || (!dh->extras[i].is_dir && (dh->is_dir & 2));
    ReleaseSRWLockExclusive(&dir_lock);
    G64(ARG(0)) = (uint64_t)n;
    RET(0);
}
HLE(_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE) {
    AcquireSRWLockExclusive(&dir_lock);
    Handle *dh = get_handle(c, ARG(0));
    if (dh->find != INVALID_HANDLE_VALUE) FindClose(dh->find);
    free_handle(ARG(0));
    ReleaseSRWLockExclusive(&dir_lock);
    free(dh->extras);
    free(dh);
}
