/* Make a private virtual RomFS copy with the selected Yoshi morph colours. */
#include "options_path.h"
#include "wonder_palette.h"
#include <zstd.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static void wonder_palette_read(int out[4]) {
    static const char *const keys[4] = {
        "yoshi_colour_green", "yoshi_colour_red", "yoshi_colour_yellow", "yoshi_colour_blue"
    };
    const char *path = hos_options_file();
    if (!path || !*path) return;
#ifdef _WIN32
    wchar_t wide[1024];
    FILE *in = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 1024)
        ? _wfopen(wide, L"r") : NULL;
#else
    FILE *in = fopen(path, "r");
#endif
    if (!in) return;
    char line[256];
    while (fgets(line, sizeof line, in)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        for (unsigned v = 0; v < 4; ++v) {
            if (strcmp(line, keys[v])) continue;
            const char *p = eq + 1 + (eq[1] == '#');
            unsigned x = 0;
            unsigned n = 0;
            for (; n < 6 && p[n]; ++n) {
                const char ch = p[n];
                const int d = ch >= '0' && ch <= '9' ? ch - '0' :
                              ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 :
                              ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
                if (d < 0) break;
                x = (x << 4) | (unsigned)d;
            }
            out[v] = n == 6 && (!p[n] || p[n] == '\r' || p[n] == '\n') ? (int)x : -1;
        }
    }
    fclose(in);
}

/* A cached effect picks up colour changes the next time the game loads the asset. */
uint8_t *hos_wonder_morph_frame(const char *guest, const void *compressed, size_t n, size_t *result_size) {
    if (strcmp(guest, WONDER_MORPH_PATH)) return NULL;
    int rgb[4] = {-1,-1,-1,-1};
    wonder_palette_read(rgb);
    if (rgb[0] < 0 && rgb[1] < 0 && rgb[2] < 0 && rgb[3] < 0) return NULL;
    if (ZSTD_getFrameContentSize(compressed, n) != WONDER_MORPH_SIZE) return NULL;
    uint8_t *raw = malloc(WONDER_MORPH_SIZE);
    if (!raw) return NULL;
    const size_t size = ZSTD_decompress(raw, WONDER_MORPH_SIZE, compressed, n);
    uint8_t *replacement = NULL;
    if (size == WONDER_MORPH_SIZE && wonder_morph_apply(raw, size, rgb)) {
        const size_t cap = ZSTD_compressBound(size);
        replacement = malloc(cap);
        if (replacement) {
            const size_t packed = ZSTD_compress(replacement, cap, raw, size, 3);
            if (ZSTD_isError(packed)) { free(replacement); replacement = NULL; }
            else *result_size = packed;
        }
    }
    free(raw);
    return replacement;
}
