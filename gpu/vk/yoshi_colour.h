// (Wonder) Custom Yoshi colours: which texels of a Yoshi texture are the body's colour, and what they become. Plain
// arithmetic on decoded RGBA8 (sRGB bytes as stored), no Vulkan, so tests/test_wonder_yoshi_colour.py runs it as the game does.
// vk_texture.cpp finds the textures (yoshi_textures.h) and calls recolour() on their texels at upload; the game's files and
// memory are never changed.
//
// Only the body colour is taken, by hue (and for Red by saturation: the saddle and mouth are a purer red than the body). The
// belly, eyes, shoes, saddle and spikes have other hues. Yellow's one clash is the shoe soles, yellow on every Yoshi: a
// warmer yellow on the models and boards (by hue), a paler one on the standee art (standee_soles), and on the one rendered
// portrait, which shades both alike, two outlines (portrait_sole).
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace yoshi_colour {

constexpr int kVariants = 4;   // Green, Red, Yellow, Light blue: the game's own order
enum Kind : uint8_t {
    Skin,       // a Yoshi model's colour texture: flat colours, with the nostrils
    Board,      // the board of a standee placed in a course: flat colours, other things drawn on it too
    Standee,    // the standee pictures of the menus, shop and inventory
    Portrait,   // the character select's rendered portrait
    Icon,       // icons without shoes: HUD heads, the egg-shaped markers, the unknown-standee silhouettes
    Glow,       // the shop's glowing silhouette: pale tints of the colour
    Emblem,     // the egg symbol on flags and character blocks: pure colours
    Face,       // a model's face texture: Skin, and the blush
    Plain,      // a standee picture with no soles in it (the Goomba and spiked ball poses)
};
/// Each variant's own body colour (the model texture's): what the menu shows as the default, and what shading is measured from
constexpr uint32_t kDefault[kVariants] = {0x32ad00, 0xd24934, 0xcdba05, 0x3499d0};

// ---- the player's colours: set by the menu (gpu/vk/menu/yoshi.cpp), read by the texture uploads. By Yoshi, not by player ----
constexpr uint32_t kSet = 0x1000000;   // (over 0xRRGGBB: a colour of the player's own; 0: the game's)
inline std::atomic<uint32_t> g_custom[kVariants];
inline std::atomic<uint32_t> g_serial{0};   // (counts the changes: a texture uploaded before one is uploaded again)
/// rgb 0xRRGGBB, or -1 for the game's own colour
inline void set_custom(int variant, int rgb) {
    if (variant < 0 || variant >= kVariants) return;
    const uint32_t v = rgb < 0 ? 0 : kSet | ((uint32_t)rgb & 0xffffff);
    if (g_custom[variant].exchange(v) != v) g_serial.fetch_add(1);
}
inline int custom(int variant) {
    const uint32_t v = g_custom[variant].load();
    return v ? (int)(v & 0xffffff) : -1;
}

struct Hsv { float h, s, v; };   // h in degrees [0, 360)
inline Hsv to_hsv(int r, int g, int b) {
    const int hi = std::max({r, g, b}), lo = std::min({r, g, b}), d = hi - lo;
    Hsv out{0, hi ? (float)d / hi : 0, hi / 255.0f};
    if (d) {
        float h = hi == r ? (float)(g - b) / d : hi == g ? 2 + (float)(b - r) / d : 4 + (float)(r - g) / d;
        out.h = h < 0 ? h * 60 + 360 : h * 60;
    }
    return out;
}
inline uint32_t to_rgb(Hsv c) {
    const float h = (c.h - 360 * (int)(c.h / 360)) / 60, f = h - (int)h;
    const float v = c.v * 255, p = v * (1 - c.s), q = v * (1 - c.s * f), t = v * (1 - c.s * (1 - f));
    float r, g, b;
    switch ((int)h) {
    case 0: r = v, g = t, b = p; break;
    case 1: r = q, g = v, b = p; break;
    case 2: r = p, g = v, b = t; break;
    case 3: r = p, g = q, b = v; break;
    case 4: r = t, g = p, b = v; break;
    default: r = v, g = p, b = q; break;
    }
    return (uint32_t)(r + 0.5f) << 16 | (uint32_t)(g + 0.5f) << 8 | (uint32_t)(b + 0.5f);
}

/// 0 below a, 1 above b, a line between
inline float ramp(float x, float a, float b) { return x <= a ? 0 : x >= b ? 1 : (x - a) / (b - a); }
/// 1 inside [lo, hi] degrees, fading out over `soft` on each side
inline float band(float h, float lo, float hi, float soft) { return ramp(h, lo - soft, lo) * (1 - ramp(h, hi, hi + soft)); }

/// How much of a texel is the variant's body colour, 0..1
inline float weight(int variant, Kind kind, Hsv c) {
    const bool skin = kind == Skin || kind == Face;
    // (greys, whites and the near-black outlines are no one's colour)
    float w = (kind == Glow ? ramp(c.s, 0.03f, 0.08f) : ramp(c.s, 0.18f, 0.36f)) * ramp(c.v, 0.16f, 0.30f);
    if (w <= 0) return 0;
    switch (variant) {
    case 0: return w * band(c.h, 68, 160, 8);
    case 1: {
        const float h = c.h >= 180 ? c.h - 360 : c.h;   // (red sits on the wheel's seam)
        float red = band(h, -12, 12, 4);
        // (the saddle, mouth and tongue are saturated all the way; the emblems are pure colours themselves)
        if (kind != Emblem) red *= 1 - ramp(c.s, 0.89f, 0.95f);
        // (the Goomba some poses show is a dull brown, a little to the orange side of the body)
        if ((kind == Standee || kind == Plain || kind == Board) && c.s < 0.62f && c.v < 0.78f) red *= 1 - ramp(h, 7, 10);
        // (the nostrils on the model's skin: a dull brown shade of the body)
        if (skin && c.s < 0.62f && c.v < 0.56f) red = std::max(red, band(h, 0, 28, 4));
        return w * red;
    }
    case 2:
        // (the model's soles are a warmer yellow, 48 degrees, than the body's 54)
        if (skin || kind == Board) return w * band(c.h, 52.6f, 68, 1.2f);
        return w * band(c.h, kind == Icon || kind == Glow || kind == Emblem ? 36.0f : 39.0f, 66, 4);
    default:
        // (the eyes' navy starts past 215; the model's skin has no eyes, and its nostrils are a bluer shade)
        return w * band(c.h, 180, skin ? 236.0f : 213.0f, 5);
    }
}

/// Yellow's standee pictures: the soles, a paler yellow than the body, taken out of `mask`. Only patches of it (3 x 3 and
/// more) are soles: the soft line between body and white passes through the same colour
inline void standee_soles(const uint8_t* rgba, int w, int h, std::vector<uint8_t>& mask) {
    const int n = w * h;
    std::vector<uint8_t> pale(n), sole(n, 0);
    for (int i = 0; i < n; i++) {
        const uint8_t* p = rgba + 4 * i;
        const Hsv c = to_hsv(p[0], p[1], p[2]);
        pale[i] = p[3] > 128 && c.h >= 44 && c.h <= 56 && c.s >= 0.72f && c.s <= 0.885f && c.v >= 0.88f;
    }
    for (int y = 1; y + 1 < h; y++)
        for (int x = 1; x + 1 < w; x++) {
            bool all = true;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) all = all && pale[(y + dy) * w + x + dx];
            sole[y * w + x] = all;
        }
    // (out to the sole's edge and its soft rim: up to 3 texels, through anything that is not plainly the body)
    std::vector<int> grown;
    for (int pass = 0; pass < 3; pass++) {
        grown.clear();
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const int i = y * w + x;
                if (sole[i] || !mask[i]) continue;
                const uint8_t* p = rgba + 4 * i;
                if (!pale[i] && to_hsv(p[0], p[1], p[2]).s > 0.9f) continue;
                if ((x && sole[i - 1]) || (x + 1 < w && sole[i + 1]) || (y && sole[i - w]) || (y + 1 < h && sole[i + w]))
                    grown.push_back(i);
            }
        for (int i : grown) sole[i] = 1;
    }
    for (int i = 0; i < n; i++)
        if (sole[i]) mask[i] = 0;
}

