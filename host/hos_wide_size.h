/* The widescreen picture's size, worked out the same way by host/hos_main.c (hos_wide_out, at the start) and by the Insert
   menu's Output and Render resolution rows (gpu/vk/vk_menu.cpp, the sizes they show): the Output resolution's height kept, the
   width at the screen's ratio (whole multiples of 8 pixels), then at most hos_wide_max_px() pixels with the shape kept.
   Header only, C and C++. */
#ifndef HOS_WIDE_SIZE_H
#define HOS_WIDE_SIZE_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The host and the menu accept the same custom output shapes and pixel budget. */
static inline int hos_output_size_valid(uint32_t w, uint32_t h) {
    return w >= 640 && h >= 360 && (uint64_t)w * h <= 5120ULL * 2880 &&
           (uint64_t)w * 4 >= (uint64_t)h * 5 && (uint64_t)w * 9 <= (uint64_t)h * 48;
}

/* The Output resolution when none is chosen (no output_res= line in the options file, no HOS_OUTPUT_RES): the game's docked
   picture, 2560 x 1440 (its display size at the full graphics scale: host/nn_applet.c hos_output_parse), or the main screen's
   own size where that has fewer pixels (a Steam Deck's 1280 x 800, a 1080p monitor), so the game draws no more than the screen
   shows. That size keeps the screen's shape, on purpose: 2560 x 1080 (21:9) or 2256 x 1504 (3:2) starts at its own size,
   pixel for pixel, a picture of the monitor's shape (hos_output_own_shape), the shape the Aspect ratio row's default gives a
   16:9 size too; 1280 x 800 and 1920 x 1200 did so before. A screen not known (0 x 0), or of no size the game takes, gets
   2560 x 1440 too. host/nn_applet.c at boot and the Insert menu's first start (gpu/vk/vk_menu.cpp menu_init) take it alike,
   so the run and the menu agree with no restart. */
static inline void hos_output_default(uint32_t sw, uint32_t sh, uint32_t *w, uint32_t *h) {
    *w = 2560, *h = 1440;
    sw &= ~7u, sh &= ~7u;
    if ((uint64_t)sw * sh < 2560ULL * 1440 && hos_output_size_valid(sw, sh)) *w = sw, *h = sh;
}

/* An output size of a shape of its own: more than 1 % off 16:9 (16:10, 4:3, 21:9, 32:9...), as the Insert menu's Aspect ratio
   row offers them. The picture takes that shape (its cameras and HUD as at the monitor's shape), over HOS_ASPECT and the
   Aspect ratio's ultrawide=, which then only shape a 16:9 output. The same 1 % as host/hos_main.c's screen ratio. */
static inline int hos_output_own_shape(uint32_t w, uint32_t h) {
    if (!w || !h) return 0;
    const double r = (double)w / (double)h, game = 16.0 / 9.0;
    return r > game * 1.01 || r < game * 0.99;
}

/* 21:9 display modes include 2560x1080, 3440x1440 and 3840x1600. */
static inline int hos_output_is_21_9(uint32_t w, uint32_t h) {
    return h && (uint64_t)w * 100 >= (uint64_t)h * 230 && (uint64_t)w * 100 <= (uint64_t)h * 245;
}

static inline int hos_wonder_native_aspect(uint32_t w, uint32_t h) {
    if (!h) return 0;
    const double ratio = (double)w / h;
    return hos_output_is_21_9(w, h) || fabs(ratio / (32.0 / 9.0) - 1.0) < 0.02 ||
           fabs(ratio / (4.0 / 3.0) - 1.0) < 0.02;
}

/* The screen's ratio as the picture takes it: 5:4 to 48:9. */
static inline double hos_wide_clamp(double want) {
    const double surround = 48.0 / 9.0;
    /* Accept the rounded value commonly used for HOS_ASPECT. */
    return want >= surround - 0.0001 ? surround : want < 5.0 / 4.0 ? 5.0 / 4.0 : want;
}

/* The most pixels a widescreen picture takes: 5120 x 2160's (a 21:9 screen at the 4K output, native; 7680 x 1440, 48:9 at
   1440, has as many). The game's render targets come from a pool scaled with the picture's pixels (host/nn_applet.c
   hos_rt_pool_size): 915 MB for that, from the game's 305 MB for 2560 x 1440. It was 3840 x 2160's: a 32:9 screen at the 4K
   output made a 7680 x 2160 picture whose pool at the output's size ran out as Kokiri Forest loaded (a null pointer, issue
   1031), and a pool for that whole picture, 1.4 GB, failed the game's own reservation at boot. HOS_WIDE_MAX_PX=<pixels>
   overrides it (3840 x 2160's, 8294400, as before). */
static inline double hos_wide_max_px(void) {
    const char *e = getenv("HOS_WIDE_MAX_PX");
    const double v = e ? atof(e) : 0.0;
    return v >= 640.0 * 360.0 ? v : 5120.0 * 2160.0;
}

