/* PS5: host/hos_sdl.h on the console instead of SDL. The window is the console's one display (VK_KHR_display, as
   PS5_VulkanTemplate's titles make it: skills/ps5-homebrew/references/vulkan-on-radv.md), the controller is the
   DualSense of the user who started the title (scePad, host/ps5/platform.c), and the sound is the system user's main
   port (sceAudioOut, 48 kHz stereo 16-bit). Everything that reads these (host/posix/display_sdl.c, host/pad_sdl.c,
   win32_posix.c's waveOut) is the Linux build's, unchanged. No keyboard, mouse or microphone on the console here.

   HOS_PS5_DISPLAY=<width>x<height>: the display mode (3840x2160, 2560x1440 or 1920x1080; default 1920x1080, the size
   the renderer's default output 2048x1152 is closest to). The 59.94 Hz mode of that size is taken: the game paces to
   60. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hos.h"
#include "../hos_sdl.h"
#include "platform.h"

PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);   /* (RADV, linked in) */

int hos_sdl_load(void) { return 3; }   /* (SDL3's numbering for everything below) */
int hos_sdl_init(uint32_t subsystems) {
    static int pads;
    if ((subsystems & HOS_SDL_GAMEPAD) && !pads) pads = 1, pad_open();
    return 1;
}
void hos_sdl_hint(const char *name, const char *value) { (void)name, (void)value; }
const char *hos_sdl_error(void) { return "not on the console"; }
void hos_sdl_identity(const char *name, const char *app_id) { (void)name, (void)app_id; }

/* ---- the display ---- */
static int mode_w = 1920, mode_h = 1080, mode_mhz = 59940;
static void mode_wanted(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("HOS_PS5_DISPLAY");
    int w = 0, h = 0;
    if (e && sscanf(e, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
        mode_w = w, mode_h = h;
        return;
    }
    /* (none asked for: the menu's Output resolution when it is one of the console's display sizes, so 2560x1440 chosen
       there is shown on a 2560x1440 mode at the next start and not scaled down to 1920x1080; else 1920x1080) */
    const char *hos_options_file(void);
    FILE *f = fopen(hos_options_file(), "r");
    if (!f) return;
    char line[80];
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "output_res=%dx%d", &w, &h) == 2 &&
            ((w == 1920 && h == 1080) || (w == 2560 && h == 1440) || (w == 3840 && h == 2160)))
            mode_w = w, mode_h = h;
    fclose(f);
}
static int window_token;
void *hos_sdl_window(const char *title, int width, int height) {
    (void)title, (void)width, (void)height;
    mode_wanted();
    return &window_token;
}
void hos_sdl_fullscreen(void *window, int on) { (void)window, (void)on; }
int hos_sdl_monitor_list(void *window, struct MkwVkMonitor *out, uint32_t *tokens, int cap) {
    (void)window, (void)out, (void)tokens, (void)cap;
    return 0;
}
uint32_t hos_sdl_window_display(void *window) { (void)window; return UINT32_MAX; }
int hos_sdl_fullscreen_target(void *window, int on, uint32_t token) { (void)window, (void)on, (void)token; return 1; }
int hos_sdl_is_fullscreen(void *window) { (void)window; return 1; }
void hos_sdl_relative_mouse(void *window, int on) { (void)window, (void)on; }
int hos_sdl_desktop_size(int *width, int *height) {
    mode_wanted();
    *width = mode_w, *height = mode_h;
    return 1;
}
int hos_sdl_refresh_mhz(void *window) { (void)window; return mode_mhz; }
void hos_sdl_pixel_size(void *window, int *width, int *height) { (void)window; *width = mode_w, *height = mode_h; }
void hos_sdl_window_size(void *window, int *width, int *height) { (void)window; *width = mode_w, *height = mode_h; }
void hos_sdl_icon(void *window, const char *bmp, const char *png) { (void)window, (void)bmp, (void)png; }

/* The plane surface of the display mode of the wanted size, 59.94 Hz where the display offers it (the modes come
   largest first, each size's fastest first) */