/// The character select portrait's two soles, in thousandths of the picture: x, y pairs round each (no shoe colour or body
/// inside but the soles' own yellow)
inline bool portrait_sole(float x, float y) {
    static constexpr float poly[2][16] = {
        {240, 697, 293, 693, 330, 780, 357, 833, 430, 853, 423, 883, 317, 880, 247, 757},
        {763, 697, 767, 757, 697, 873, 570, 880, 540, 833, 590, 833, 677, 840, 733, 767},
    };
    for (const auto& p : poly) {
        bool in = false;
        for (int i = 0, j = 7; i < 8; j = i++)
            if ((p[2 * i + 1] > y) != (p[2 * j + 1] > y) &&
                x < (p[2 * j] - p[2 * i]) * (y - p[2 * i + 1]) / (p[2 * j + 1] - p[2 * i + 1]) + p[2 * i])
                in = !in;
        if (in) return true;
    }
    return false;
}

/// The face's blush: a gradient from the body colour to the spikes' orange. A texel on that line keeps its place on it, the
/// body end moved to the new colour
inline bool blush(uint8_t* p, uint32_t own, uint32_t rgb) {
    const int a[3] = {(int)(own >> 16), (int)(own >> 8 & 255), (int)(own & 255)}, orange[3] = {245, 106, 0};
    float dot = 0, len = 0, off = 0;
    for (int k = 0; k < 3; k++) dot += (float)(p[k] - a[k]) * (orange[k] - a[k]), len += (float)(orange[k] - a[k]) * (orange[k] - a[k]);
    const float t = dot / len;
    if (t <= 0.04f || t >= 0.96f) return false;
    for (int k = 0; k < 3; k++) {
        const float d = p[k] - (a[k] + t * (orange[k] - a[k]));
        off += d * d;
    }
    if (off > 18 * 18) return false;
    for (int k = 0; k < 3; k++)
        p[k] = (uint8_t)std::clamp((int)(p[k] + (1 - t) * ((int)(rgb >> (16 - 8 * k) & 255) - a[k]) + 0.5f), 0, 255);
    return true;
}