/* (longshot) The Aspect ratio row (ultrawide=) as the game starts with it: 1 the monitor's shape, 0 the game's 16:9. saved: the
   options file's value, -1 without the line (the default: the monitor's shape); version: its options_version, 0 without one.
   A file from before version 6 wrote ultrawide=0, the 16:9 that was the default then, whether chosen or not: on a screen
   narrower than 16:9 (16:10, the Steam Deck's 1280x800, 4:3), where 16:9 only adds bars above and below the picture, that
   moves to the monitor's shape. An ultrawide keeps its 16:9 (a choice there as often as not), and a file from version 6 on
   keeps whichever it says. "Narrower" as host/hos_main.c takes it: more than 1% under 16:9, and wider than tall.
   host/hos_main.c starts the game with it; the Insert menu's row follows what the host started with (gpu/vk/vk_menu.cpp
   menu_init) */
static inline int hos_aspect_on(int saved, int version, int screen_w, int screen_h) {
    if (saved < 0) return 1;
    if (saved == 0 && version < 6 && screen_w > screen_h && screen_h > 0 &&
        (double)screen_w / screen_h < 16.0 / 9.0 * 0.99)
        return 1;
    return saved != 0;
}

/* The picture for an output height at ratio r (hos_wide_clamp's): *w x *h */
static inline void hos_wide_size(unsigned out_h, double r, double max_px, unsigned *w, unsigned *h) {
    unsigned oh = out_h, ow = (unsigned)(oh * r / 8 + 0.5) * 8;
    if ((double)ow * oh > max_px) {   /* (the shape kept) */
        /* At 48:9, 24 rows keep both dimensions aligned to 8 without changing the ratio. */
        const unsigned aligned_height = r == 48.0 / 9.0 ? 24 : 8;
        oh = (unsigned)(sqrt(max_px / r) / aligned_height) * aligned_height;
        ow = (unsigned)(oh * r / 8) * 8;
    }
    *w = ow, *h = oh;
}

/* Wonder's startup render pool is sized for a 4K framebuffer. */
static inline void hos_wonder_wide_fit(unsigned *w, unsigned *h) {
    if ((uint64_t)*w * *h > 3840ULL * 2160)
        hos_wide_size(*h, (double)*w / *h, 3840.0 * 2160.0, w, h);
}

/* Besides the cameras' aspect float, Wonder's game logic holds its 16:9 view of 27.5556 x 15.5 units as
   constants of their own (the camera's view rectangle, what counts as on screen, where players are held
   inside it): widened by the same factor as the picture, or everything in the sides is treated as off screen
   and appears late (Wondershot #44). Offsets in the main module's image; each is changed only when it still
   holds the build's own value. A screen no wider than 16:9 keeps them. Returns how many were widened. */
static inline float hos_wonder_view_factor(float ratio) {
    const float factor = ratio / (16.0f / 9.0f);
    return factor > 1.01f ? factor : 1.0f;
}

/* From the view widths of `was` (16:9: the shipped ones) to those of `ratio`: Window mode changes shape while
   the game runs. Returns how many changed. */
static inline int hos_wonder_rewiden_view(uint8_t *image, size_t size, float was, float ratio) {
    static const struct { size_t offset; uint32_t original; } sites[] = {
        {0x2c72098, 0x41dc71c9},   /* 27.5556, the view's width */
        {0x2c720f4, 0xc15c71c9},   /* -13.7778, its left edge from the middle */
        {0x2c72234, 0x415c71c9},   /* 13.7778, its right edge */
        {0x3aa0568, 0x41dc71c9},   /* the default view size, {27.5556, 15.5} twice */
        {0x3aa0570, 0x41dc71c9},
    };
    const float from = hos_wonder_view_factor(was), factor = hos_wonder_view_factor(ratio);
    int widened = 0;
    if (factor == from) return 0;
    for (size_t i = 0; i < sizeof sites / sizeof *sites; i++) {
        uint32_t found;
        float value;
        if (size < sites[i].offset + sizeof found) continue;
        memcpy(&found, image + sites[i].offset, sizeof found);
        memcpy(&value, &sites[i].original, sizeof value);
        const float held = value * from;
        if (memcmp(&found, &held, sizeof found)) continue;
        value *= factor;
        memcpy(image + sites[i].offset, &value, sizeof value);
        widened++;
    }
    return widened;
}

static inline int hos_wonder_widen_view(uint8_t *image, size_t size, float ratio) {
    return hos_wonder_rewiden_view(image, size, 16.0f / 9.0f, ratio);
}

/* Wonder must resolve a docked PC framebuffer even for a 16:9 selection. A
   monitor-shaped aspect choice widens that selection; explicit non-16:9 sizes
   keep their own shape. Keep the startup render-pool limit in both cases. */
static inline void hos_wonder_output_size(unsigned *w, unsigned *h, int follow_monitor,
                                          unsigned screen_w, unsigned screen_h) {
    if (!hos_output_own_shape(*w, *h) && follow_monitor &&
        hos_wonder_native_aspect(screen_w, screen_h))
        hos_wide_size(*h, (double)screen_w / screen_h, 3840.0 * 2160.0, w, h);
    hos_wonder_wide_fit(w, h);
}

/* Window mode grows the short field-of-view axis without changing the long one. */
enum { HOS_WONDER_WINDOW_ASPECT = 2 };
static inline float hos_wonder_vertical_span(unsigned w, unsigned h) {
    if (!w || (uint64_t)w * 9 >= (uint64_t)h * 16) return 1.0f;
    return (16.0f / 9.0f) * ((float)h / w);
}

#endif