int hos_sdl_vulkan_surface(void *window, void *instance_p, void *surface_out) {
    (void)window;
    mode_wanted();
    VkInstance instance = (VkInstance)instance_p;
#define GET(name) PFN_##name name = (PFN_##name)vk_icdGetInstanceProcAddr(instance, #name)
    GET(vkEnumeratePhysicalDevices);
    GET(vkGetPhysicalDeviceDisplayPropertiesKHR);
    GET(vkGetDisplayModePropertiesKHR);
    GET(vkCreateDisplayPlaneSurfaceKHR);
#undef GET
    if (!vkEnumeratePhysicalDevices || !vkGetPhysicalDeviceDisplayPropertiesKHR || !vkGetDisplayModePropertiesKHR ||
        !vkCreateDisplayPlaneSurfaceKHR) {
        hos_log("ps5: the instance has no VK_KHR_display");
        return 0;
    }
    uint32_t n = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    if (vkEnumeratePhysicalDevices(instance, &n, &gpu) < 0 || !n) return 0;
    VkDisplayPropertiesKHR display;
    n = 1;
    if (vkGetPhysicalDeviceDisplayPropertiesKHR(gpu, &n, &display) < 0 || !n) {
        hos_log("ps5: no display");
        return 0;
    }
    VkDisplayModePropertiesKHR modes[16];
    n = 16;
    if (vkGetDisplayModePropertiesKHR(gpu, display.display, &n, modes) < 0 || !n) return 0;
    int pick = -1;
    for (uint32_t i = 0; i < n; i++) {
        const VkDisplayModeParametersKHR *p = &modes[i].parameters;
        hos_log("ps5: display mode %ux%u at %u mHz", p->visibleRegion.width, p->visibleRegion.height, p->refreshRate);
        if ((int)p->visibleRegion.width != mode_w || (int)p->visibleRegion.height != mode_h) continue;
        /* (HOS_PS5_HZ=120: that size's 119.88 Hz mode where the screen has one, for made frames past 60 a second) */
        const int fast = getenv("HOS_PS5_HZ") && atoi(getenv("HOS_PS5_HZ")) > 61;
        const int is_fast = p->refreshRate >= 61000, has_fast = pick >= 0 && modes[pick].parameters.refreshRate >= 61000;
        if (pick < 0 || (fast ? is_fast && !has_fast : !is_fast && has_fast)) pick = (int)i;
    }
    if (pick < 0) {
        hos_log("ps5: no %dx%d mode: the largest instead", mode_w, mode_h);
        pick = 0;
    }
    const VkDisplayModeParametersKHR *p = &modes[pick].parameters;
    mode_w = (int)p->visibleRegion.width, mode_h = (int)p->visibleRegion.height, mode_mhz = (int)p->refreshRate;
    VkDisplaySurfaceCreateInfoKHR ci = {VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR};
    ci.displayMode = modes[pick].displayMode;
    ci.planeIndex = 0;
    ci.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    ci.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
    ci.globalAlpha = 1.0f;
    ci.imageExtent = p->visibleRegion;
    const VkResult r = vkCreateDisplayPlaneSurfaceKHR(instance, &ci, NULL, (VkSurfaceKHR *)surface_out);
    hos_log("ps5: display %dx%d at %d mHz: surface %d", mode_w, mode_h, mode_mhz, (int)r);
    return r == VK_SUCCESS;
}

/* ---- the display's vblank: the guest's vsync event and the frame pacing follow it (host/nn_vi.c) ----
   RADV's VideoOut WSI (wsi_common_videoout.c) opens the display when the swapchain is made and keeps its handle to
   itself; its present wait is signalled at the present, not at the flip, and its flips are queued for a vblank without
   holding the presenter. Left to a 60.000 Hz timer the game's frames drifted against the 59.94 Hz scan-out and landed
   on the vblank edge with the timer's jitter: ~6% of frames missed their vblank (one shown twice, the next skipped).
   The handle is found by asking each small one for its flip status (only the WSI's is open in the process); the
   ticker then waits on the real vblank. HOS_PS5_VBLANK=0: the timer, as before. */
