/* (longshot v4.0.0, host/romfs.h, GPL-3.0-or-later; changed for Wondershot) A folder of the game's files that is not on
   disk: the player's .nup through the builder's index (romfs_index.h), mounted where the folder would be.

   A direct-read game folder has no romfs/ or dlc/. hos_main.c mounts wondershot_romfs.idx at <game>/romfs and
   wondershot_dlc.idx at <game>/dlc, and every place that reads the game's files keeps building the same host paths. It
   asks hos_romfs_indexed(path) first and, when it is, reads through the calls below. Nothing is mounted in an extracted,
   Copy or Link game folder, so those read their folders as before.

   Names: the index exactly as the game spells it; on Windows also in any case, as a folder there is found.
   Every call may come from any thread: a mount never changes, and a file is read at an offset. A file the .nup keeps as
   a zstd frame is decoded at its open, one copy for every open of it, kept a while after (256 MB of closed ones at most);
   its first bytes alone (hos_romfs_head) come from its frame's first blocks. */
#ifndef HOS_ROMFS_H
#define HOS_ROMFS_H
#include <stddef.h>
#include <stdint.h>

/* The longest path the RomFS code takes, its 0 included (the game's longest is far shorter) */
#define HOS_ROMFS_PATH 1024
/* c's letter folded to lower case, ASCII only: how a RomFS path matches in any case (Windows' file names fold so) */
static inline int hos_romfs_fold(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* the index at index_path mounted at the host folder root (once each, at the start, before any thread reads). 1 on
   success; 0 with why (romfs_index_open's) */
int hos_romfs_mount(const char *root, const char *index_path, char *why, size_t cap);
/* every mount closed (tests) */
void hos_romfs_unmount_all(void);

/* whether path is a mounted folder or lies in one ('/' and '\\' alike) */
int hos_romfs_indexed(const char *path);

/* 1 a file (*size its size, when size is given), 2 a folder, 0 neither (and for a path in no mount) */
int hos_romfs_stat(const char *path, uint64_t *size);

/* path's name under its mount as the index spells it, in any case: 1 with it in rel; 0 when there is none */
int hos_romfs_spelling(const char *path, char *rel, size_t cap);

/* a folder's entries, each once: fn(arg, name, is_dir, size); their count, or -1 when path is no folder of a mount */
typedef void (*HosRomfsVisit)(void *arg, const char *name, int is_dir, uint64_t size);
int hos_romfs_list(const char *path, HosRomfsVisit fn, void *arg);

/* a whole file: malloc'd (one byte more, for a caller's 0), *n its size; NULL when there is none, or it is larger than
   limit, or it cannot be read */
uint8_t *hos_romfs_read(const char *path, size_t *n, size_t limit);

/* the first n bytes (fewer when it is shorter): how many; -1 when there is no such file or it could not be read. *size
   the file's size */
int64_t hos_romfs_head(const char *path, void *buf, size_t n, uint64_t *size);

/* a file open for reads at offsets: NULL when there is none */
typedef struct HosRomfsFile HosRomfsFile;
HosRomfsFile *hos_romfs_open(const char *path);
uint64_t hos_romfs_file_size(const HosRomfsFile *f);
/* up to n bytes from off: how many (0 past the end), -1 on a read error */
int64_t hos_romfs_file_read(HosRomfsFile *f, uint64_t off, void *buf, uint64_t n);
void hos_romfs_file_close(HosRomfsFile *f);

/* the bytes of zstd-stored files decoded in memory now, open or kept */
uint64_t hos_romfs_decoded_bytes(void);
#endif
