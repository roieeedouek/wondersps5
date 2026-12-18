// Procedural, non-emissive adhesive strip on stock gameplay albedos. No shipped game artwork.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace wonder_bandage {
inline int surface(uint64_t hash, uint32_t w, uint32_t h) {
    if (w != 512 || h != 512) return -1;
    constexpr uint64_t nabbit = 0xde5d71c17e95fae7ULL;  // PlayerTotten(.Anm)'s regular body albedo
    // PlayerYoshi and PlayerYoshiAnm choose separate face albedos with the same cheek atlas.
    constexpr uint64_t faces[][2] = {
        {0xae7daf85f6163479ULL, 0x963af612ab87caafULL},
        {0xe5122d717a8afd58ULL, 0x74b7bcffa4fd9c55ULL},
        {0x1aeb9d89300bebe3ULL, 0xb4a5616f10ffa46dULL},
        {0x4a3ecfafb7f7c96cULL, 0x04e2fa0e90171e52ULL},
    };
    if (hash == nabbit) return 0;
    for (int i = 0; i < 4; ++i)
        if (hash == faces[i][0] || hash == faces[i][1]) return i + 1;
    return -1;
}

// Positions measured on the normal gameplay models.
struct Placement { float u, v, width, height, angle; };
// Front, outer side and back of Nabbit's ears occupy one continuous strip
// in the body atlas. Both ears sample this same island (one wraps at U-1).
inline constexpr Placement kNabbitEarWrap{0.184f, 0.826f, 0.202f, 0.028f, -0.065f};
inline constexpr Placement kYoshiCheeks[] = {
    {0.111f, 0.603f, 0.075f, 0.024f,  0.22f},
    {0.110f, 0.367f, 0.075f, 0.024f, -0.22f},
};

inline void strip(uint8_t* rgba, uint32_t w, uint32_t rows, uint32_t h, uint32_t first, Placement p) {
    const float cx = p.u * w, cy = p.v * h, a = p.width * w * 0.5f, b = p.height * h * 0.5f;
    const float c = std::cos(p.angle), s = std::sin(p.angle);
    const float radius = std::max(0.4f, b * 0.62f);
    const float rx = std::abs(c) * a + std::abs(s) * b + 1, ry = std::abs(s) * a + std::abs(c) * b + 1;
    const int lx = std::max(0, int(cx-rx)), ux = std::min(int(w), int(std::ceil(cx+rx)));
    const int ly = std::max(int(first), int(cy-ry)), uy = std::min(int(first+rows), int(std::ceil(cy+ry)));
    for (int y = ly; y < uy; ++y) for (int x = lx; x < ux; ++x) {
        const float dx=x+0.5f-cx, dy=y+0.5f-cy;
        const float tx=std::abs(c*dx+s*dy), ty=std::abs(-s*dx+c*dy);
        const float qx=tx-a+radius, qy=ty-b+radius;
        const float sd=std::hypot(std::max(qx,0.0f),std::max(qy,0.0f)) + std::min(std::max(qx,qy),0.0f)-radius;
        const float alpha=std::clamp(0.55f-sd,0.0f,1.0f);
        if (!alpha) continue;
        uint8_t* dst=rgba+4*(uint64_t(y-first)*w+x);
        // A darker stitched outline, a muted peach strip, and a pale fabric pad.
        const bool edging=sd > -std::max(0.6f,b*0.18f);
        const bool pad=!edging && tx<a*0.30f && ty<b*0.68f;
        const int r=edging ? 139 : pad ? 223 : 196;
        const int g=edging ? 88 : pad ? 184 : 141;
        const int z=edging ? 63 : pad ? 145 : 104;
        dst[0]=(uint8_t)(dst[0]+alpha*(r-dst[0])+0.5f);
        dst[1]=(uint8_t)(dst[1]+alpha*(g-dst[1])+0.5f);
        dst[2]=(uint8_t)(dst[2]+alpha*(z-dst[2])+0.5f);
    }
}
inline void apply(uint8_t* rgba, uint32_t w, uint32_t rows, uint32_t h, uint32_t first, int skin) {
    if (!w || !h || !rows || skin < 0 || skin > 4) return;
    if (skin == 0) {
        strip(rgba, w, rows, h, first, kNabbitEarWrap);
        return;
    }
    for (const Placement p : kYoshiCheeks) strip(rgba, w, rows, h, first, p);
}

}