int sceVideoOutGetFlipStatus(int32_t handle, uint64_t status[16]);
int sceVideoOutWaitVblank(int32_t handle);
int sceVideoOutOpen(int32_t user, int32_t bus, int32_t index, const void *parameter);
static volatile int vblank_handle = -1;
int hos_ps5_display_mhz(void) { return mode_mhz; }
static int find_video_handle(void) {
    static int off = -1, logged;
    static int64_t next_try;
    /* (off unless HOS_PS5_VBLANK=1: on CFI-1216A FW 13.60 the WSI's handle answered 0x8029000b to every call from here, and
       a second open 0x80290009) */
    if (off < 0) off = !(getenv("HOS_PS5_VBLANK") && atoi(getenv("HOS_PS5_VBLANK")) == 1);
    if (off) return -1;
    if (vblank_handle >= 0) return vblank_handle;
    const int64_t now = hos_now_ns();
    if (now < next_try) return -1;
    next_try = now + 1000000000LL;   /* (the swapchain not made yet: again in a second) */
    /* (the WSI's own: videoout_output's +0xb set once it has asked to open the display, +0x10 sceVideoOutOpen's answer;
       ps5/build_wonders_ps5.py links a copy of RADV with the struct made global) */
    extern unsigned char videoout_output[];
    if (!videoout_output[0xb]) return -1;
    int32_t wsi_handle;
    memcpy(&wsi_handle, videoout_output + 0x10, sizeof wsi_handle);
    if (wsi_handle < 0) {
        if (!logged++) hos_log("ps5: the WSI's VideoOut open failed (0x%08x): no vblank to follow", (unsigned)wsi_handle);
        return -1;
    }
    /* (candidates: the WSI's handle, then one of our own for the waits alone, opened once) */
    static int own = -2;
    const int attempt = logged++;
    if (own == -2 && attempt >= 1) {
        own = sceVideoOutOpen(0xff, 0, 0, NULL);
        hos_log("ps5: VideoOut opened again for the vblank: %d (0x%08x)", own, (unsigned)own);
    }
    const int cands[2] = {wsi_handle, own >= 0 ? own : -1};
    for (int c = 0; c < 2; c++) {
        const int h = cands[c];
        if (h < 0) continue;
        uint64_t st[16] = {0};
        const int fr = sceVideoOutGetFlipStatus(h, st);
        /* (the first wait settles the phase; one that returns at once is not a vblank wait) */
        const int r0 = sceVideoOutWaitVblank(h);
        const int64_t t0 = hos_now_ns();
        const int r = sceVideoOutWaitVblank(h);
        const int64_t dt = hos_now_ns() - t0;
        if (attempt < 4)
            hos_log("ps5: VideoOut handle %d (%s, try %d): flip status 0x%08x, vblank waits 0x%08x 0x%08x, the second %.2f ms", h,
                    c ? "our own" : "the WSI's", attempt, (unsigned)fr, (unsigned)r0, (unsigned)r, dt / 1e6);
        if (r != 0 || dt < 4000000 || dt > 40000000) continue;
        hos_log("ps5: the display's vblank followed (VideoOut handle %d, a vblank every %.3f ms; flip status %llu %llu %llu "
                "%llu %llu %llu %llu %llu %llu)", h, dt / 1e6, (unsigned long long)st[0], (unsigned long long)st[1],
                (unsigned long long)st[2], (unsigned long long)st[3], (unsigned long long)st[4], (unsigned long long)st[5],
                (unsigned long long)st[6], (unsigned long long)st[7], (unsigned long long)st[8]);
        vblank_handle = h;
        return h;
    }
    return -1;
}
/* Waits for the display's next vblank: 1, or 0 when there is none to wait on (the caller's timer then) */
int hos_ps5_wait_vblank(void) {
    const int h = find_video_handle();
    if (h < 0) return 0;
    if (sceVideoOutWaitVblank(h) == 0) return 1;
    hos_log("ps5: the vblank wait failed: back to the timer");
    vblank_handle = -1;
    return 0;
}
/* (diagnostic, the renderer's presenter thread after each present) The display's own flip status asked from the thread
   that presents: the flips it counted (word 0), the clock of the last one shown (word 2: process time / TSC), those queued
   (word 7). Every 5 s: how many flips the display showed for the presents made, and the intervals between flips seen
   (one sample a present: an interval of two vblanks or more is a frame the TV showed twice) */