/// One channel (saturation or value) moved so the variant's own level lands on the target's, 0 staying put: the texture's
/// shading stays in order. Towards a lower level it is a plain scale (the pictures are brighter and purer than the model's
/// skin the levels are measured from: their texels above it must darken too, or black comes out light). Towards a higher
/// one, what is above the own level keeps its place below 1
inline float remap(float x, float from, float to) {
    if (to <= from || x <= from || from > 0.99f) return std::min(1.0f, x * to / from);
    return to + (x - from) * (1 - to) / (1 - from);
}

/// The texels of a w x h RGBA8 image recoloured to `rgb` (0xRRGGBB). Alpha is untouched; so is every texel that is not the
/// variant's body colour
inline void recolour(uint8_t* rgba, int w, int h, int variant, Kind kind, uint32_t rgb) {
    if (variant < 0 || variant >= kVariants || w <= 0 || h <= 0) return;
    const int n = w * h;
    std::vector<uint8_t> mask(n);
    for (int i = 0; i < n; i++) {
        const uint8_t* p = rgba + 4 * i;
        mask[i] = (uint8_t)(weight(variant, kind, to_hsv(p[0], p[1], p[2])) * 255 + 0.5f);
    }
    if (variant == 2 && kind == Standee) standee_soles(rgba, w, h, mask);
    if (variant == 2 && kind == Portrait)
        for (int i = 0; i < n; i++)
            if (portrait_sole((i % w + 0.5f) * 1000 / w, (i / w + 0.5f) * 1000 / h)) mask[i] = 0;
    const uint32_t own = kDefault[variant];
    const Hsv from = to_hsv(own >> 16, own >> 8 & 255, own & 255), to = to_hsv(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255);
    for (int i = 0; i < n; i++) {
        uint8_t* p = rgba + 4 * i;
        if (kind == Face && blush(p, own, rgb)) continue;
        if (!mask[i]) continue;
        const Hsv c = to_hsv(p[0], p[1], p[2]);
        const uint32_t out = to_rgb({to.h, remap(c.s, from.s, to.s), remap(c.v, from.v, to.v)});
        const int m = mask[i];
        for (int k = 0; k < 3; k++) p[k] = (uint8_t)((p[k] * (255 - m) + (int)(out >> (16 - 8 * k) & 255) * m + 127) / 255);
    }
}

} // namespace yoshi_colour
