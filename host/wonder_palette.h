/* Switch 2 Wonder: these material RGB controls are separate from the spike and glow textures. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#define WONDER_MORPH_PATH "content:/Effect/WonderTransformHoppinYoshi.Nin_Ounce_NVN2.esetb.byml.zs"
#define WONDER_MORPH_SIZE 848660u
#define WONDER_MORPH_INPUT_LIMIT (512u * 1024u)
uint8_t *hos_wonder_morph_frame(const char *guest, const void *compressed, size_t n, size_t *result_size);

static inline float wonder_morph_linear(unsigned char v) {
    const float c = (float)v / 255.0f;
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static inline unsigned wonder_morph_apply(void *data, size_t n, const int rgb[4]) {
    if (!data || n != WONDER_MORPH_SIZE) return 0;
    const unsigned char magic[] = {0x59,0x42,5,0,16,0,0,0,48,0,0,0,232,242,12,0};
    if (memcmp(data, magic, sizeof magic)) return 0;
    unsigned char *p = data;
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * UINT64_C(1099511628211);
    if (h != UINT64_C(0x48cd2c75b3eaa5fc)) return 0;
    /* Green uses the first material colour slot. Red, Yellow and Blue use the second;
       the unused Green slot remains stock black. Only Red is visually confirmed. */
    static const size_t offsets[4] = {0x131e8, 0x1e2f8, 0x293f8, 0x80f8};
    static const float energy[4] = {.615f, .623f, .648f, .631f};
    unsigned changed = 0;
    for (unsigned v = 0; v < 4; ++v) {
        if (rgb[v] < 0 || (unsigned)rgb[v] > 0xffffffu) continue;
        const unsigned c = (unsigned)rgb[v];
        const float tint[3] = {
            energy[v] * wonder_morph_linear(c >> 16),
            energy[v] * wonder_morph_linear((c >> 8) & 255u),
            energy[v] * wonder_morph_linear(c & 255u)
        };
        memcpy(p + offsets[v], tint, sizeof tint);
        changed |= 1u << v;
    }
    return changed;
}