void hos_ps5_flip_probe(void) {
    extern unsigned char videoout_output[];
    static int told;
    static uint64_t last_count, last_t, presents, flips, window_presents;
    static int64_t window;
    static int hist[5];   /* flip-to-flip: 1 vblank, 2, 3, 4+, and 0 (no new flip since the last present) */
    int32_t h;
    memcpy(&h, videoout_output + 0x10, sizeof h);
    uint64_t st[16] = {0};
    const int r = sceVideoOutGetFlipStatus(h, st);
    if (told < 3) {
        told++;
        hos_log("ps5: flip status from the presenter thread (handle %d): 0x%08x; words %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                h, (unsigned)r, (unsigned long long)st[0], (unsigned long long)st[1], (unsigned long long)st[2],
                (unsigned long long)st[3], (unsigned long long)st[4], (unsigned long long)st[5], (unsigned long long)st[6],
                (unsigned long long)st[7], (unsigned long long)st[8]);
    }
    if (r != 0) return;
    presents++;
    if (st[0] != last_count) {
        if (last_count && last_t && st[2] > last_t) {
            /* (the flip clock's period: word 1 or 2 is a process-time in us or the TSC; measured as the median of single steps) */
            static uint64_t unit;
            const uint64_t dt = st[2] - last_t, dn = st[0] - last_count;
            if (!unit && dn == 1) unit = dt;   /* (the first single step: one vblank, about) */
            if (unit) {
                const uint64_t v = (dt + unit / 2) / unit;
                hist[v <= 1 ? 0 : v == 2 ? 1 : v == 3 ? 2 : 3] += (int)dn;
            }
        }
        flips += st[0] - (last_count ? last_count : st[0]);
        last_count = st[0], last_t = st[2];
    } else hist[4]++;
    const int64_t now = hos_now_ns();
    if (!window) window = now;
    if (now - window >= 5000000000LL) {
        hos_log("ps5: display flips %llu for %llu presents in %.1f s; flip to flip: 1 vblank %d, 2 %d, 3 %d, 4+ %d; presents with "
                "no new flip %d; queued %llu; clock words %llu %llu", (unsigned long long)flips,
                (unsigned long long)(presents - window_presents), (now - window) / 1e9, hist[0], hist[1], hist[2], hist[3], hist[4],
                (unsigned long long)st[7], (unsigned long long)st[1], (unsigned long long)st[2]);
        memset(hist, 0, sizeof hist), flips = 0, window_presents = presents, window = now;
    }
}
/* The flips the display has shown (flip status word 0) and those still queued (word 7), for the frame log */
int hos_ps5_flip_counts(uint64_t *shown, uint64_t *pending) {
    const int h = vblank_handle;
    uint64_t st[16] = {0};
    if (h < 0 || sceVideoOutGetFlipStatus(h, st) != 0) return 0;
    *shown = st[0], *pending = st[7];
    return 1;
}

/* ---- keyboard, mouse and events: none on the console ---- */
const uint8_t *hos_sdl_keys(int *count) {
    static const uint8_t none[512];
    *count = 512;
    return none;
}
uint32_t hos_sdl_mouse_buttons(void) { return 0; }
int hos_sdl_poll_event(HosSdlEvent *e) { (void)e; return 0; }
int hos_sdl_wait_event(HosSdlEvent *e, int timeout_ms) {
    (void)e;
    if (timeout_ms > 0) {
        struct timespec t = {timeout_ms / 1000, (long)(timeout_ms % 1000) * 1000000L};
        nanosleep(&t, NULL);
    }
    return 0;
}

/* ---- sound: the platform's thread asks for 256 frames at a time; the game's stream is pulled in its own format and
   brought to 48 kHz stereo 16-bit (the first two channels; the game is asked for stereo: hos_sdl_audio_channels) ---- */
static void (*audio_pull)(void *user, uint8_t *out, int len);
static void *audio_user;
static int audio_channels, audio_s16;
static void audio_fill(int16_t *frames, int count, void *user) {
    (void)user;
    static uint8_t buf[256 * 8 * 4];
    const int frame_bytes = audio_channels * (audio_s16 ? 2 : 4);
    if (count > 256) count = 256;
    audio_pull(audio_user, buf, count * frame_bytes);
    for (int i = 0; i < count; i++)
        for (int c = 0; c < 2; c++) {
            const int from = c < audio_channels ? c : 0;
            if (audio_s16) {
                frames[i * 2 + c] = ((const int16_t *)buf)[i * audio_channels + from];
            } else {
                float v = ((const float *)buf)[i * audio_channels + from] * 32767.0f;
                frames[i * 2 + c] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
            }
        }
}
static int audio_token;
static int audio_running;
int hos_sdl_output_count(void) { return 0; }
int hos_sdl_output_info(int index, char *id, int id_capacity, char *name, int name_capacity) {
    (void)index, (void)id, (void)id_capacity, (void)name, (void)name_capacity;
    return 0;
}
int hos_sdl_output_resolve(const char *id) { (void)id; return -1; }
int hos_sdl_output_channels(int index) { (void)index; return 2; }
void *hos_sdl_audio_open(unsigned device, int freq, int channels, int s16,
                         void (*pull)(void *user, uint8_t *out, int len), void *user) {
    (void)device;
    if (freq != 48000) hos_log("ps5: the game's sound is %d Hz, played as 48000", freq);
    if (channels < 1 || channels > 8) return NULL;
    audio_pull = pull, audio_user = user, audio_channels = channels, audio_s16 = s16;
    if (!audio_start(audio_fill, NULL)) return NULL;
    audio_running = 1;
    return &audio_token;
}
void hos_sdl_audio_close(void *audio) {
    if (!audio) return;
    audio_running = 0;
    audio_stop();
}
int hos_sdl_audio_alive(void *audio) { return audio != NULL && audio_running; }
int hos_sdl_audio_channels(void) { return 2; }

/* ---- microphones: none ---- */
int hos_sdl_mic_list(uint32_t *ids, char (*names)[128], int max) { (void)ids, (void)names, (void)max; return 0; }
void *hos_sdl_mic_open(uint32_t id, int freq, int channels, uint16_t sdl_format) {
    (void)id, (void)freq, (void)channels, (void)sdl_format;
    return NULL;
}
int hos_sdl_mic_available(void *mic) { (void)mic; return 0; }
int hos_sdl_mic_read(void *mic, void *dst, int bytes) { (void)mic, (void)dst, (void)bytes; return 0; }
void hos_sdl_mic_clear(void *mic) { (void)mic; }
void hos_sdl_mic_close(void *mic) { (void)mic; }

/* ---- controllers: up to 4 DualSense pads, as SDL3 numbers a gamepad's buttons and axes ---- */
static struct pad pad_now[PAD_PLAYERS];
static int pad_tokens[PAD_PLAYERS] = {0, 1, 2, 3};
static int pad_index(void *pad) {
    if (!pad) return 0;
    const int idx = *(const int *)pad;
    return idx >= 0 && idx < PAD_PLAYERS ? idx : 0;
}
int hos_sdl_pads_list(int32_t *ids, int *opens, int max) {
    const uint32_t mask = pad_players();
    int n = 0;
    for (int i = 0; i < PAD_PLAYERS && n < max; i++) {
        if (!(mask & (1u << i))) continue;
        ids[n] = i + 1;
        opens[n] = i;
        n++;
    }
    return n;
}
void *hos_sdl_pad_open(int what) {
    if (what < 0 || what >= PAD_PLAYERS) return NULL;
    return &pad_tokens[what];
}
void hos_sdl_pad_close(void *pad) { (void)pad; }
int hos_sdl_pad_connected(void *pad) {
    const int idx = pad_index(pad);
    return (pad_players() & (1u << idx)) != 0;
}
void hos_sdl_pads_update(void) {
    pad_poll(&pad_now[0]);
    for (int i = 1; i < PAD_PLAYERS; i++) pad_player(i, &pad_now[i]);
}
int hos_sdl_pad_button(void *pad, int button) {
    const int idx = pad_index(pad);
    /* SOUTH EAST WEST NORTH BACK GUIDE START LSTICK RSTICK LSHOULDER RSHOULDER UP DOWN LEFT RIGHT: the touch pad's click
       is Back (the Switch's minus), the PS button stays the system's */
    static const uint32_t map[15] = {PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE, PAD_TOUCH_PAD, 0, PAD_OPTIONS,
                                     PAD_L3, PAD_R3, PAD_L1, PAD_R1, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT};
    return button >= 0 && button < 15 && map[button] && (pad_now[idx].held & map[button]) != 0;
}
int16_t hos_sdl_pad_axis(void *pad, int axis) {
    const int idx = pad_index(pad);
    const struct pad *p = &pad_now[idx];
    const float v = axis == 0 ? p->left_x : axis == 1 ? p->left_y : axis == 2 ? p->right_x
                  : axis == 3 ? p->right_y : axis == 4 ? p->l2 : axis == 5 ? p->r2 : 0.0f;
    const float s = v * 32767.0f;   /* (y down-positive, as SDL's) */
    return (int16_t)(s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : s);
}
const char *hos_sdl_pad_name(void *pad) { (void)pad; return "DualSense"; }
int32_t hos_sdl_pad_id(void *pad) { return pad_index(pad) + 1; }
void hos_sdl_pad_rumble(void *pad, uint16_t low, uint16_t high, uint32_t ms) {
    (void)ms;
    pad_player_vibrate(pad_index(pad), low / 65535.0f, high / 65535.0f);
}
int hos_sdl_pad_type(void *pad) { (void)pad; return 8; }   /* (SDL_GAMEPAD_TYPE_PS5 = 8) */
int hos_sdl_pad_has_effect(void) { return 0; }
int hos_sdl_pad_effect(void *pad, const void *data, int size) { (void)pad, (void)data, (void)size; return 0; }
/* shortcut: no motion yet (scePadReadState's sensors); the game sees a pad lying still */
int hos_sdl_pad_has_sensor(void *pad, int type) { (void)pad, (void)type; return 0; }
int hos_sdl_pad_sensor_enable(void *pad, int type, int on) { (void)pad, (void)type, (void)on; return 0; }
int hos_sdl_pad_sensor(void *pad, int type, float *data, int n) { (void)pad, (void)type, (void)data, (void)n; return 0; }

/* ---- (longshot) what hos_sdl.h has gained since the port was written ---- */
int hos_sdl_hint_override(const char *name, const char *value) { (void)name, (void)value; return 0; }
void hos_sdl_mouse_position(float *x, float *y) { if (x) *x = 0; if (y) *y = 0; }
void hos_sdl_text_input(void *window, int on) { (void)window, (void)on; }
char *hos_sdl_clipboard(void) { return NULL; }
void hos_sdl_free(void *p) { (void)p; }
void hos_sdl_pad_log_connection(void *pad, int motion, int steam) { (void)pad, (void)motion, (void)steam; }
int hos_sdl_knows_steam_pads(void) { return 0; }
uint16_t hos_sdl_pad_vendor(void *pad) { (void)pad; return 0x054c; }   /* (Sony: DualSense) */
uint16_t hos_sdl_pad_product(void *pad) { (void)pad; return 0x0ce6; }  /* (Sony DualSense PID) */
uint64_t hos_sdl_pad_steam_handle(void *pad) { (void)pad; return 0; }
int hos_sdl_pad_wireless(void *pad) { (void)pad; return 1; }
int hos_sdl_pad_rumble_triggers(void *pad, uint16_t left, uint16_t right, uint32_t ms) {
    (void)pad, (void)left, (void)right, (void)ms;
    return 0;
}
const char *hos_sdl_pad_path(void *pad) { (void)pad; return ""; }
int hos_sdl_hid_can(void) { return 0; }
void *hos_sdl_hid_open(const char *path) { (void)path; return NULL; }
int hos_sdl_hid_write(void *hid, const void *data, int size) { (void)hid, (void)data, (void)size; return -1; }
void hos_sdl_hid_close(void *hid) { (void)hid; }
