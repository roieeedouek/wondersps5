/* nn::hid: one Pro Controller (FullKey style) on Npad No.1, from every XInput gamepad and the keyboard and mouse at
   once. Buttons map by position (the Xbox bottom face button is the Switch's bottom one, B).

   (longshot) What presses each button, on a gamepad and on the keyboard, is the player's: the Insert menu's Controls
   page (gpu/vk/vk_menu.cpp) changes it, kept in longshot_options.ini (binds_load). The defaults:
   Keyboard (totk-pc-recomp's layout): WASD left stick, arrows or IJKL right stick (camera), Space X (jump), E A
   (action), Shift B (run/cancel), Q L (abilities), R R, Z ZL, X or F ZR (bow), Ctrl left-stick click (crouch), C
   right-stick click (first person), Tab or Enter Plus, M Minus (map), 1 2 3 4 d-pad left, up, right, down, Caps Lock
   walk (walk_held: the movement keys tilt the stick less). Only while the game's window is in front (the key state is
   global).
   Mouse (after a click in the window, display.c; Esc releases): its motion is the right stick (mouse panning,
   mouse_stick), or with the Insert menu's "Mouse camera" set to Native (HOS_MOUSE_NATIVE=1 or 0 overrides it) turns
   the camera itself (mouse_native.c); left button Y (attack), right button ZL (shield, lock on). - and = change its sensitivity (x0.8 /
   x1.25, shown in the title bar, kept by the Insert menu's Mouse sensitivity row); HOS_MOUSE_SENS=<x> sets it,
   HOS_MOUSE_INVERT_Y=1 (or the menu's Invert mouse vertical) flips up/down, HOS_MOUSE_INVERT_X=1 (or its Invert mouse
   horizontal) left/right.

   Controllers count only while the game's window is in front, like the keyboard, unless the Insert menu's "Controller in
   background" is on (or HOS_INPUT_BACKGROUND=1; =0 keeps them to the window in front whatever the menu says): then a
   game streamed from a screen of its own, or left running behind another window, still follows the pad. The keyboard
   and mouse stay with the window in front either way.

   HOS_INPUT_SCRIPT (test runs): timed presses added to the input, "<seconds>:<button>[+<button>...][/<ms held>],..."
   with buttons A B X Y L R ZL ZR PLUS MINUS LS RS LEFT UP RIGHT DOWN and the stick directions LUP LDOWN LLEFT
   LRIGHT RUP RDOWN RLEFT RRIGHT; held 200 ms unless given. Example: "50:A,52:A,80:LUP/4000".
   HOS_INPUT_RECORD=<file> / HOS_INPUT_REPLAY=<file>: the player's pad, sticks included, recorded frame by frame and fed
   back (irec_frame, above npad_states; scripts/ps5_replay.py).

   Npad states share one layout (NpadCommonState): { s64 sampling; u64 buttons; s32 lx, ly; s32 rx, ry; u32 attributes;
   pad } = 0x28 bytes. */
#include "hos.h"
#include "hos_sdl.h"
#include "vibration.h"
#include "hos_paths.h"
#include "options_path.h"
#include "control.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>
#include "../gpu/vk/vk_api.h"   /* (the controls' names: HOS_SW_*, HOS_PAD_*) */
#include "hos_motion.h"
#include "hold_toggle.h"
#include "hos_atomic_file.h"   /* (the sensitivity is written whole or not at all) */
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

enum { B_A = 0, B_B, B_X, B_Y, B_LS, B_RS, B_L, B_R, B_ZL, B_ZR, B_PLUS, B_MINUS, B_LEFT, B_UP, B_RIGHT, B_DOWN };
/* (a script's or the control bridge's SPRINT, host/control.c: Sprint's key held, for test runs; npad_states takes it out
   before the game sees the buttons, past any HidNpadButton bit) */
enum { B_SPRINT = 48 };
#define STATE_SIZE 0x28
#define NPAD_NO1 0
#define STYLE_FULLKEY 1u
#define ATTR_CONNECTED 1u

typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE *);
static XInputGetStateFn xinput_get;
static int64_t sampling;

int rx_option(int id, int otherwise);
/* (the Insert menu takes the keyboard while it is open) */
static int key(int vk) { return !rx_option(1, 0) && (GetAsyncKeyState(vk) & 0x8000) != 0; }

int hos_mouse_take(int32_t *dx, int32_t *dy);   /* display.c */

/* The captured mouse's sensitivity (mouse_stick below): - and = change it, kept in <user>/mouse_sens.txt */
double hos_mouse_sens = 0;   /* (display.c shows it in the title) */
extern const char *hos_user_dir;

static void mouse_sens_save(void) {
    char path[512];
    snprintf(path, sizeof path, "%s/mouse_sens.txt", hos_user_dir ? hos_user_dir : "user");
    char text[32];
    const int n = snprintf(text, sizeof text, "%.3f\n", hos_mouse_sens);
    if (n > 0) hos_atomic_write(path, text, (size_t)n);
}

/* The Insert menu keeps the sensitivity (its Mouse sensitivity row, option 7, in percent), read with each read; - and =
   change it there. HOS_MOUSE_SENS still wins, and then - and = keep it in <user>/mouse_sens.txt as before. A value in
   mouse_sens.txt from before is moved into the menu once, while the menu's is still its default; the file is renamed
   mouse_sens.txt.moved then, so the menu's value is not replaced by it again at a later start */
void rx_option_set(int id, int value);
static int sens_from_file;   /* (mouse_setup: <user>/mouse_sens.txt was there) */
static void mouse_sens_keys(void) {
    static int prev_minus, prev_plus, from_env = -1;
    if (from_env < 0) {
        from_env = getenv("HOS_MOUSE_SENS") && atof(getenv("HOS_MOUSE_SENS")) > 0;
        if (!from_env && sens_from_file && rx_option(7, -1) >= 0) {   /* (the menu is there to take it) */
            if (hos_mouse_sens > 0 && fabs(hos_mouse_sens - 1.0) > 0.01 && rx_option(7, 100) == 100)
                rx_option_set(7, (int)lround(hos_mouse_sens * 100));
            char from[512], to[520];
            snprintf(from, sizeof from, "%s/mouse_sens.txt", hos_user_dir ? hos_user_dir : "user");
            snprintf(to, sizeof to, "%s.moved", from);
            remove(to);
            if (rename(from, to)) hos_log("hid: %s could not be renamed after its move into the menu", from);
        }
    }
    if (!from_env) hos_mouse_sens = rx_option(7, 100) / 100.0;
    const int minus = key(VK_OEM_MINUS) || key(VK_SUBTRACT), plus = key(VK_OEM_PLUS) || key(VK_ADD);
    if ((minus && !prev_minus) || (plus && !prev_plus)) {
        hos_mouse_sens *= minus && !prev_minus ? 0.8 : 1.25;
        if (hos_mouse_sens < 0.1) hos_mouse_sens = 0.1;
        if (hos_mouse_sens > 5) hos_mouse_sens = 5;
        if (from_env) mouse_sens_save();
        else rx_option_set(7, (int)lround(hos_mouse_sens * 100));
    }
    prev_minus = minus;
    prev_plus = plus;
}

/* The mouse as the right stick, "mouse panning" as MacNativeGames does it (games/totk/runtime/mouse_look.h,
   github.com/ly05010419/MacNativeGames, MIT; the idea is yuzu's): every movement adds to a held deflection, and a
   tick every 10 ms shows it to the game and then lets it decay. The camera keeps turning while the mouse moves and
   settles smoothly when it stops, whatever the mouse's report rate, the game's frame rate or how often it reads the
   pad (the old speed-per-8-ms stick jumped between reads). The decay grows with the deflection (1 - length^2 *
   decay), at least min_decay a tick; the held length is cut to 1.5 (past the stick's edge, so a steady turn is easy
   to hold) and shown at most 1. A movement that leaves less than 20% is lifted to 20%, past the game's dead zone.
   MacNativeGames' decay (18%, at least 6%) suits a trackpad: with a mouse the camera drifted on for 0.4 s after it
   stopped. Here 30%, at least 20% (HOS_MOUSE_DECAY / HOS_MOUSE_MIN_DECAY, percent): it stops within ~0.1 s, and one
   raw count moves the stick by sensitivity * 0.03, so at 1 the deflection follows 100-700 counts/s (0.2 to ~0.9)
   and is full from ~1000. */
enum { MOUSE_TICK_NS = 10000000 };
static double look_x, look_y;   /* (the held deflection, stick units, y up) */

static double mouse_percent(const char *name, double fallback) {
    const char *e = getenv(name);
    return e && atof(e) >= 0 && atof(e) <= 100 ? atof(e) / 100 : fallback;
}

static void mouse_look_move(double dx, double dy) {
    const double k = hos_mouse_sens * 0.03;
    look_x += dx * k;
    look_y += dy * k;
    const double length = sqrt(look_x * look_x + look_y * look_y), least = 0.2;
    if (length > 0 && length < least) look_x *= least / length, look_y *= least / length;
}

static void mouse_look_tick(void) {
    static double decay_rate = -1, min_decay;
    if (decay_rate < 0) {
        decay_rate = mouse_percent("HOS_MOUSE_DECAY", 0.30);
        min_decay = mouse_percent("HOS_MOUSE_MIN_DECAY", 0.20);
    }
    double length = sqrt(look_x * look_x + look_y * look_y);
    if (length > 1.5) look_x *= 1.5 / length, look_y *= 1.5 / length, length = 1.5;
    const double c = length < 1 ? length : 1, decay = 1 - c * c * decay_rate, most = 1 - min_decay;
    const double keep = decay < most ? (decay > 0 ? decay : 0) : most;
    look_x *= keep;
    look_y *= keep;
    if (fabs(look_x) < 1e-6 && fabs(look_y) < 1e-6) look_x = look_y = 0;
}

/* (host/oot_menu.c) A drag of the free mouse in the game's own menus (the map, the tapestry): panned as
   the camera's mouse is (mouse_look_move, mouse_look_tick: the same sensitivity, least deflection and decay), on the
   left stick (right = 0: the map's and the tapestry's pan) or the right (1: Key Items' stones turned). The pixels it
   moved (y up) come from the game's thread; the read takes them. The camera's 0.03 a count is for raw counts, several
   to a screen pixel at a mouse's usual DPI: a pixel here is HOS_MENU_DRAG_GAIN of them (6) */
/* (display.c hides the free mouse in the game's menus while the player uses a pad or the keys) the last
   time the player's pads (a button, a stick past a third) or bound keys were used */
static volatile LONG64 player_input_ns;
int64_t hos_player_input_ns(void) { return InterlockedCompareExchange64(&player_input_ns, 0, 0); }
static void player_used(void) { InterlockedExchange64(&player_input_ns, hos_now_ns()); }
static volatile LONG drag_dx, drag_dy, drag_right;
static double drag_x, drag_y;
void hos_hid_drag(int dx, int dy, int right) {
    if (right != (int)drag_right) InterlockedExchange(&drag_right, right);
    InterlockedExchangeAdd(&drag_dx, dx);
    InterlockedExchangeAdd(&drag_dy, dy);
}
static void host_drag_read(int32_t stick[4]) {
    static int64_t next_tick;
    const int64_t now = hos_now_ns();
    const int dx = (int)InterlockedExchange(&drag_dx, 0), dy = (int)InterlockedExchange(&drag_dy, 0);
    if (dx || dy) {
        static double gain = -1;
        if (gain < 0) {
            const char *e = getenv("HOS_MENU_DRAG_GAIN");
            gain = e && atof(e) > 0 ? atof(e) : 6.0;
        }
        const double k = (hos_mouse_sens > 0 ? hos_mouse_sens : 1.0) * 0.03 * gain;
        drag_x += dx * k;
        drag_y += dy * k;
        const double length = sqrt(drag_x * drag_x + drag_y * drag_y), least = 0.2;
        if (length > 0 && length < least) drag_x *= least / length, drag_y *= least / length;
    }
    if (drag_x == 0 && drag_y == 0) { next_tick = 0; return; }
    double ox = drag_x, oy = drag_y;
    const double shown = sqrt(ox * ox + oy * oy);
    if (shown > 1) ox /= shown, oy /= shown;
    const int32_t v[2] = {(int32_t)(ox * 32767), (int32_t)(oy * 32767)};
    const int at = drag_right ? 2 : 0;
    for (int i = 0; i < 2; i++)
        if ((v[i] < 0 ? -v[i] : v[i]) > (stick[at + i] < 0 ? -stick[at + i] : stick[at + i])) stick[at + i] = v[i];
    /* (the decay, a tick each 10 ms since the last read, as the camera's) */
    int64_t ticks = next_tick ? (now - next_tick) / MOUSE_TICK_NS + 1 : 1;
    if (ticks > 10) ticks = 10;
    next_tick = now + MOUSE_TICK_NS;
    static double decay_rate = -1, min_decay;
    if (decay_rate < 0) decay_rate = mouse_percent("HOS_MOUSE_DECAY", 0.30), min_decay = mouse_percent("HOS_MOUSE_MIN_DECAY", 0.20);
    for (int64_t t = 0; t < ticks; t++) {
        double length = sqrt(drag_x * drag_x + drag_y * drag_y);
        if (length > 1.5) drag_x *= 1.5 / length, drag_y *= 1.5 / length, length = 1.5;
        const double c = length < 1 ? length : 1, decay = 1 - c * c * decay_rate, most = 1 - min_decay;
        const double keep = decay < most ? (decay > 0 ? decay : 0) : most;
        drag_x *= keep, drag_y *= keep;
    }
    if (fabs(drag_x) < 1e-6 && fabs(drag_y) < 1e-6) drag_x = drag_y = 0;
}

/* While the ability wheel is open (L held, Q on the keyboard), the mouse points instead of panning (MacNativeGames
   2d0f0f0, MIT): the wheel picks the ability the right stick points at, and with panning the stick settled back to
   the centre as soon as the mouse stopped, taking the pick with it. The stick starts at the centre, stays where the
   mouse puts it (cut to length 1) and is centred again when L is let go, so the camera does not turn by itself after
   the wheel closes. */
static int invert = -1;
static void mouse_setup(void) {   /* (once: the sensitivity kept in <user>/mouse_sens.txt, HOS_MOUSE_SENS, the inversion) */
    if (invert < 0) {
        invert = env_on("HOS_MOUSE_INVERT_Y");
        hos_mouse_sens = 1.0;
        char path[512];
        snprintf(path, sizeof path, "%s/mouse_sens.txt", hos_user_dir ? hos_user_dir : "user");
        FILE *f = fopen(path, "r");
        if (f) {
            double v;
            if (fscanf(f, "%lf", &v) == 1 && v > 0) hos_mouse_sens = v;
            fclose(f);
            sens_from_file = 1;
        }
        const char *e = getenv("HOS_MOUSE_SENS");
        if (e && atof(e) > 0) hos_mouse_sens = atof(e);
    }
}

static int mouse_stick(int32_t *rx, int32_t *ry, int pointing) {
    static int64_t next_tick;
    static int32_t shown[2];
    static int captured, was_pointing;
    mouse_setup();
    mouse_sens_keys();
    static int env_invert = -1;   /* (HOS_MOUSE_INVERT_Y, or the menu's Invert mouse vertical, option 8) */
    if (env_invert < 0) env_invert = invert;
    invert = env_invert || rx_option(8, 0);
    /* (HOS_MOUSE_INVERT_X, or the menu's Invert mouse horizontal, option 61, HOS_OPT_MOUSE_INVERT_X: left and right, as
       the camera's own angles take it in mouse_native.c) */
    static int env_invert_x = -1;
    if (env_invert_x < 0) env_invert_x = env_on("HOS_MOUSE_INVERT_X");
    const int invert_x = env_invert_x || rx_option(61, 0);
    const int64_t now = hos_now_ns();
    if (now >= next_tick) {
        int32_t dx, dy;
        captured = hos_mouse_take(&dx, &dy);
        if (pointing != was_pointing) look_x = look_y = 0, was_pointing = pointing;
        if (!captured) look_x = look_y = 0;
        else if (pointing) {
            const double k = hos_mouse_sens * 0.03;
            look_x += (invert_x ? -dx : dx) * k;
            look_y += (invert ? dy : -dy) * k;
            const double length = sqrt(look_x * look_x + look_y * look_y);
            if (length > 1) look_x /= length, look_y /= length;
        } else if (dx || dy) mouse_look_move(invert_x ? -dx : dx, invert ? dy : -dy);
        /* (the ticks since the last read: the first shows the deflection, the rest only decay it; at most 10, a
           read after a pause starts afresh) */
        const int64_t ticks = next_tick ? (now - next_tick) / MOUSE_TICK_NS + 1 : 1;
        double ox = look_x, oy = look_y;
        const double shown_length = sqrt(ox * ox + oy * oy);
        if (shown_length > 1) ox /= shown_length, oy /= shown_length;
        shown[0] = (int32_t)lround(ox * 32767);
        shown[1] = (int32_t)lround(oy * 32767);
        if (!pointing)
            for (int64_t i = 0; i < (ticks < 10 ? ticks : 10); i++) mouse_look_tick();
        next_tick = (next_tick && ticks <= 10 ? next_tick + ticks * MOUSE_TICK_NS : now + MOUSE_TICK_NS);
    }
    if (!captured) return 0;
    *rx = shown[0];
    *ry = shown[1];
    return 1;
}

/* A bound key is down: Enter held with Alt is no button (Alt+Enter is fullscreen, host/display.c and
   host/posix/display_sdl.c). tests/test_alt_enter.py */
static int kmap_down(int vk, int (*down)(int)) { return down(vk) && !(vk == VK_RETURN && down(VK_MENU)); }

static int game_in_front(void) {
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    if (w) GetWindowThreadProcessId(w, &pid);
    int front = pid == GetCurrentProcessId();
#ifndef __EMSCRIPTEN__
    static int last_normal_was_us = 1, was_front = 1;
    if (w && !front) {
        const LONG_PTR ex = GetWindowLongPtrA(w, GWL_EXSTYLE);
        const int overlay = (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0;
        if (overlay && last_normal_was_us) front = 1;
        else last_normal_was_us = 0;
    } else if (front) {
        last_normal_was_us = 1;
    }
    if (front != was_front) {
        char cls[64] = "";
        if (w) GetClassNameA(w, cls, sizeof cls);
        hos_log("hid: game window %s (foreground window: process %lu, class \"%s\")", front ? "in front" : "not in front",
                (unsigned long)pid, cls);
        was_front = front;
    }
#endif
    return front;
}

/* HOS_INPUT_SCRIPT, and HOS_INPUT_LIVE=<file>: lines appended to that file while the game runs are presses in the
   script's syntax, their times counted from when the line is read ("0:LUP/2000,2:A"): a test can steer the game
   by looking at its screenshots. */
typedef struct { int64_t start_ms, end_ms; uint64_t buttons; int32_t stick[4]; int host; } Press;   /* (host: hos_hid_tap's) */
#define MAX_PRESSES 1024
static Press presses[MAX_PRESSES];
static int npresses = -1;
static int64_t script_t0, script_end_ms;
static int script_frame_clock;
static int64_t script_frame0;
extern volatile LONG64 hos_present_count;   /* native game presents, not generated frames or HID polls */
/* HOS_INPUT_FRAME_CLOCK=1: the existing script seconds/millisecond holds advance at 60 native frames per second.
   Live-file polling and HID diagnostics keep their wall clocks. Default/0/empty retains wall-clock scripts. */
static int64_t script_elapsed_ms(int64_t now) {
    if (!script_frame_clock) return (now - script_t0) / 1000000;
    const int64_t frames = InterlockedCompareExchange64(&hos_present_count, 0, 0) - script_frame0;
    return frames * 1000 / 60;
}

static int parse_presses(const char *s, int64_t base_ms, int live);   /* (live: 0 the script, 1 HOS_INPUT_LIVE, 2 the host's) */

static void parse_script(void) {
    {   /* start SDL's controller thread now: pads are open by the time the game window comes to the front */
        int hos_sdl_pads(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input);
        uint64_t b = 0;
        int32_t st[4] = {0};
        hos_sdl_pads(&b, st, NULL);
    }
    npresses = 0;
    script_t0 = hos_now_ns();
    {
        script_frame_clock = env_on("HOS_INPUT_FRAME_CLOCK");
        if (script_frame_clock) {
            script_frame0 = InterlockedCompareExchange64(&hos_present_count, 0, 0);
            hos_log("hid: input frame clock origin=%lld native presents; rate=60", (long long)script_frame0);
        }
    }
    parse_presses(getenv("HOS_INPUT_SCRIPT"), 0, 0);
    if (npresses)
        hos_log("hid: input script of %d presses (last at %.0f s; the player's devices count too); origin_ns=%lld", npresses,
                script_end_ms / 1000.0, (long long)script_t0);
}

static void live_input(void) {
    static const char *path;
    static int64_t next_check, offset;
    static int looked;
    if (!looked) { looked = 1; path = getenv("HOS_INPUT_LIVE"); }
    if (!path) return;
    const int64_t now = hos_now_ns();
    if (now < next_check) return;
    next_check = now + 30000000;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    if (fseek(f, (long)offset, SEEK_SET) == 0) {
        char line[4096];
        while (fgets(line, sizeof line, f)) {
            const size_t n = strlen(line);
            if (!n || line[n - 1] != '\n') break;   /* a line still being written: read it next time */
            offset += (int64_t)n;
            const int64_t at = script_elapsed_ms(now);
            if (line[0] == '!') {   /* commands: !dump = a frame dump of the next frame (as RX_DUMP_AT) */
                void rx_request_frame_dump(void);   /* the WebGPU renderer's, gone: host/rx_nowgpu.c, host/posix/linux_stubs.c say so */
                if (!strncmp(line, "!dump", 5)) rx_request_frame_dump();
                extern volatile int hos_nvn_sync_log_on;   /* nvn_native.c: "!synclog" */
                if (!strncmp(line, "!synclog", 8)) hos_nvn_sync_log_on = 1;
                void rx_set_screenshot_ms(int64_t ms);   /* (as !dump): "!shots <ms>" */
                if (!strncmp(line, "!shots ", 7)) rx_set_screenshot_ms(atoll(line + 7));
                void rx_request_rdoc_capture(int frames);   /* (as !dump): "!rdoc [frames]" */
                if (!strncmp(line, "!rdoc", 5)) rx_request_rdoc_capture(atoi(line + 5));
                void rx_flash_dark_arm(void);   /* (as !dump): armed RX_FLASH_DARK_DUMP (RX_FLASH_DARK_AFTER=-1) */
                if (!strncmp(line, "!flasharm", 9)) rx_flash_dark_arm();
                extern volatile int hos_oot_live_action;   /* host/hos_main.c: "!cheat <action>", as the Cheats page sends */
                if (!strncmp(line, "!cheat ", 7)) __atomic_store_n(&hos_oot_live_action, atoi(line + 7), __ATOMIC_RELAXED);
                void hos_bind(int set, int button, int slot, int code);   /* "!bind <HOS_SW_*> <HOS_PAD_*>", as the Controls page */
                int bind_b = -1, bind_pad = -2;
                if (!strncmp(line, "!bind ", 6) && sscanf(line + 6, "%d %d", &bind_b, &bind_pad) == 2 &&
                    bind_b >= 0 && bind_b < HOS_SW_N)
                    hos_bind(HOS_BIND_PAD, bind_b, 0, bind_pad);
                extern volatile int hos_prompts_row;   /* host/prompts.c: "!prompts <0 Auto, HOS_PROMPT_* + 1>", as the row */
                if (!strncmp(line, "!prompts ", 9)) __atomic_store_n(&hos_prompts_row, atoi(line + 9), __ATOMIC_RELAXED);
                hos_log("hid: live command at %.1f s: %.*s", at / 1000.0, (int)(n > 1 ? n - 1 : 0), line);
                continue;
            }
            const int got = parse_presses(line, at, 1);
            hos_log("hid: live input at %.1f s: %d presses (%.*s)", at / 1000.0, got, (int)(n > 1 ? n - 1 : 0), line);
        }
    }
    fclose(f);
}

static int parse_presses(const char *s, int64_t base_ms, int live) {
    static const struct { const char *name; int b; int axis; int dir; } names[] = {
        {"A", B_A}, {"B", B_B}, {"X", B_X}, {"Y", B_Y}, {"LS", B_LS}, {"RS", B_RS}, {"L", B_L}, {"R", B_R},
        {"ZL", B_ZL}, {"ZR", B_ZR}, {"PLUS", B_PLUS}, {"MINUS", B_MINUS}, {"LEFT", B_LEFT}, {"UP", B_UP},
        {"RIGHT", B_RIGHT}, {"DOWN", B_DOWN}, {"LUP", -1, 1, 1}, {"LDOWN", -1, 1, -1}, {"LLEFT", -1, 0, -1},
        {"LRIGHT", -1, 0, 1}, {"RUP", -1, 3, 1}, {"RDOWN", -1, 3, -1}, {"RLEFT", -1, 2, -1}, {"RRIGHT", -1, 2, 1},
        {"SPRINT", B_SPRINT}};
    int got = 0;
    const int64_t now_ms = script_elapsed_ms(hos_now_ns());
    while (s && *s) {
        while (*s == ' ' || *s == '\t') s++;
        Press p;
        memset(&p, 0, sizeof p);
        char *end;
        double t = strtod(s, &end);
        if (end == s || *end != ':') break;
        s = end + 1;
        int64_t hold = 200;
        for (;;) {
            size_t n = strcspn(s, "+/,\r\n");
            for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
                if (strlen(names[i].name) == n && !strncmp(s, names[i].name, n)) {
                    if (names[i].b >= 0) p.buttons |= 1ULL << names[i].b;
                    else p.stick[names[i].axis] = names[i].dir * 32767;
                }
            s += n;
            if (*s != '+') break;
            s++;
        }
        if (*s == '/') hold = strtol(s + 1, (char **)&s, 10);
        p.start_ms = base_ms + (int64_t)(t * 1000);
        p.end_ms = p.start_ms + hold;
        p.host = live == 2;
        int slot = npresses < MAX_PRESSES ? npresses : -1;
        if (slot < 0)   /* full: reuse a press that is over */
            for (int i = 0; i < MAX_PRESSES && slot < 0; i++)
                if (presses[i].end_ms < now_ms) slot = i;
        if (slot < 0) break;
        if (!live && p.end_ms > script_end_ms) script_end_ms = p.end_ms;
        presses[slot] = p;
        if (slot == npresses) npresses++;
        got++;
        if (*s == ',') s++;
    }
    return got;
}

/* the host's own presses and stick (host/oot_menu.c: the game's menus' mouse), below: taken with the script's */
static void host_taps(void);
static void host_stick_read(int32_t stick[4]);
static void host_drag_read(int32_t stick[4]);   /* (above) */

/* (the host's taps go to *taps, not *buttons: they are the game's menus' mouse clicks, not the player's presses, so
   hold-to-toggle does not latch them) */
static void scripted_input(uint64_t *buttons, uint64_t *taps, int32_t stick[4]) {
    if (npresses < 0) parse_script();
    live_input();
    host_taps();
    const int64_t ms = script_elapsed_ms(hos_now_ns());
    for (int i = 0; i < npresses; i++)
        if (ms >= presses[i].start_ms && ms < presses[i].end_ms) {
            *(presses[i].host ? taps : buttons) |= presses[i].buttons;
            for (int k = 0; k < 4; k++)
                if (presses[i].stick[k]) stick[k] = presses[i].stick[k];
        }
    host_stick_read(stick);
    host_drag_read(stick);
}

/* (host/oot_menu.c) presses from the host, in the script's syntax ("0:A/100"), from now: the game's pause
   menu's clicks. Any thread; the next read takes them */
static SRWLOCK tap_lock = SRWLOCK_INIT;
static char tap_text[256];
void hos_hid_tap(const char *press) {
    AcquireSRWLockExclusive(&tap_lock);
    const size_t n = strlen(tap_text);
    if (n + strlen(press) + 2 < sizeof tap_text) snprintf(tap_text + n, sizeof tap_text - n, "%s%s", n ? "," : "", press);
    ReleaseSRWLockExclusive(&tap_lock);
}
/* a stick from the host (the pause menu's map: a drag pans, the wheel zooms): the four axes (left x, y,
   right x, y; +-32767) until hold_ms from now, the latest call's */
static volatile LONG host_stick[4];
static volatile LONG64 host_stick_until;
void hos_hid_stick(int lx, int ly, int rx, int ry, int hold_ms) {
    InterlockedExchange(&host_stick[0], lx), InterlockedExchange(&host_stick[1], ly);
    InterlockedExchange(&host_stick[2], rx), InterlockedExchange(&host_stick[3], ry);
    InterlockedExchange64(&host_stick_until, hos_now_ns() + (int64_t)hold_ms * 1000000);
}
static void host_stick_read(int32_t stick[4]) {
    if (hos_now_ns() >= InterlockedCompareExchange64(&host_stick_until, 0, 0)) return;
    {   /* (HOS_MENU_TRACE: the stick as the game reads it, at most 4 a second) */
        static int trace = -1;
        static int64_t logged;
        if (trace < 0) trace = env_on("HOS_MENU_TRACE");
        if (trace && hos_now_ns() - logged > 250000000)
            logged = hos_now_ns(), hos_log("hid: the host's stick %ld %ld %ld %ld read", (long)host_stick[0], (long)host_stick[1],
                                          (long)host_stick[2], (long)host_stick[3]);
    }
    for (int i = 0; i < 4; i++) {
        const int32_t v = (int32_t)host_stick[i];
        if ((v < 0 ? -v : v) > (stick[i] < 0 ? -stick[i] : stick[i])) stick[i] = v;
    }
}
static void host_taps(void) {
    char text[sizeof tap_text];
    AcquireSRWLockExclusive(&tap_lock);
    memcpy(text, tap_text, sizeof text);
    tap_text[0] = 0;
    ReleaseSRWLockExclusive(&tap_lock);
    if (text[0]) parse_presses(text, script_elapsed_ms(hos_now_ns()), 2);
}

static void stick_max(int32_t stick[4], const int32_t v[4]) {
    for (int i = 0; i < 4; i++)
        if ((v[i] < 0 ? -v[i] : v[i]) > (stick[i] < 0 ? -stick[i] : stick[i])) stick[i] = v[i];
}

/* ---- (longshot) the controls: the gamepad inputs (by position) and the keys that press each Switch button, from
   longshot_options.ini in the user folder (host/options_path.c) when it has them: pad_<button>=<position>[,<position>] (HOS_PAD_*, -1 none) and
   key_<button>=<key code>,<key code> (Windows key codes, 0 none), <button> one of bind_names. Read once, at the
   first use; what the file leaves out keeps its default. Keys only, after the Switch's buttons (HOS_KEY_*): the left
   stick's and the camera's directions, and Walk; the ocarina's five note controls take a gamepad input too, and so does
   Sprint (held while Link is steered, it holds A, the game's run: sprint_step; none by default, the Controls tab's Sprint
   row gives it Shift and the left stick's press, gpu/vk/menu/sprint.cpp apply_sprint_layout).
   A key can be a mouse button (1 2 4 5 6: left, right, middle, 4, 5), which counts
   only while the mouse is captured; 4 and 5 also while one of the game's menus has it (mouse_buttons_arm) ---- */
static const char *const bind_names[HOS_KEY_N] = {"a", "b", "x", "y", "ls", "rs", "l", "r", "zl", "zr", "plus",
                                                  "minus", "left", "up", "right", "down", "move_up", "move_down",
                                                  "move_left", "move_right", "cam_up", "cam_down", "cam_left",
                                                  "cam_right", "note_l", "note_r", "note_a", "note_y", "note_x", "walk", "toggle_hud",
                                                  "sprint"};
static const signed char pad_default[HOS_SW_N] = {
    HOS_PAD_EAST, HOS_PAD_SOUTH, HOS_PAD_NORTH, HOS_PAD_WEST, HOS_PAD_LSTICK, HOS_PAD_RSTICK, HOS_PAD_LSHOULDER,
    HOS_PAD_RSHOULDER, HOS_PAD_LTRIGGER, HOS_PAD_RTRIGGER, HOS_PAD_START, HOS_PAD_BACK, HOS_PAD_LEFT, HOS_PAD_UP,
    HOS_PAD_RIGHT, HOS_PAD_DOWN};
static int is_note_row(int i) { return i >= HOS_KEY_OC_NOTE_L && i <= HOS_KEY_OC_NOTE_X; }
static int has_pad(int i) { return i < HOS_SW_N || is_note_row(i) || i == HOS_KEY_TOGGLE_HUD || i == HOS_KEY_SPRINT; }
/* (the Switch's buttons and Sprint trade gamepad inputs by hos_bind's slot rules; the note rows and the HUD's keep theirs) */
static int pad_swaps(int i) { return i < HOS_SW_N || i == HOS_KEY_SPRINT; }
#ifndef VK_XBUTTON1
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06
#endif
/* (a mouse button bound to a note row would be seen by nobody: oc_notes never reads the mouse) */
static int is_mouse_vk(int vk) { return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON ||
                                        vk == VK_XBUTTON1 || vk == VK_XBUTTON2; }
/* (the keys of totk-pc-recomp's docs/controls.md, github.com/valentderah/totk-pc-recomp, MIT; plus Enter for Plus; the
   mouse's left button Y, attack, and right button ZL, shield and lock-on, as before; WASD the left stick, the arrows or
   IJKL the camera; Caps Lock walk, beside the movement keys and no other control's) */
static const unsigned char key_default[HOS_KEY_N][2] = {
    {'E'}, {VK_SHIFT}, {VK_SPACE}, {VK_LBUTTON}, {VK_CONTROL}, {'C'}, {'Q'}, {'R'}, {'Z', VK_RBUTTON}, {'X', 'F'},
    {VK_TAB, VK_RETURN}, {'M'}, {'1'}, {'2'}, {'3'}, {'4'}, {'W'}, {'S'}, {'A'}, {'D'}, {VK_UP, 'I'}, {VK_DOWN, 'K'},
    {VK_LEFT, 'J'}, {VK_RIGHT, 'L'}, {0}, {0}, {0}, {0}, {0}, {VK_CAPITAL}};   /* (the five note rows start unset: oc_pad_word; the HUD's
                                                                                  and Sprint too) */
static volatile LONG toggle_reset, sprint_reset_pending, hud_bind_generation;
static HoldToggle toggles;
void hos_input_clear_toggles(void) { InterlockedExchange(&toggle_reset, 1); }
static SRWLOCK pad_bind_lock = SRWLOCK_INIT;
static SRWLOCK input_bind_lock = SRWLOCK_INIT;
static _Thread_local int sprint_layout_update;
static _Thread_local int sprint_frame, sprint_toggle_frame, sprint_excluded, input_in_front;
static _Thread_local uint64_t injected_buttons;
static int pad_bind[HOS_KEY_N][2];   /* (-1 for the keys-only controls, !has_pad) */
/* (Wondershot) players 2 to 4: the Switch's buttons on their own pads (the keyboard and the mouse are player 1's), set from the
   Controls page's player row through hos_bind(HOS_BIND_PAD_P2 + n) and kept as pad2_<button>= .. pad4_<button>= */
static int pad_bind_p[3][HOS_SW_N][2];
/* (Wondershot) the player the keyboard, the mouse and everything player 1's controls had (sprint, toggles, notes) belong to, 0 to
   3: the Controls page's Keyboard and mouse row (keyboard_player=). That player's pad is merged with them, through the full
   controls (pad_bind); the other players' pads go through pad_bind_p, in player order without the keyboard's */
static volatile LONG kb_player;
void hos_sdl_player_pad(int player, const char *name);   /* pad_sdl.c */
int hos_sdl_player_wanted(int player, char *out, size_t cap);
int hos_sdl_pad_info(int i, char *name, size_t cap, int *player);
static int role_table(int player) { return player < (int)kb_player ? player : player - 1; }   /* (a player but the keyboard's) */
static volatile LONG sprint_auto;
/* Sprint and its bindings are read together under input_bind_lock. */
static volatile LONG sprint_on, sprint_toggle_mode;
static volatile LONG key_bind[HOS_KEY_N][2];   /* (the menu changes them as the game reads them) */
static _Thread_local int input_snapshot_active;
static _Thread_local int input_keys[HOS_KEY_N][2], input_pads[HOS_KEY_N][2];
static int sampled_key(int i, int k) { return input_snapshot_active ? input_keys[i][k] : (int)key_bind[i][k]; }
static int sampled_pad(int i, int k) { return input_snapshot_active ? input_pads[i][k] : pad_bind[i][k]; }

/* ---- (longshot) the ocarina's five note controls, driven by the wait flag nx2/oot_patches.py's patch sets ---- */
volatile uint64_t hos_oc_note_bits;
volatile int hos_oc_wait;
volatile int hos_oc_last_kind;
volatile unsigned hos_oc_beat;   /* (stamped by the wait action's tick: a wait nobody ticks is not a wait) */
static LONG oc_consumed_keys[256];
static uint64_t oc_consumed_pads;

static void binds_default(void) {
    InterlockedExchange(&sprint_auto, 0);
    hos_input_clear_toggles();
    AcquireSRWLockExclusive(&pad_bind_lock);
    for (int i = 0; i < HOS_KEY_N; i++) {
        pad_bind[i][0] = i < HOS_SW_N ? pad_default[i] : -1;   /* (the note rows and Sprint: -1, unset) */
        pad_bind[i][1] = -1;
    }
    for (int p = 0; p < 3; p++)
        for (int i = 0; i < HOS_SW_N; i++) pad_bind_p[p][i][0] = pad_default[i], pad_bind_p[p][i][1] = -1;
    ReleaseSRWLockExclusive(&pad_bind_lock);
    for (int i = 0; i < HOS_KEY_N; i++)
        for (int k = 0; k < 2; k++) InterlockedExchange(&key_bind[i][k], key_default[i][k]);
    __atomic_add_fetch(&hud_bind_generation, 1, __ATOMIC_RELEASE);
}

static int pad_code(const char *text) {
    char *end;
    const long code = strtol(text, &end, 10);
    return end != text && code >= 0 && code < HOS_PAD_N ? (int)code : -1;
}

static void binds_load(void) {
    static volatile LONG state;   /* 0 not read, 1 being read, 2 read */
    if (state == 2) return;
    if (InterlockedCompareExchange(&state, 1, 0) != 0) {
        while (state != 2) Sleep(0);
        return;
    }
    binds_default();
    FILE *f = fopen(hos_options_file(), "r");   /* (host/options_path.c) */
    int changed = 0;
    if (f) {
        char line[256];
        int version = 0, had_keys = 0, walk_named = 0;   /* (options_version: 3 since the mouse's buttons are bindings) */
        while (fgets(line, sizeof line, f)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            if (!strcmp(line, "options_version")) version = atoi(eq + 1);
            if (!strcmp(line, "sprint")) InterlockedExchange(&sprint_on, atoi(eq + 1) > 0);
            if (!strcmp(line, "sprint_auto_bind")) {
                const long flags = strtol(eq + 1, NULL, 10);
                if (flags >= 0 && flags < ((HOS_PAD_N + 1) << HOS_SPRINT_AUTO_LS_SHIFT))
                    InterlockedExchange(&sprint_auto, (LONG)flags);
            }
            if (!strcmp(line, "keyboard_player")) {
                const int v = atoi(eq + 1);
                InterlockedExchange(&kb_player, v >= 0 && v <= 3 ? v : 0);
                continue;
            }
            if (!strncmp(line, "player_pad", 10) && line[10] >= '1' && line[10] <= '4' && !line[11]) {   /* (the pad that player has, by name) */
                char *nm = eq + 1;
                nm[strcspn(nm, "\r\n")] = 0;
                hos_sdl_player_pad(line[10] - '1', nm);
                continue;
            }
            if (!strncmp(line, "pad", 3) && line[3] >= '2' && line[3] <= '4' && line[4] == '_') {   /* (Wondershot: player 2 to 4) */
                for (int i = 0; i < HOS_SW_N; i++) {
                    if (strcmp(line + 5, bind_names[i])) continue;
                    const char *comma = strchr(eq + 1, ',');
                    pad_bind_p[line[3] - '2'][i][0] = pad_code(eq + 1);
                    pad_bind_p[line[3] - '2'][i][1] = comma ? pad_code(comma + 1) : -1;
                    changed++;
                }
                continue;
            }
            const int pad = !strncmp(line, "pad_", 4), keys = !strncmp(line, "key_", 4);
            had_keys |= keys;
            for (int i = 0; (pad || keys) && i < HOS_KEY_N; i++) {
                if (strcmp(line + 4, bind_names[i]) || (pad && !has_pad(i))) continue;
                changed++;
                const char *comma = strchr(eq + 1, ',');
                walk_named |= keys && i == HOS_KEY_WALK;
                if (pad) {
                    pad_bind[i][0] = pad_code(eq + 1);
                    pad_bind[i][1] = comma ? pad_code(comma + 1) : -1;
                } else {
                    const int a = atoi(eq + 1), b = comma ? atoi(comma + 1) : 0;
                    key_bind[i][0] = a > 0 && a < 256 ? a : 0;
                    key_bind[i][1] = b > 0 && b < 256 ? b : 0;
                }
            }
        }
        fclose(f);
        /* An options file from before version 3 wrote key_y and key_zl without the mouse's buttons, which pressed Y and ZL
           by themselves then: they go into the second slot when it is empty and no other control has them */
        if (version < 3 && had_keys) {
            static const int mouse_to[2][2] = {{HOS_SW_Y, VK_LBUTTON}, {HOS_SW_ZL, VK_RBUTTON}};
            for (int m = 0; m < 2; m++) {
                int taken = 0;
                for (int i = 0; i < HOS_KEY_N; i++)
                    for (int k = 0; k < 2; k++) taken |= key_bind[i][k] == mouse_to[m][1];
                if (!taken && !key_bind[mouse_to[m][0]][1]) key_bind[mouse_to[m][0]][1] = mouse_to[m][1];
            }
        }
        /* A file from before the Walk control: its default key (Caps Lock) stays off when the file gives it to another
           control, which kept it alone before */
        if (!walk_named) {
            int taken = 0;
            for (int i = 0; i < HOS_KEY_N; i++)
                for (int k = 0; k < 2; k++) taken |= i != HOS_KEY_WALK && key_bind[i][k] == key_default[HOS_KEY_WALK][0];
            if (taken) {
                key_bind[HOS_KEY_WALK][0] = 0;
                hos_log("hid: no Walk key: longshot_options.ini gives its default key (%d) to another control",
                        key_default[HOS_KEY_WALK][0]);
            }
        }
    }
    if (changed) hos_log("hid: %d controls from wonder_options.ini", changed);
    InterlockedExchange(&state, 2);
}
/* Validate saved provenance against the actual slots, including changes made by binding swaps. */
static int sprint_auto_valid(int flags) {
    if (key_bind[HOS_KEY_SPRINT][0] != VK_SHIFT) flags &= ~HOS_SPRINT_AUTO_KEY;
    /* (B's move stands on its own: B goes back to Shift while B is still on V and no control the player chose has Shift,
       Sprint's own automatic Shift aside; Sprint rebound to another key leaves B's move the layout's) */
    if (key_bind[HOS_SW_B][0] != 'V') flags &= ~HOS_SPRINT_AUTO_B;
    for (int i = 0; i < HOS_KEY_N && (flags & HOS_SPRINT_AUTO_B); i++)
        for (int k = 0; k < 2; k++)
            if (key_bind[i][k] == VK_SHIFT && !(i == HOS_KEY_SPRINT && k == 0 && (flags & HOS_SPRINT_AUTO_KEY)))
                flags &= ~HOS_SPRINT_AUTO_B;
    AcquireSRWLockShared(&pad_bind_lock);
    const int alternate = (flags >> HOS_SPRINT_AUTO_LS_SHIFT) - 1;
    if (alternate >= HOS_PAD_N || alternate == HOS_PAD_LSTICK || pad_bind[HOS_KEY_SPRINT][0] != HOS_PAD_LSTICK ||
        pad_bind[HOS_SW_LS][0] != alternate || pad_bind[HOS_SW_LS][1] != -1)
        flags &= HOS_SPRINT_AUTO_KEY | HOS_SPRINT_AUTO_B;
    ReleaseSRWLockShared(&pad_bind_lock);
    return (flags & HOS_SPRINT_AUTO_PAD) ? flags : flags & (HOS_SPRINT_AUTO_KEY | HOS_SPRINT_AUTO_B);
}
int hos_binding(int set, int button, int slot) {
    binds_load();
    if (set == HOS_BIND_KB_PLAYER) return (int)kb_player;
    if (set == HOS_BIND_PAD_SOURCE) {   /* (player button's pad: its place in the pads' list + 1, 0 Auto) */
        char want[128], nm[128];
        if (button < 0 || button > 3 || !hos_sdl_player_wanted(button, want, sizeof want)) return 0;
        for (int i = 0; hos_sdl_pad_info(i, nm, sizeof nm, NULL); i++)
            if (!strcmp(nm, want)) return i + 1;
        return 0;
    }
    if (set >= HOS_BIND_PAD_P2 && set <= HOS_BIND_PAD_P4) {   /* (Wondershot) another player's pad */
        if (button < 0 || button >= HOS_SW_N || slot < 0 || slot > 1) return -1;
        AcquireSRWLockShared(&pad_bind_lock);
        const int code = pad_bind_p[set - HOS_BIND_PAD_P2][button][slot];
        ReleaseSRWLockShared(&pad_bind_lock);
        return code;
    }
    if (set == HOS_BIND_SPRINT_AUTO) return sprint_auto_valid((int)sprint_auto);
    if (set == HOS_BIND_SPRINT_ON) return (int)__atomic_load_n(&sprint_on, __ATOMIC_ACQUIRE);
    if (set == HOS_BIND_SPRINT_TOGGLE) return (int)__atomic_load_n(&sprint_toggle_mode, __ATOMIC_ACQUIRE);
    if (button < 0 || button >= HOS_KEY_N || slot < 0 || slot > 1)
        return set == HOS_BIND_PAD ? -1 : 0;
    if (set != HOS_BIND_PAD) return (int)key_bind[button][slot];
    AcquireSRWLockShared(&pad_bind_lock);
    const int code = pad_bind[button][slot];
    ReleaseSRWLockShared(&pad_bind_lock);
    return code;
}
/* A gamepad input already bound to a slot trades places with the input being replaced; into an empty slot it is
   taken only from a button that keeps another gamepad input (no button left without one). A key moved to a slot
   is taken from the others. The ocarina's note rows are outside both rules: they take nothing and are not taken
   from, so one input can be a note and its other control at once (the note wait consumes it as a note, oc_notes) */
static void bind_one(int set, int button, int slot, int code) {
    binds_load();
    if (set == HOS_BIND_SPRINT_AUTO) {
        InterlockedExchange(&sprint_auto, sprint_auto_valid(code));
        return;
    }
    if (set == HOS_BIND_SPRINT_ON) {
        InterlockedExchange(&sprint_on, code != 0);
        if (!code) InterlockedExchange(&sprint_reset_pending, 1);
        return;
    }
    if (set == HOS_BIND_SPRINT_TOGGLE) {
        InterlockedExchange(&sprint_toggle_mode, code != 0);
        return;
    }
    if (button < 0) {
        binds_default();
        return;
    }
    if (button >= HOS_KEY_N || slot < 0 || slot > 1) return;
    if (set == HOS_BIND_PAD) {
        if (!has_pad(button) || code < -1 || code >= HOS_PAD_N) return;
        AcquireSRWLockExclusive(&pad_bind_lock);
        if (pad_swaps(button)) {   /* (among the Switch's buttons and Sprint: the slot rules; the note rows keep theirs) */
            const int old = pad_bind[button][slot];
            if (code >= 0 && code != old) {
                /* (the input taken from where it is: it gets the replaced input; with none (an empty Input 2), its own
                   other input moves into its Input 1; a button it is the only gamepad input of keeps it, and nothing changes) */
                for (int i = 0; i < HOS_KEY_N; i++)
                    for (int k = 0; k < 2; k++)
                        if (pad_swaps(i) && pad_bind[i][k] == code && old < 0 && pad_bind[i][1 - k] < 0) {
                            ReleaseSRWLockExclusive(&pad_bind_lock);
                            return;
                        }
                for (int i = 0; i < HOS_KEY_N; i++)
                    for (int k = 0; k < 2; k++)
                        if (pad_swaps(i) && pad_bind[i][k] == code) {
                            if (old >= 0) pad_bind[i][k] = old;
                            else if (k == 0) pad_bind[i][0] = pad_bind[i][1], pad_bind[i][1] = -1;
                            else pad_bind[i][1] = -1;
                        }
            }
        }
        pad_bind[button][slot] = code;
        ReleaseSRWLockExclusive(&pad_bind_lock);
    } else {
        if (code < 0 || code > 255) return;
        if (is_note_row(button) && is_mouse_vk(code)) return;   /* (a note is a key or a pad button, never a mouse click) */
        if (!is_note_row(button) && button != HOS_KEY_TOGGLE_HUD)
            for (int i = 0; i < HOS_KEY_N; i++)
                if (!is_note_row(i) && i != HOS_KEY_TOGGLE_HUD)
                    for (int k = 0; k < 2; k++)
                        if (code && key_bind[i][k] == code) InterlockedExchange(&key_bind[i][k], 0);
        InterlockedExchange(&key_bind[button][slot], code);
    }
    int flags = sprint_auto_valid((int)sprint_auto);
    /* An explicit edit owns the slot even if its value did not change. */
    if (set == HOS_BIND_PAD && (button == HOS_KEY_SPRINT || button == HOS_SW_LS))
        flags &= HOS_SPRINT_AUTO_KEY | HOS_SPRINT_AUTO_B;
    if (set == HOS_BIND_KEY && slot == 0) {
        if (button == HOS_KEY_SPRINT) flags &= ~HOS_SPRINT_AUTO_KEY;
        if (button == HOS_SW_B) flags &= ~HOS_SPRINT_AUTO_B;
    }
    InterlockedExchange(&sprint_auto, flags);
    if (button == HOS_KEY_TOGGLE_HUD) __atomic_add_fetch(&hud_bind_generation, 1, __ATOMIC_RELEASE);
    hos_input_clear_toggles();
}

/* (Wondershot) a player's pad binding set, with the same rules as player 1's: an input already bound trades places with the one
   replaced, and into an empty slot it is taken only from a button that keeps another; button -1: the player's defaults */
static void bind_player(int pl, int button, int slot, int code) {
    if (button < 0) {
        AcquireSRWLockExclusive(&pad_bind_lock);
        for (int i = 0; i < HOS_SW_N; i++) pad_bind_p[pl][i][0] = pad_default[i], pad_bind_p[pl][i][1] = -1;
        ReleaseSRWLockExclusive(&pad_bind_lock);
        return;
    }
    if (button >= HOS_SW_N || slot < 0 || slot > 1 || code < -1 || code >= HOS_PAD_N) return;
    AcquireSRWLockExclusive(&pad_bind_lock);
    int(*t)[2] = pad_bind_p[pl];
    const int old = t[button][slot];
    if (code >= 0 && code != old) {
        for (int i = 0; i < HOS_SW_N; i++)
            for (int k = 0; k < 2; k++)
                if (t[i][k] == code && old < 0 && t[i][1 - k] < 0) {
                    ReleaseSRWLockExclusive(&pad_bind_lock);
                    return;
                }
        for (int i = 0; i < HOS_SW_N; i++)
            for (int k = 0; k < 2; k++)
                if (t[i][k] == code) {
                    if (old >= 0) t[i][k] = old;
                    else if (k == 0) t[i][0] = t[i][1], t[i][1] = -1;
                    else t[i][1] = -1;
                }
    }
    t[button][slot] = code;
    ReleaseSRWLockExclusive(&pad_bind_lock);
}

void hos_bind(int set, int button, int slot, int code) {
    binds_load();
    if (set == HOS_BIND_KB_PLAYER) {
        InterlockedExchange(&kb_player, code >= 0 && code <= 3 ? code : 0);
        hos_input_clear_toggles();
        return;
    }
    if (set == HOS_BIND_PAD_SOURCE) {   /* (player button: the code'th pad of the list, 0 Auto) */
        char nm[128] = "";
        if (button >= 0 && button <= 3) {
            if (code > 0) hos_sdl_pad_info(code - 1, nm, sizeof nm, NULL);
            hos_sdl_player_pad(button, code > 0 ? nm : "");
        }
        return;
    }
    if (set >= HOS_BIND_PAD_P2 && set <= HOS_BIND_PAD_P4) {
        bind_player(set - HOS_BIND_PAD_P2, button, slot, code);
        return;
    }
    if (set == HOS_BIND_SPRINT_BEGIN) {
        AcquireSRWLockExclusive(&input_bind_lock);
        sprint_layout_update = 1;
        return;
    }
    if (!sprint_layout_update) AcquireSRWLockExclusive(&input_bind_lock);
    bind_one(set, button, slot, code);
    if (sprint_layout_update) {
        if (set == HOS_BIND_SPRINT_ON) {
            sprint_layout_update = 0;
            ReleaseSRWLockExclusive(&input_bind_lock);
        }
    } else ReleaseSRWLockExclusive(&input_bind_lock);
}

/* The shortcut owns its physical inputs. Keep the other assignments so clearing the shortcut restores them.
   Call with pad_bind_lock held. */
static uint64_t hud_pad_mask(void) {
    const int a = sampled_pad(HOS_KEY_TOGGLE_HUD, 0), b = sampled_pad(HOS_KEY_TOGGLE_HUD, 1);
    return (a >= 0 ? 1ULL << a : 0) | (b >= 0 ? 1ULL << b : 0);
}

static uint64_t bound_pad_buttons(uint64_t raw) {
    binds_load();
    uint64_t buttons = 0;
    AcquireSRWLockShared(&pad_bind_lock);
    raw &= ~hud_pad_mask();
    for (int i = 0; i < HOS_SW_N; i++) {
        const int a = sampled_pad(i, 0), alt = sampled_pad(i, 1);
        if ((a >= 0 && (raw >> a & 1) && !(oc_consumed_pads >> a & 1)) ||
            (alt >= 0 && (raw >> alt & 1) && !(oc_consumed_pads >> alt & 1))) buttons |= 1ULL << i;
    }
    ReleaseSRWLockShared(&pad_bind_lock);
    return buttons;
}

static volatile LONG pad_raw_now;   /* the gamepads' inputs at the last read, 1 << HOS_PAD_* */
static volatile LONG pads_stick_now[4];   /* (and their sticks: HOS_INPUT_REPLAY's takeover) */
static uint64_t pad_after_menu;     /* (the pads' inputs the Insert menu had, 1 << HOS_PAD_*: each waits until let go) */
static uint64_t pad_raw_game;       /* (pads_read: the last read's inputs without the menu's Back+Start chord) */
static volatile LONG pad_raw_menu;   /* (Wondershot) every pad's inputs, whoever's they are: the Insert menu is for all the players */
uint32_t hos_pad_raw(void) { return (uint32_t)pad_raw_menu; }

/* Apply the Insert menu's Stick dead zone to each stick as a pair, for XInput and SDL.
   Keep both components outside the circle so the filter does not snap toward an axis. */
void hos_filter_stick(int16_t x, int16_t y, int zone, int32_t out[2]) {
    static const int32_t cut[6] = {7849, 1638, 3277, 4915, 6553, 9830};
    const int32_t a = x < -32767 ? -32767 : x, b = y < -32767 ? -32767 : y;
    const int32_t t = cut[(unsigned)zone < 6 ? zone : 0];
    const int active = a * a + b * b > t * t;   /* both components are clamped, so the sum fits in int32_t */
    out[0] = active ? a : 0;
    out[1] = active ? b : 0;
}

/* (Wondershot) players 2 to 4: each one's pad, read through its own controls (npad_states). raw: what the Controls page hears
   while it waits for a new input for that player */
int hos_sdl_pads_player(int player, uint64_t *buttons, int32_t stick[4]);   /* pad_sdl.c */
uint32_t hos_pad_raw_player(int player) {   /* (a player's pad's inputs held now, 1 << HOS_PAD_*) */
    uint64_t raw = 0;
    int32_t s[4] = {0};
    return player >= 0 && player < 4 && hos_sdl_pads_player(player, &raw, s) ? (uint32_t)raw : 0;
}
static uint64_t bound_pad_buttons_p(int table, uint64_t raw) {
    uint64_t buttons = 0;
    AcquireSRWLockShared(&pad_bind_lock);
    for (int i = 0; i < HOS_SW_N; i++) {
        const int a = pad_bind_p[table][i][0], alt = pad_bind_p[table][i][1];
        if ((a >= 0 && (raw >> a & 1)) || (alt >= 0 && (raw >> alt & 1))) buttons |= 1ULL << i;
    }
    ReleaseSRWLockShared(&pad_bind_lock);
    return buttons;
}
/* player pl (0 to 3, not the keyboard's) has a pad: its buttons through its controls, and its sticks; 0 with none. raw: its
   inputs held, 1 << HOS_PAD_* (player_menu_gate) */
static int player_read(int pl, uint64_t *raw, uint64_t *buttons, int32_t stick[4]) {
    int32_t s[4] = {0};
    *raw = 0;
    if (!hos_sdl_pads_player(pl, raw, s)) return 0;
    *buttons = bound_pad_buttons_p(role_table(pl), *raw);
    memcpy(stick, s, sizeof s);
    return 1;
}
/* (Wondershot) the other players' pads as read_input's pad block takes the keyboard's player's: while the Insert menu is open
   they are its own (the menu hears every pad: pads_read's pad_raw_menu), and after it closed each input it had waits until
   it is let go (the press that closed it never reaches the game); the others and the sticks count again at once.
   tests/test_player_pads_after_menu.py */
static uint64_t player_after_menu[4];
static int player_menu_was[4];
static void player_menu_gate(int pl, uint64_t raw, uint64_t *buttons, int32_t stick[4]) {
    const int menu = rx_option(1, 0);
    if (menu || player_menu_was[pl]) player_after_menu[pl] |= raw;   /* (the first read after the close too) */
    else player_after_menu[pl] &= raw;
    player_menu_was[pl] = menu;
    if (menu) {
        *buttons = 0;
        memset(stick, 0, 4 * sizeof *stick);
    } else if (player_after_menu[pl]) {
        *buttons = bound_pad_buttons_p(role_table(pl), raw & ~player_after_menu[pl]);
    }
}
static int player_connected(int pl) {
    uint64_t b = 0;
    int32_t s[4] = {0};
    const int on = hos_sdl_pads_player(pl, &b, s);
    static int was[4];
    if (on != was[pl]) was[pl] = on, hos_log("hid: player %d: %s", pl + 1, on ? "a controller" : "no controller");
    return on;
}
/* the players with a pad, a bit each */
uint32_t hos_players(void) {
    uint64_t b = 0;
    int32_t s[4] = {0};
    uint32_t m = 0;
    for (int p = 0; p < 4; p++) m |= (uint32_t)hos_sdl_pads_player(p, &b, s) << p;
    return m;
}

static volatile int xinput_pads_now;   /* (pads_read: the controllers XInput has, while it is polled) */
int hos_xinput_pads(void) { return xinput_pads_now; }   /* (host/prompts.c: Auto's face) */

static void pads_read(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input) {
    static int64_t next_read, retry[XUSER_MAX_COUNT];
    static int was_connected[XUSER_MAX_COUNT];
    static uint64_t cached_buttons;
    static LONG cached_hud_generation;
    static int32_t cached_stick[4];
    static int cached_deck_builtin;
    const int64_t now = hos_now_ns();
    const LONG generation = __atomic_load_n(&hud_bind_generation, __ATOMIC_ACQUIRE);
    if (now < next_read && generation == cached_hud_generation) {
        *buttons |= bound_pad_buttons(pad_raw_game);
        stick_max(stick, cached_stick);
        if (deck_builtin_input) *deck_builtin_input = cached_deck_builtin;   /* (the same poll as the buttons) */
        return;
    }
    next_read = now + 2000000;
    uint64_t raw = 0;   /* (by position: 1 << HOS_PAD_*) */
    uint64_t menu_raw = 0;   /* (Wondershot: all the pads' inputs, for the Insert menu) */
    int32_t s[4] = {0};
    int sdl_pads = 0;
    int deck_builtin = 0;   /* (the Deck's built-in controls give gameplay input: its mouse must not) */
    {   /* every controller SDL knows (DualSense, DualShock 4, Switch Pro, ...: hos/pad_sdl.c) */
        int hos_sdl_pads(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input);
        static int was;
        uint64_t all = 0;
        int32_t all_s[4] = {0};
        const int n = hos_sdl_pads(&all, all_s, &deck_builtin);
        menu_raw = all;
        /* (Wondershot) player 1 is the first pad alone, the other pads being players 2 to 4; a pad SDL has not numbered yet, or
           none: the merged pads as before */
        uint64_t mine = 0;
        int32_t mine_s[4] = {0};
        if (hos_sdl_pads_player((int)kb_player, &mine, mine_s)) {
            raw = mine;
            memcpy(s, mine_s, sizeof s);
        } else if (!hos_players()) {   /* (a pad SDL has not numbered yet: as it was) */
            raw = all;
            memcpy(s, all_s, sizeof s);
        }
        if (n != was) hos_log("hid: %d controller%s through SDL", n, n == 1 ? "" : "s");
        was = n;
        sdl_pads = n;
    }
#ifdef __EMSCRIPTEN__
    xinput_get = XInputGetState;
#endif
    /* Polling XInput alongside SDL causes double-reads and conflicting button mappings when Steam Input
       or controller wrappers emulate an XInput controller for a pad SDL is already reading.
       Only poll XInput when SDL has no open controllers, unless HOS_XINPUT=1 is explicitly requested. */
    static int poll_xinput_env = -1;
    if (poll_xinput_env < 0) poll_xinput_env = env_on("HOS_XINPUT");
    if (!sdl_pads || poll_xinput_env) {
        if (!xinput_get) {
            static int64_t load_retry;
            if (now >= load_retry) {
                load_retry = now + 5000000000LL;
#ifdef _WIN32   /* (longshot: System32's, not one beside the game, in the current folder or on PATH) */
                HMODULE x = LoadLibraryExA("xinput1_4.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (!x) x = LoadLibraryExA("xinput9_1_0.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
                HMODULE x = LoadLibraryA("xinput1_4.dll");
                if (!x) x = LoadLibraryA("xinput9_1_0.dll");
#endif
                if (x) xinput_get = (XInputGetStateFn)GetProcAddress(x, "XInputGetState");
            }
        }
        static const struct { WORD x; int b; } map[] = {
            {XINPUT_GAMEPAD_A, HOS_PAD_SOUTH}, {XINPUT_GAMEPAD_B, HOS_PAD_EAST}, {XINPUT_GAMEPAD_X, HOS_PAD_WEST},
            {XINPUT_GAMEPAD_Y, HOS_PAD_NORTH}, {XINPUT_GAMEPAD_LEFT_THUMB, HOS_PAD_LSTICK},
            {XINPUT_GAMEPAD_RIGHT_THUMB, HOS_PAD_RSTICK}, {XINPUT_GAMEPAD_LEFT_SHOULDER, HOS_PAD_LSHOULDER},
            {XINPUT_GAMEPAD_RIGHT_SHOULDER, HOS_PAD_RSHOULDER}, {XINPUT_GAMEPAD_START, HOS_PAD_START},
            {XINPUT_GAMEPAD_BACK, HOS_PAD_BACK}, {XINPUT_GAMEPAD_DPAD_LEFT, HOS_PAD_LEFT},
            {XINPUT_GAMEPAD_DPAD_UP, HOS_PAD_UP}, {XINPUT_GAMEPAD_DPAD_RIGHT, HOS_PAD_RIGHT},
            {XINPUT_GAMEPAD_DPAD_DOWN, HOS_PAD_DOWN}};
        for (int p = 0; p < XUSER_MAX_COUNT && xinput_get; p++) {
            if (now < retry[p]) continue;
            XINPUT_STATE xs;
            if (xinput_get((DWORD)p, &xs) != ERROR_SUCCESS) {
                if (was_connected[p]) hos_log("hid: controller %d disconnected", p);
                was_connected[p] = 0;
                int any = 0;
                for (int q = 0; q < XUSER_MAX_COUNT; q++) any |= was_connected[q];
                xinput_pads_now = any;
                retry[p] = now + 1000000000LL;
                continue;
            }
            if (!was_connected[p]) hos_log("hid: controller %d connected", p);
            was_connected[p] = 1;
            xinput_pads_now = 1;
            const WORD w = xs.Gamepad.wButtons;
            for (unsigned i = 0; i < sizeof map / sizeof *map; i++)
                if (w & map[i].x) raw |= 1ULL << map[i].b;
            if (xs.Gamepad.bLeftTrigger > 64) raw |= 1ULL << HOS_PAD_LTRIGGER;
            if (xs.Gamepad.bRightTrigger > 64) raw |= 1ULL << HOS_PAD_RTRIGGER;
            const int16_t thumb[4] = {xs.Gamepad.sThumbLX, xs.Gamepad.sThumbLY, xs.Gamepad.sThumbRX, xs.Gamepad.sThumbRY};
            int32_t v[4];
            int rx_option(int id, int otherwise);
            const int zone = rx_option(11, 0);   /* (the menu's Stick dead zone) */
            hos_filter_stick(thumb[0], thumb[1], zone, v);
            hos_filter_stick(thumb[2], thumb[3], zone, v + 2);
            if (rx_option(16, 0)) v[2] = -v[2];
            if (rx_option(17, 0)) v[3] = -v[3];
            stick_max(s, v);
        }
    }
    InterlockedExchange(&pad_raw_now, (LONG)raw);
    InterlockedExchange(&pad_raw_menu, (LONG)(menu_raw | raw));
    /* Back and Start together open the Insert menu (gpu/vk/vk_menu.cpp, for pads whose Home button the system
       keeps): they reach the game only one at a time */
    const uint64_t chord = 1ULL << HOS_PAD_BACK | 1ULL << HOS_PAD_START;
    if ((raw & chord) == chord) raw &= ~chord;
    pad_raw_game = raw;
    memcpy(cached_stick, s, sizeof s);
    for (int k = 0; k < 4; k++) InterlockedExchange(&pads_stick_now[k], (LONG)s[k]);   /* (the replay's takeover check) */
    cached_hud_generation = generation;
    cached_buttons = bound_pad_buttons(raw);
    cached_deck_builtin = deck_builtin;
    if (deck_builtin_input) *deck_builtin_input = deck_builtin;
    *buttons |= cached_buttons;
    stick_max(stick, s);
}

/* Whether the controllers count while another window is in front: HOS_INPUT_BACKGROUND=1 or 0 decides when it is set,
   otherwise the Insert menu's "Controller in background" row */
static int pads_in_background(const char *env, int menu) {
    return env ? !env_value_off(env) : menu != 0;
}

/* (longshot) Whether a pad's motion counts: when its buttons do, with the game's window in front, or behind another
   window when the player asked for the pads there. Otherwise GetSixAxisSensorStates hands out the pad at rest, so a
   gyro moved while the player is in another window does not turn the camera. tests/test_motion_background.py */
static int motion_counts(int front, const char *env, int menu) {
    return front || pads_in_background(env, menu);
}

#ifndef VK_XBUTTON1
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06
#endif
/* A mouse button counts only while the mouse is captured, and one held when the capture began only after it was let go
   (the click that captures never reaches the game). menu: one of the game's menus has the mouse (host/display.c
   hos_mouse_in_game_menu; Windows). Its left, right and middle buttons are that menu's clicks there; the side buttons
   are no menu's, so they stay their controls' as a key does (Mouse 4 on A must confirm in the text box's choices) */
static int mouse_vk_slot(int vk) {
    return vk == VK_LBUTTON ? 0 : vk == VK_RBUTTON ? 1 : vk == VK_MBUTTON ? 2 : vk == VK_XBUTTON1 ? 3 : vk == VK_XBUTTON2 ? 4 : -1;
}
static int mouse_armed[5];
static void mouse_buttons_arm(int captured, int menu) {   /* (once a read) */
    static const int vks[5] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    for (int i = 0; i < 5; i++) mouse_armed[i] = (captured || (menu && i >= 3)) && (mouse_armed[i] || !key(vks[i]));
}
/* whether a control's key is down: a key always (kmap_down: not Enter with Alt), a mouse button only with mouse (the
   mouse captured or a game menu's, and the button armed) */
static int bound_down(int i, int mouse) {
    for (int k = 0; k < 2; k++) {
        const int vk = sampled_key(i, k);
        if (vk <= 0) continue;
        if (i != HOS_KEY_TOGGLE_HUD &&
            (oc_consumed_keys[vk] || vk == sampled_key(HOS_KEY_TOGGLE_HUD, 0) || vk == sampled_key(HOS_KEY_TOGGLE_HUD, 1)))
            continue;
        const int m = mouse_vk_slot(vk);
        if (m >= 0 ? mouse && mouse_armed[m] && key(vk) : kmap_down(vk, key)) return 1;
    }
    return 0;
}

static uint64_t flight_input;
static uint64_t free_camera_axes;
static int free_camera_height;
static int move_stick_held;   /* (the left stick pushed as the game got it: hos_move_stick_held) */
static int sprint_now;   /* (Sprint as read_input last read it, SPRINT_KEY | SPRINT_PAD: sprint_step's) */
enum { SPRINT_KEY = 1, SPRINT_PAD = 2 };

/* Sprint's gamepad input held at the last read of the pads (pad_raw_now): SPRINT_PAD. (Not an input the HUD shortcut
   has: the shortcut owns its inputs, as in bound_pad_buttons) */
static int pad_sprint_down(void) {
    int down = 0;
    AcquireSRWLockShared(&pad_bind_lock);
    const uint64_t raw = (uint64_t)(uint32_t)pad_raw_now & ~(pad_after_menu | hud_pad_mask());
    for (int k = 0; k < 2; k++) {
        const int p = sampled_pad(HOS_KEY_SPRINT, k);
        down |= p >= 0 && p < HOS_PAD_N && (raw >> p & 1);
    }
    ReleaseSRWLockShared(&pad_bind_lock);
    return down ? SPRINT_PAD : 0;
}

/* Sprint: the game's run is A held while Link moves, but A pressed while he moves is a roll, and A pressed in front of
   someone or something talks, opens or picks up. So Sprint holds A, and while it is Sprint that holds it
   hos_sprint_press_mask is A's bit: nx2/oot_patches.py patch_sprint_press leaves that bit out of what the game's
   controllers count as pressed this frame. The game sees A held, its run, and never pressed: no roll, no action. Its key
   (Shift) and its gamepad input (the left stick's press) run only while they are held: let go, and Link moves as he does
   without Sprint. The player's own A while it runs is theirs:
   A is held already then, so as it goes down Sprint lets go of A for SPRINT_ROLL_GAP_MS (at least one game frame) and
   holds it again with the mask 0: the game sees A pressed, the player's roll (or talk, open, pick up). The mask stays 0
   while their A is down and for SPRINT_ROLL_GAP_MS after the gap, so a tap shorter than the gap still counts.
   held: SPRINT_KEY | SPRINT_PAD as read now; steered: the left stick pushed; paused: the menu open, or the ocarina waiting
   for a note (A is a note there and the stick bends its pitch), where Sprint holds nothing; now: hos_now_ns. */
/* Sprint's Toggle (the Controls page's Toggle column for Sprint, HOS_OPT_SPRINT_TOGGLE): toggle on, a press of its key or
   button (held going from 0 to not 0) starts Sprint and the next ends it; reset ends it, and a press still held across the
   reset does not start it again. Toggle off: held as it is. The result is sprint_step's held */
static int sprint_toggle_step(int held, int toggle, int reset, int suppressed) {
    static int latched, was, blocked;
    const int down = held != 0;
    if (!toggle) latched = 0;
    if (reset) latched = 0, blocked = 1;
    if (suppressed) blocked = 1;
    else if (!down) blocked = 0;
    if (toggle && !reset && !suppressed && !blocked && down && !was) latched = !latched;
    was = down;
    return suppressed ? 0 : toggle ? (latched ? SPRINT_KEY : 0) : held;
}

volatile uint32_t hos_sprint_press_mask;
#define SPRINT_ROLL_GAP_MS 50   /* (A let go as the player's own A goes down mid-sprint: a frame at 20 fps) */
static void sprint_step(uint64_t *buttons, int held, int steered, int paused, int64_t now, int injected) {
    static int running, own_was, pending, pending_injected;
    static int64_t gap_until, owed_until;
    const int want = steered && !paused && (held & (SPRINT_KEY | SPRINT_PAD));   /* (only while held) */
    const int own = (int)(*buttons >> B_A & 1);   /* (the player's own A: the pads', the keys', a script's) */
    const int own_down = own && !own_was;
    own_was = own;
    if (paused) {
        if (paused != 2) running = 0;   /* (exclusive handoff keeps the last emitted A for a new tap) */
        if (paused != 2 || !pending_injected) pending = 0, gap_until = 0;
        owed_until = 0;
        __atomic_store_n(&hos_sprint_press_mask, 0, __ATOMIC_RELAXED);
        return;
    }
    if (running && own_down) {   /* (theirs going down while Sprint held A, even if Sprint is released now) */
        gap_until = now + (int64_t)SPRINT_ROLL_GAP_MS * 1000000;
        pending = 1, pending_injected = injected;
    }
    if (pending && injected) pending_injected = 1;   /* (an injected A can join a physical tap's gap) */
    running = 0;
    if (pending && now < gap_until) {
        *buttons &= ~(1ULL << B_A);
        __atomic_store_n(&hos_sprint_press_mask, 0, __ATOMIC_RELAXED);
        return;
    }
    if (pending) {
        pending = 0;
        owed_until = now + (int64_t)SPRINT_ROLL_GAP_MS * 1000000;
    }
    if (!want && now >= owed_until) {
        __atomic_store_n(&hos_sprint_press_mask, 0, __ATOMIC_RELAXED);
        return;
    }
    __atomic_store_n(&hos_sprint_press_mask, own || now < owed_until ? 0u : 1u, __ATOMIC_RELAXED);
    *buttons |= 1ULL << B_A;
    running = !own;   /* A was supplied here, even while a previous tap is owed */
}

uint64_t hos_flight_input(void) {
    return __atomic_load_n(&flight_input, __ATOMIC_RELAXED);
}

/* The left stick as the game got it is pushed (the Debug tab's Movement speed scales Link only while the player steers him: not a
   scene's walk) */
int hos_move_stick_held(void) { return __atomic_load_n(&move_stick_held, __ATOMIC_RELAXED); }

uint64_t hos_free_camera_input(int *height) {
    *height = __atomic_load_n(&free_camera_height, __ATOMIC_RELAXED);
    return __atomic_load_n(&free_camera_axes, __ATOMIC_RELAXED);
}

static int flight_jump_shortcut(uint64_t *buttons, int mode, int menu_open, int free_camera) {
    int hos_oot_flight_shortcut_ready(void);
    static int64_t first_press;
    static int held, consume_jump;
    const uint64_t jump = 1ULL << B_B;
    const int down = !!(*buttons & jump);
    if (mode < 0 || menu_open || free_camera || !hos_oot_flight_shortcut_ready() || !game_in_front()) {
        first_press = 0;
        held = 1;
        consume_jump = 0;
        return mode > 0;
    }
    if (down && !held) {
        const int64_t now = hos_now_ns();
        if (first_press && now - first_press <= 300000000) {
            mode = !mode;
            rx_option_set(HOS_OPT_CHEAT_FLIGHT, mode);
            mode = rx_option(HOS_OPT_CHEAT_FLIGHT, -1);
            first_press = 0;
            consume_jump = mode == 0;
        } else {
            first_press = now;
        }
    } else if (!down) {
        consume_jump = 0;
    }
    held = down;
    if (consume_jump) *buttons &= ~jump;
    return mode > 0;
}

/* Menu, capture, focus and rebinding can all hand back an already-held shortcut. Wait for release before toggling. */
static void hud_shortcut(int readable, int mouse) {
    static LONG last_generation;
    static int armed;
    if (!readable) {
        armed = 0;
        return;
    }
    const LONG generation = __atomic_load_n(&hud_bind_generation, __ATOMIC_ACQUIRE);
    int pad_down = 0;
    if (pad_raw_game) {
        AcquireSRWLockShared(&pad_bind_lock);
        pad_down = (pad_raw_game & hud_pad_mask()) != 0;
        ReleaseSRWLockShared(&pad_bind_lock);
    }
    const int down = pad_down || bound_down(HOS_KEY_TOGGLE_HUD, mouse);
    if (down && armed && generation == last_generation) {
        void hos_gameplay_hud_toggle(void);
        hos_gameplay_hud_toggle();
    }
    armed = !down;
    last_generation = generation;
}

/* (the ocarina's note layer, rebuilt every read_input(): the note rows' held state, then their inputs marked consumed) */
static void oc_notes(void) {
    binds_load();
    int wait = hos_oc_wait;
    /* (a wait nobody ticks is not a wait: an action a pause cancelled must not keep eating the shared keys) */
    if (wait == 1) {
        static uint64_t last_beat;
        static int64_t beat_ns;
        const uint64_t beat = hos_oc_beat;
        const int64_t now = hos_now_ns();
        if (beat != last_beat) last_beat = beat, beat_ns = now;
        else if (now - beat_ns > 500000000LL) wait = hos_oc_wait = 0;
    }
    static int last_wait;
    if (wait != last_wait) {
        last_wait = wait;
        hos_log("oc: the note wait turned %s (the action's kind %d)",
                wait == 1 ? "on (buttons)" : wait == 2 ? "on (another way)" : "off", hos_oc_last_kind);
    }
    memset(oc_consumed_keys, 0, sizeof oc_consumed_keys);
    oc_consumed_pads = 0;
    uint64_t bits = 0;
    if (wait != 1) {
        hos_oc_note_bits = 0;
        return;
    }
    AcquireSRWLockShared(&pad_bind_lock);
    const uint64_t raw = pad_raw_now & ~(pad_after_menu | hud_pad_mask());
    for (int i = 0; i < 5; i++) {
        const int row = HOS_KEY_OC_NOTE_L + i;
        int held = bound_down(row, 0);
        for (int k = 0; k < 2 && !held; k++)
            if (sampled_pad(row, k) >= 0 && (raw >> sampled_pad(row, k) & 1)) held = 1;
        if (held) bits |= 1ULL << i;
    }
    for (int i = 0; i < 5; i++) {
        const int row = HOS_KEY_OC_NOTE_L + i;
        for (int k = 0; k < 2; k++) {
            if (sampled_pad(row, k) >= 0) oc_consumed_pads |= 1ULL << sampled_pad(row, k);
            const int vk = sampled_key(row, k);
            if (vk > 0 && mouse_vk_slot(vk) < 0) oc_consumed_keys[vk] = 1;
        }
    }
    ReleaseSRWLockShared(&pad_bind_lock);
    hos_oc_note_bits = bits;
}

/* (npad_states writes the game's one merged word: during a button wait its five note buttons are the note controls) */
static uint64_t oc_pad_word(uint64_t buttons) {
    if (hos_oc_wait != 1) return buttons;
    /* (no notes where read_input gives the game no player input either: menu open, background; the pads' inputs
       still held after the menu are left out in oc_notes) */
    if (rx_option(1, 0) || !game_in_front()) return buttons;
    static const uint64_t note_to[5] = {1ULL << HOS_SW_L, 1ULL << HOS_SW_R, 1ULL << HOS_SW_A,
                                        1ULL << HOS_SW_Y, 1ULL << HOS_SW_X};
    uint64_t w = buttons;
    AcquireSRWLockShared(&pad_bind_lock);
    for (int i = 0; i < 5; i++) {
        const int row = HOS_KEY_OC_NOTE_L + i;
        if (sampled_pad(row, 0) < 0 && sampled_pad(row, 1) < 0 && !sampled_key(row, 0) && !sampled_key(row, 1))
            continue;   /* (unset: that button plays on) */
        /* (kind 2, the song lesson, teaches the game's own note buttons: the remap adds to them, never replaces) */
        if (hos_oc_last_kind != 2) w &= ~note_to[i];
        if (hos_oc_note_bits & (1ULL << i)) w |= note_to[i];
    }
    ReleaseSRWLockShared(&pad_bind_lock);
    return w;
}

/* (longshot) Walking on the keyboard. The movement keys push the left stick to its edge, so on the keyboard Link always
   ran. While the Walk control's key is held (Caps Lock unless the Controls page changes it), or with the Controls tab's
   Walk mode on Toggle from one press of it to the next, they tilt it to the Walk speed row's share of the way instead,
   where the game walks him (move_keys_stick). Only the movement keys: the camera keys, the mouse, the controllers and
   scripted input keep their tilt. down: the key now; readable 0 while the keys are not the game's (the Insert menu
   open, the window behind another one): a key held as they come back counts only after its release, so the press that
   closed the menu or the one Alt+Tab ended with does not switch walking. Returns whether Link walks now */
static int walk_held(int down, int readable, int toggle) {
    static int was_down = 1, on;   /* (a key held at the first read counts only after its release) */
    if (!toggle) on = 0;   /* (also Hold chosen in the Insert menu) */
    if (!readable) {
        was_down = 1;
        return toggle && on;
    }
    if (toggle && down && !was_down) on = !on, hos_log("hid: walking %s (Walk mode Toggle)", on ? "on" : "off");
    was_down = down;
    return toggle ? on : down;
}
/* The Walk speed row (HOS_OPT_WALK_SPEED): 15 to 90 percent of the stick's way; anything else (no Vulkan renderer's menu to
   ask) the row's default. Measured in Kokiri Forest: Link walks his slowest (1.03 m/s) at 15% and below, his walk's top
   speed (1.47 m/s) from 45% to 50%; from 55% he speeds up into a jog, at full tilt he runs at 4.5 m/s */
enum { WALK_SPEED_DEFAULT = 45 };
static int walk_percent(int v) { return v >= 15 && v <= 90 ? v : WALK_SPEED_DEFAULT; }
/* The movement keys' left stick, x and y -1, 0 or 1 (right, up): at its edge, or while Link walks (percent, 0: he does not)
   that share of the way, a diagonal by its length (1/sqrt(2) a side, 7071/10000), so that he walks that way too. The
   first tilt at each share is logged */
static void move_keys_stick(int x, int y, int percent, int32_t out[2]) {
    const int32_t tilt = percent ? (int32_t)(32767LL * percent * (x && y ? 7071 : 10000) / 1000000) : 32767;
    out[0] = x * tilt, out[1] = y * tilt;
    static int logged;
    if (percent && (x || y) && percent != logged)
        logged = percent, hos_log("hid: walking: the movement keys tilt the left stick to %d%% (%d, %d)", percent, out[0], out[1]);
}

/* *taps: the host's own presses (hos_hid_tap), apart from the rest */
static void read_input(uint64_t *buttons, uint64_t *taps, int32_t stick[4]) {
    *buttons = *taps = 0;
    memset(stick, 0, 4 * sizeof *stick);
    sprint_now = 0;
    sprint_excluded = 0;
    input_in_front = 0;
    scripted_input(buttons, taps, stick);
    injected_buttons = *buttons | *taps;
    binds_load();
    AcquireSRWLockShared(&input_bind_lock);
    sprint_frame = (int)__atomic_load_n(&sprint_on, __ATOMIC_ACQUIRE);
    sprint_toggle_frame = (int)__atomic_load_n(&sprint_toggle_mode, __ATOMIC_ACQUIRE);
    for (int i = 0; i < HOS_KEY_N; i++)
        for (int k = 0; k < 2; k++) input_keys[i][k] = (int)key_bind[i][k], input_pads[i][k] = pad_bind[i][k];
    input_snapshot_active = 1;
    ReleaseSRWLockShared(&input_bind_lock);
    void hos_mouse_native_stick(int held);
    void hos_oot_autoload_input(void);   /* (host/oot_autoload.c: the Skip title screen row's presses) */
    hos_oot_autoload_input();
    /* (longshot) HOS_CONTROL: the control bridge's presses (host/control.c); one that asked to be exclusive keeps the
       player's devices out while it lasts */
    const int control_exclusive = hos_control_input(buttons, stick);
    injected_buttons |= *buttons;
    if (control_exclusive) {
        sprint_excluded = 1;
        hud_shortcut(0, 0);
        goto done;
    }
    oc_notes();   /* (marks the note rows' inputs consumed before the pads and keys below are read) */
    /* A scripted run (a test) takes no input from the player's devices until 5 s after its last press (a variable
       left set in a shell no longer leaves the game without controls), and otherwise the pads count only
       while the game's window is in front, like the keyboard: XInput is global, so a test run in the background
       used to follow the player's pad (and pressed things in its own menus). */
    /* (longshot) The player's devices count during a script too (the user plays along in test runs):
       the presses add to theirs. HOS_INPUT_EXCLUSIVE=1: the script alone until 5 s after its last press */
    static int exclusive = -1;
    if (exclusive < 0) exclusive = env_on("HOS_INPUT_EXCLUSIVE");
    if (exclusive && npresses > 0 && script_elapsed_ms(hos_now_ns()) < script_end_ms + 5000) {
        sprint_excluded = 1;
        hud_shortcut(0, 0);
        goto done;
    }
    /* (longshot) A scripted press (HOS_INPUT_SCRIPT, HOS_INPUT_LIVE) and the control bridge's are the test's
       own: scripted_input() and hos_control_input() put them in above, so they count with the game's window behind
       another one, and a test run can drive the game on one monitor while the player works in the front window.
       HOS_INPUT_SCRIPT_BACKGROUND=1 used to skip the gate below, which let only the player's devices through: the
       keyboard (GetAsyncKeyState, whatever window is in front) and the mouse, so typing in another window reached the
       test run. The gate now holds with it set; it is only said in the log. */
    static int scripted_background = -1;
    if (scripted_background < 0) {
        scripted_background = env_on("HOS_INPUT_SCRIPT_BACKGROUND");
        if (scripted_background)
            hos_log("hid: HOS_INPUT_SCRIPT_BACKGROUND is no longer needed: scripted and control-bridge presses count with "
                    "the game's window behind another one, and the player's keyboard and mouse stay out");
    }
    input_in_front = game_in_front();
    if (!input_in_front) {   /* (the pads alone, when the player asked for them behind other windows) */
        static const char *env;
        static int looked;
        if (!looked) looked = 1, env = getenv("HOS_INPUT_BACKGROUND");
        if (pads_in_background(env, rx_option(4, 0))) pads_read(buttons, stick, NULL), sprint_now = pad_sprint_down();
        hud_shortcut(0, 0);
        walk_held(0, 0, rx_option(HOS_OPT_WALK_MODE, 0) == 1);   /* (behind: a toggled walk is kept) */
        goto done;
    }
    int deck_builtin_input = 0;   /* (longshot) the Deck's built-in controls give gameplay input: its mouse must not */
    uint64_t down = 0;   /* (the pads' buttons and the bound keys down at this read) */
    {   /* (longshot) while the Insert menu is open the pads are its own, as the keyboard is (key()), and after it
           closed each input it had waits until it is let go (the press that closed it never reaches the game); the
           others and the sticks count again at once, so one input that stays down (a worn trigger, a second pad)
           no longer keeps the rest from the game */
        uint64_t pb = 0;
        int32_t ps[4] = {0};
        pads_read(&pb, ps, &deck_builtin_input);
        down = pb;
        static int menu_was;
        const int menu = rx_option(1, 0);
        if (menu || menu_was) pad_after_menu |= (uint32_t)pad_raw_now;   /* (the first read after the close too) */
        else pad_after_menu &= (uint32_t)pad_raw_now;
        menu_was = menu;
        if (!menu) {
            *buttons |= pad_after_menu ? bound_pad_buttons(pad_raw_game & ~pad_after_menu) : pb;
            stick_max(stick, ps);
            sprint_now = pad_sprint_down();
        }
        if (ps[0] > 12000 || ps[0] < -12000 || ps[1] > 12000 || ps[1] < -12000 || ps[2] > 12000 || ps[2] < -12000 ||
            ps[3] > 12000 || ps[3] < -12000)
            player_used();
    }
    binds_load();   /* (the keys: key_default's, or longshot_options.ini's; the mouse's buttons once its capture is known) */
    for (int i = 0; i < HOS_SW_N; i++)
        if (bound_down(i, 0)) *buttons |= 1ULL << i, down |= 1ULL << i;
    /* (a button or a key counts as the player's input when it goes down, not at every read while it stays down: held, as
       ZL is for the ocarina's song sheet, it kept the game menus' cursor hidden, which the mouse shows by moving: Longshot
       #1253) */
    static uint64_t down_was;
    if (down & ~down_was) player_used();
    down_was = down;
    int32_t mouse[4] = {0};
    /* the mouse's motion: the camera itself (mouse_native.c) with the menu's Mouse camera on Native, else the right
       stick; also the stick while the game does not give the camera free control (a menu, a lock-on, the pause menu,
       other cameras: mouse_native.c) and while a button it takes the stick for is held: ZR (the bow's aim), L (the
       item wheel) or R, where the mouse points as it does in As the stick */
    static const char *native_env;
    static int native_looked;
    if (!native_looked) native_looked = 1, native_env = getenv("HOS_MOUSE_NATIVE");
    const int mode = native_env ? !env_value_off(native_env) : rx_option(6, 0);   /* (2: Off, the mouse never captured) */
    /* (longshot) The Deck's built-in controls expose a mouse as well as a pad, and Steam's Desktop layout drives it
       with their right stick too, so while those controls give gameplay input the mouse's motion must steer nothing:
       Native's camera hook is not asked for, and the stick path's motion is dropped below. The mouse is still taken
       in (mouse_stick) so its pointer stays held at the center and never flies across the window. */
    const int native = mode == 1 && !deck_builtin_input;
    int hos_mouse_native(void);
    void hos_mouse_native_free(int free);
    const uint64_t game_stick = (1ULL << B_ZR) | (1ULL << B_L) | (1ULL << B_R);
    int captured = 0, as_stick = mode == 0 || deck_builtin_input;
    if (native) {
        mouse_setup();
        mouse_sens_keys();
        hos_mouse_native_free(!((*buttons | *taps | toggles.latched) & game_stick));
        captured = hos_mouse_native();
        if (captured < 0) captured = 0, as_stick = 1;
    }
    if (as_stick) {
        captured = mouse_stick(&mouse[2], &mouse[3], (int)((*buttons | *taps | toggles.latched) >> B_L & 1));
        if (deck_builtin_input) mouse[2] = mouse[3] = 0;   /* (taken for the pointer's sake, never the camera's) */
        if (captured) stick_max(stick, mouse);
    }
    /* (the side buttons in the game's menus; not with Mouse camera Off, where no button of the mouse is a control) */
    int hos_mouse_in_game_menu(void);   /* display.c */
    const int menu_mouse = mode != 2 && hos_mouse_in_game_menu();
    /* (the Deck's built-in controls put gameplay actions on the mouse's buttons as well: in its desktop layout R2 is
       a left click and L2 a right one, and the pad's own buttons already carry those actions, so the mouse interface
       must not fire them too. Menus keep their pointer and clicks. Arm every read, so a button held while this
       applies is let go before counting again.) */
    mouse_buttons_arm(captured && !deck_builtin_input, menu_mouse);
    hud_shortcut(!rx_option(1, 0), captured || menu_mouse);
    captured |= menu_mouse;   /* (from here on: whether a mouse button can be a control; the armed ones are) */
    if (captured)
        for (int i = 0; i < HOS_SW_N; i++)
            if (bound_down(i, 1)) *buttons |= 1ULL << i;
    if (bound_down(HOS_KEY_SPRINT, captured)) sprint_now |= SPRINT_KEY, player_used();
    /* (the left stick's and the camera's keys: WASD and the arrows or IJKL by default; the movement keys tilt the stick
       less while Link walks: walk_held) */
    const int walk = walk_held(bound_down(HOS_KEY_WALK, captured), !rx_option(1, 0), rx_option(HOS_OPT_WALK_MODE, 0) == 1);
    int32_t move[2];
    move_keys_stick(bound_down(HOS_KEY_MOVE_RIGHT, captured) - bound_down(HOS_KEY_MOVE_LEFT, captured),
                    bound_down(HOS_KEY_MOVE_UP, captured) - bound_down(HOS_KEY_MOVE_DOWN, captured),
                    walk ? walk_percent(rx_option(HOS_OPT_WALK_SPEED, 0)) : 0, move);
    const int cx = bound_down(HOS_KEY_CAM_RIGHT, captured) - bound_down(HOS_KEY_CAM_LEFT, captured),
              cy = bound_down(HOS_KEY_CAM_UP, captured) - bound_down(HOS_KEY_CAM_DOWN, captured);
    const int32_t keys[4] = {move[0], move[1], cx * 32767, cy * 32767};
    stick_max(stick, keys);
    if (keys[0] || keys[1] || keys[2] || keys[3]) player_used();
    /* (longshot, mouse_native.c) the keys and the pads are the right stick too: while they turn the camera, its angles are
       the native mouse's new start, so the two do not undo each other */
    hos_mouse_native_stick(stick[2] != 0 || stick[3] != 0);
done:
    return;   /* (the report still needs this snapshot for oc_pad_word) */
}

/* ---- (WondersPS5) HOS_INPUT_RECORD=<file> and HOS_INPUT_REPLAY=<file>: the player's pad as the game was given it
   (npad_states' final buttons word and both sticks, after the controls, toggles and Sprint), recorded and fed back, for
   performance runs nobody has to play. Frames count from the game's first read of the player's npad: native presents
   (hos_present_count), and the reads themselves beside them.
   The file (scripts/ps5_replay.py writes and reads it): "HOSIREC1", u32 version 1, u32 60 (frames a second), i64 the
   present count at the first read; then a record per change, and one at least every 60 frames with none (so a run
   killed mid-recording still says how long it was): varint frames since the record before, varint reads since it, a
   mask byte (bit 0 the buttons follow as a varint, bits 1-4 left x, left y, right x, right y follow, zigzag varints),
   the fields. A record in the same frame as the one before replaces it at that frame. Flushed once a second.
   Replay: the recording in place of the player's pad, frame by frame (HOS_INPUT_REPLAY_CLOCK=reads: by the game's reads
   instead of its presents). A press the player's pad makes that was not held when the replay started, or a stick
   pushed past half, ends it and the pad is the player's again (HOS_INPUT_REPLAY_TAKEOVER=0: never). The log says when
   it starts and ends. Recording during a replay records what the replay gave the game (a check that it was exact). */
extern volatile uint64_t hos_hid_buttons;   /* (below: the buttons the game was last given) */
typedef struct { int64_t frame, read; uint64_t buttons; int32_t stick[4]; } IrecState;
static SRWLOCK irec_lock = SRWLOCK_INIT;
static int irec_looked;
static int64_t irec_origin = -1, irec_reads;   /* (the present count at the first read; the reads since) */
static const char *rec_path, *play_path;
static FILE *rec_f;
static IrecState rec_last;
static int rec_have, rec_failed;
static int64_t rec_flushed, rec_records, rec_bytes, rec_logged;
static IrecState *play;
static int play_n, play_at, play_by_reads, play_takeover, play_on;   /* (play_on: 1 replaying, 2 over) */
static uint64_t play_held;   /* (the player's pad inputs held when the replay started, and still held) */
static int play_shown, play_late;   /* (play[play_at] given to a read yet; button changes held back a read) */

static size_t irec_varint(unsigned char *p, uint64_t v) {
    size_t n = 0;
    do { p[n++] = (unsigned char)((v & 0x7f) | (v > 0x7f ? 0x80 : 0)); v >>= 7; } while (v);
    return n;
}
static int irec_get(const unsigned char *p, size_t len, size_t *at, uint64_t *v) {
    uint64_t r = 0;
    for (int shift = 0; *at < len && shift < 64; shift += 7) {
        const unsigned char b = p[(*at)++];
        r |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return *v = r, 1;
    }
    return 0;
}
static uint64_t irec_zz(int64_t v) { return ((uint64_t)v << 1) ^ (uint64_t)(v >> 63); }
static int64_t irec_unzz(uint64_t v) { return (int64_t)(v >> 1) ^ -(int64_t)(v & 1); }

static void irec_load(void) {
    FILE *f = fopen(play_path, "rb");
    unsigned char *buf = NULL;
    long len = -1;
    if (f && fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) >= 24 && fseek(f, 0, SEEK_SET) == 0 &&
        (buf = (unsigned char *)malloc((size_t)len)) && fread(buf, 1, (size_t)len, f) != (size_t)len)
        len = -1;
    if (f) fclose(f);
    if (!buf || len < 24 || memcmp(buf, "HOSIREC1", 8)) {
        hos_log("hid: replay: %s is %s; the player's pad as usual", play_path, !f ? "not there" : "no input recording");
        free(buf);
        play_on = 2;
        return;
    }
    int cap = 1024;
    play = (IrecState *)malloc(sizeof *play * (size_t)cap);
    IrecState s;
    memset(&s, 0, sizeof s);
    size_t at = 24;
    while (at < (size_t)len && play) {
        uint64_t df, dr, v;
        if (!irec_get(buf, (size_t)len, &at, &df) || !irec_get(buf, (size_t)len, &at, &dr) || at >= (size_t)len) break;
        const unsigned mask = buf[at++];
        int ok = 1;
        if (mask & 1) ok &= irec_get(buf, (size_t)len, &at, &s.buttons);
        for (int k = 0; k < 4 && ok; k++)
            if (mask >> (1 + k) & 1) ok &= irec_get(buf, (size_t)len, &at, &v), s.stick[k] = (int32_t)irec_unzz((int64_t)v);
        if (!ok) break;   /* (a record cut short by a kill: the ones before it stand) */
        s.frame += (int64_t)df, s.read += (int64_t)dr;
        if (play_n && play[play_n - 1].frame == s.frame && !play_by_reads) play_n--;   /* (the frame's last) */
        if (play_n == cap) {
            IrecState *more = (IrecState *)realloc(play, sizeof *play * (size_t)(cap *= 2));
            if (!more) break;
            play = more;
        }
        play[play_n++] = s;
    }
    free(buf);
    if (!play_n) {
        hos_log("hid: replay: %s has no records; the player's pad as usual", play_path);
        play_on = 2;
        return;
    }
    const IrecState *e = &play[play_n - 1];
    hos_log("hid: replay start: %s, %d records, %lld frames (%.1f s at 60), %lld reads; clock %s, origin present %lld; "
            "takeover %s", play_path, play_n, (long long)e->frame, e->frame / 60.0, (long long)e->read,
            play_by_reads ? "reads" : "presents", (long long)irec_origin, play_takeover ? "on" : "off");
    play_held = (uint64_t)(uint32_t)pad_raw_now;
    play_on = 1;
}

static void irec_write(const IrecState *s, int force) {
    unsigned char rec[3 * 10 + 1 + 4 * 10];
    unsigned mask = 0;
    if (!rec_have || s->buttons != rec_last.buttons) mask |= 1;
    for (int k = 0; k < 4; k++)
        if (!rec_have || s->stick[k] != rec_last.stick[k]) mask |= 2u << k;
    if (!mask && !force) return;
    size_t n = irec_varint(rec, (uint64_t)(s->frame - rec_last.frame));
    n += irec_varint(rec + n, (uint64_t)(s->read - rec_last.read));
    rec[n++] = (unsigned char)mask;
    if (mask & 1) n += irec_varint(rec + n, s->buttons);
    for (int k = 0; k < 4; k++)
        if (mask >> (1 + k) & 1) n += irec_varint(rec + n, irec_zz(s->stick[k]));
    if (fwrite(rec, 1, n, rec_f) != n) {
        hos_log("hid: record: writing %s failed after %lld records; recording stopped", rec_path, (long long)rec_records);
        fclose(rec_f), rec_f = NULL, rec_failed = 1;
        return;
    }
    rec_last = *s, rec_have = 1, rec_records++, rec_bytes += (int64_t)n;
}

/* (npad_states, the player's npad, every read) the word and sticks the game is about to get: replaced while a replay
   runs, and recorded */
static void irec_frame(uint64_t *word, int32_t stick[4]) {
    if (!irec_looked) {
        irec_looked = 1;
        rec_path = getenv("HOS_INPUT_RECORD");
        play_path = getenv("HOS_INPUT_REPLAY");
        if (rec_path && !*rec_path) rec_path = NULL;
        if (play_path && !*play_path) play_path = NULL;
        if (rec_path && play_path && !strcmp(rec_path, play_path)) {
            hos_log("hid: HOS_INPUT_RECORD and HOS_INPUT_REPLAY name the same file (%s): not recording", rec_path);
            rec_path = NULL;
        }
    }
    if (!rec_path && !play_path) return;
    AcquireSRWLockExclusive(&irec_lock);
    const int64_t present = InterlockedCompareExchange64(&hos_present_count, 0, 0);
    if (irec_origin < 0) irec_origin = present;
    const int64_t frame = present - irec_origin, read = irec_reads++;
    if (play_path && !play_on) {
        const char *clock = getenv("HOS_INPUT_REPLAY_CLOCK");
        play_by_reads = clock && !strcmp(clock, "reads");
        const char *take = getenv("HOS_INPUT_REPLAY_TAKEOVER");
        play_takeover = !take || !env_value_off(take);
        irec_load();
    }
    if (play_on == 1) {
        const int64_t now = play_by_reads ? read : frame;
        const uint64_t raw = (uint64_t)(uint32_t)pad_raw_now;
        play_held &= raw;
        int pushed = 0;
        for (int k = 0; k < 4; k++) {
            const LONG v = pads_stick_now[k];
            pushed |= v > 16384 || v < -16384;
        }
        if (play_takeover && ((raw & ~play_held) || pushed)) {
            hos_log("hid: replay end: the player took over at frame %lld (read %lld; pad %#llx%s)", (long long)frame,
                    (long long)read, (unsigned long long)raw, pushed ? ", a stick pushed" : "");
            play_on = 2;
        } else if (now > (play_by_reads ? play[play_n - 1].read : play[play_n - 1].frame)) {
            hos_log("hid: replay end: the recording is over at frame %lld (read %lld, %.1f s); the player's pad again",
                    (long long)frame, (long long)read, frame / 60.0);
            *word = 0, memset(stick, 0, 16);   /* (this read: let go of everything) */
            play_on = 2;
            goto record;
        } else {
            /* (a hitch can move the presents past a record no read of the game saw: the sticks take the latest, but each
               change of the buttons is given to one read at least, a frame late rather than never: no press is lost
               or cut short to nothing) */
            while (play_at + 1 < play_n && (play_by_reads ? play[play_at + 1].read : play[play_at + 1].frame) <= now) {
                if (!play_shown && play[play_at + 1].buttons != play[play_at].buttons) {
                    play_late++;
                    if (!(play_late & (play_late - 1)))   /* (the 1st, 2nd, 4th, ...) */
                        hos_log("hid: replay: the game missed reads: the buttons of frame %lld wait for the next read, so "
                                "those of frame %lld are seen first (%d so far)", (long long)play[play_at + 1].frame,
                                (long long)play[play_at].frame, play_late);
                    break;
                }
                play_at++, play_shown = 0;
            }
            play_shown = 1;
            *word = play[play_at].buttons;
            memcpy(stick, play[play_at].stick, 16);
            hos_hid_buttons = *word;   /* (cheats.c's button conditions see the replay) */
        }
    }
record:
    if (rec_path && !rec_f && !rec_failed) {
        rec_f = fopen(rec_path, "wb");
        unsigned char head[24] = "HOSIREC1";
        const uint32_t version = 1, rate = 60;
        memcpy(head + 8, &version, 4), memcpy(head + 12, &rate, 4), memcpy(head + 16, &irec_origin, 8);
        if (!rec_f || fwrite(head, 1, sizeof head, rec_f) != sizeof head) {
            hos_log("hid: record: cannot write %s; not recording", rec_path);
            if (rec_f) fclose(rec_f), rec_f = NULL;
            rec_failed = 1;
        } else {
            hos_log("hid: record start: %s (origin present %lld)", rec_path, (long long)irec_origin);
        }
    }
    if (rec_f) {
        IrecState s = {frame, read, *word, {stick[0], stick[1], stick[2], stick[3]}};
        irec_write(&s, frame - rec_last.frame >= 60);
        if (rec_f && frame - rec_flushed >= 60) {
            fflush(rec_f), rec_flushed = frame;
            if (frame - rec_logged >= 60 * 60)
                rec_logged = frame, hos_log("hid: record: %lld frames (%.0f s), %lld records, %lld bytes", (long long)frame,
                                            frame / 60.0, (long long)rec_records, (long long)rec_bytes + 24);
        }
    }
    ReleaseSRWLockExclusive(&irec_lock);
}

static void vibration_send(uint64_t handle, uint64_t value);
volatile int64_t hos_hid_last_read;
volatile uint64_t hos_hid_buttons;   /* (the buttons the game was last given: HidNpadButton bits) */

/* GetNpadStates(State* out, int count, unsigned int const& npadId): the latest state first */
static void npad_states(Ctx *c) {
    uint64_t out = ARG(0);
    /* (longshot) at most the 16 states a console keeps, all in guest memory: a count from the game's arguments wrote
       0x28 bytes a state past any buffer, and past the guest window */
    int count = (int)ARG(1) < 0 ? 0 : (int)ARG(1) > 16 ? 16 : (int)ARG(1);
    if (!hos_guest_range(out, (uint64_t)count * STATE_SIZE) || !hos_guest_range(ARG(2), 4)) {
        RET(0);
        return;
    }
    uint32_t id = G32(ARG(2));
    if (id <= 3 && id != (uint32_t)kb_player) {   /* (Wondershot) the players but the keyboard's: their own pads, none of its keyboard, sprint or toggles */
        uint64_t raw = 0, pb = 0;
        int32_t ps[4] = {0};
        static int64_t counter[4];
        const int on = player_read((int)id, &raw, &pb, ps);
        static const char *env;
        static int looked;
        if (!looked) looked = 1, env = getenv("HOS_INPUT_BACKGROUND");
        if (on && !game_in_front() && !pads_in_background(env, rx_option(4, 0))) raw = pb = 0, memset(ps, 0, sizeof ps);
        player_menu_gate((int)id, raw, &pb, ps);   /* (the Insert menu's while it is open, as the keyboard's player's pad is) */
        const int64_t t = ++counter[id];
        for (int i = 0; i < count; i++) {
            uint64_t e = out + (uint64_t)i * STATE_SIZE;
            memset(GP(e), 0, STATE_SIZE);
            G64(e) = (uint64_t)(t - i);
            G64(e + 8) = pb;
            memcpy(GP(e + 16), ps, 16);
            G32(e + 32) = on ? ATTR_CONNECTED : 0;
        }
        RET(count);
        return;
    }
    uint64_t buttons = 0, taps = 0;
    int32_t stick[4] = {0};
    int connected = id == (uint32_t)kb_player;   /* (Wondershot: the keyboard's player; player 1 unless the Controls page says) */
    {
        static int64_t last_read;
        static uint32_t seen_ids[16];
        static int nseen;
        const int64_t now = hos_now_ns();
        if (connected && last_read && now - last_read > 2000000000LL)
            hos_log("hid: the game read no controller for %.1f s (lr %#llx)", (now - last_read) / 1e9,
                    (unsigned long long)c->x[30]);
        if (connected) last_read = hos_hid_last_read = now;
        void hos_prompts_live(void);   /* (longshot, prompts.c: a new face or new controls shown at once) */
        if (connected) hos_prompts_live();
        int known = 0;
        for (int i = 0; i < nseen; i++) known |= seen_ids[i] == id;
        if (!known && nseen < 16) {
            seen_ids[nseen++] = id;
            hos_log("hid: the game reads npad %#x (%s, lr %#llx)", id, connected ? "No.1" : "not connected",
                    (unsigned long long)c->x[30]);
        }
    }
    if (connected) {
        read_input(&buttons, &taps, stick);
        const int sprint_enabled = sprint_frame;
        const int synthetic_sprint = buttons >> B_SPRINT & 1;
        buttons &= ~(1ULL << B_SPRINT);
        hos_hid_buttons = buttons;   /* (cheats.c: the cheats' button conditions) */
        uint64_t axes = 0;
        uint64_t flight = 0;
        int height = 0;
        const int menu_open = rx_option(1, 0);
        const uint64_t enabled = (uint32_t)rx_option(HOS_OPT_HOLD_TOGGLE, 0) &
                                 ~((1ULL << B_PLUS) | (1ULL << B_MINUS));
        const int reset = InterlockedExchange(&toggle_reset, 0) || menu_open || (enabled && !(sprint_excluded ? game_in_front() : input_in_front) &&
                          !pads_in_background(getenv("HOS_INPUT_BACKGROUND"), rx_option(4, 0)));
        /* Pause/map must release shield/aim before the game's menu reads input. */
        const uint64_t pause = buttons & ~toggles.previous & ((1ULL << B_PLUS) | (1ULL << B_MINUS));
        buttons = hold_toggle_apply(&toggles, buttons, enabled, reset || pause) | taps;
        const int free_camera = rx_option(HOS_OPT_CHEAT_CAMERA, 0);
        const int flying = flight_jump_shortcut(&buttons, rx_option(HOS_OPT_CHEAT_FLIGHT, -1), menu_open, free_camera);
        if (free_camera && !menu_open) {
            for (int i = 0; i < 4; i++) axes |= (uint64_t)(uint16_t)stick[i] << (16 * i);
            height = (int)(buttons >> B_R & 1) - (int)(buttons >> B_L & 1);
            memset(stick, 0, sizeof stick);
            buttons &= ~((1ULL << B_L) | (1ULL << B_R));
        } else if (flying && !menu_open) {
            const uint64_t climb = (1ULL << B_B) | (1ULL << B_R);
            const int vertical = !!(buttons & climb) - (int)(buttons >> B_L & 1);
            flight = (uint16_t)stick[0] | (uint64_t)(uint16_t)stick[1] << 16 |
                     (uint64_t)(uint16_t)vertical << 32;
            stick[0] = stick[1] = 0;
            buttons &= ~(climb | (1ULL << B_L));
        }
        __atomic_store_n(&flight_input, flight, __ATOMIC_RELAXED);
        const int steered = abs(stick[0]) > 4096 || abs(stick[1]) > 4096;
        __atomic_store_n(&move_stick_held, steered, __ATOMIC_RELAXED);
        /* Sprint (the Controls page's line; the Controls tab's Sprint row on gives it Shift and the left stick's press): A
           held, only while Sprint's key or button is held and the left stick is pushed (standing still, A would talk, open,
           pick up), started without the roll (sprint_step). The row off (the default): its key and button do nothing */
        /* Sprint's Toggle (the Controls page): a press starts it and the next ends it, ended as the buttons' toggles are
           (opening Insert, Plus or Minus, the focus lost) */
        const int sprint_toggle = sprint_enabled && sprint_toggle_frame;
        const int sprint_front = sprint_toggle && sprint_excluded ? game_in_front() : input_in_front;
        const int sprint_reset = (sprint_toggle && InterlockedExchange(&sprint_reset_pending, 0)) || reset || pause != 0 ||
                                 (sprint_toggle && !sprint_front);
        static int was_sprint_toggle;
        const int physical_sprint = sprint_enabled ? sprint_now : 0;
        const int suppressed = menu_open || hos_oc_wait == 1 || sprint_excluded || (sprint_toggle && !sprint_front);
        int sprint_held = physical_sprint;
        if (sprint_toggle || was_sprint_toggle)
            sprint_held = sprint_toggle_step(physical_sprint, sprint_toggle, sprint_reset, suppressed);
        else if (suppressed) sprint_held = 0;
        was_sprint_toggle = sprint_toggle;
        sprint_held |= sprint_enabled && synthetic_sprint ? SPRINT_KEY : 0;
        static int was_excluded;
        if (sprint_excluded && !was_excluded) {
            uint64_t none = 0;
            sprint_step(&none, 0, 0, 2, hos_now_ns(), 1);
        }
        was_excluded = sprint_excluded;
        /* (the ocarina's note wait, as oc_notes left it this read: Sprint lets go) */
        sprint_step(&buttons, sprint_held, steered, menu_open || hos_oc_wait == 1, hos_now_ns(),
                    !!(injected_buttons & (1ULL << B_A)));
        __atomic_store_n(&free_camera_axes, axes, __ATOMIC_RELAXED);
        __atomic_store_n(&free_camera_height, height, __ATOMIC_RELAXED);
    }
    uint64_t hos_title_input(uint64_t buttons);   /* totk_title.c: the title menu's credits entries */
    if (connected) buttons = hos_title_input(buttons);
    uint64_t hos_frame_step_buttons(uint64_t buttons);   /* nn_vi.c: the frame step of the wheel and quick menus */
    if (connected) buttons = hos_frame_step_buttons(buttons);
    /* (no stick direction bits 16-23 in the state: the game's own controllers take bits 16-19 as the D-pad, so the left
       stick pushed forward, bit 17, held one and A pressed while running forward did not roll. They work out the
       sticks' directions from the axes themselves) */
    uint64_t word = oc_pad_word(buttons);   /* (while the game waits for a note button, the five are the controls: oc_notes) */
    if (connected) irec_frame(&word, stick);   /* (HOS_INPUT_RECORD, HOS_INPUT_REPLAY) */
    int64_t s = ++sampling;
    for (int i = 0; i < count; i++) {
        uint64_t e = out + (uint64_t)i * STATE_SIZE;
        memset(GP(e), 0, STATE_SIZE);
        G64(e) = (uint64_t)(s - i);
        G64(e + 8) = word;
        memcpy(GP(e + 16), stick, 16);
        G32(e + 32) = connected ? ATTR_CONNECTED : 0;
    }
    if (connected) input_snapshot_active = 0;
    RET(count);
}
HLE(_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj) { npad_states(c); }
HLE(_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj) { npad_states(c); }
HLE(_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj) { npad_states(c); }
HLE(_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj) { npad_states(c); }
HLE(_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj) { npad_states(c); }
/* GetNpadStyleSet(unsigned int const&) -> BitFlagSet<32, NpadStyleTag> */
HLE(_ZN2nn3hid15GetNpadStyleSetERKj) {
    const uint32_t id = G32(ARG(0));
    RET(id == NPAD_NO1 || id == (uint32_t)kb_player || (id <= 3 && player_connected((int)id)) ? STYLE_FULLKEY : 0);   /* (Wondershot: player 1 always, the keyboard's player, and a player with a pad) */
}

HLE(_ZN2nn3hid14InitializeNpadEv) {
    uint64_t b = 0;
    int32_t s[4] = {0};
    int hos_sdl_pads(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input);
    hos_sdl_pads(&b, s, NULL);   /* (Wondershot: SDL started now, so the players' pads are there when the game asks which are) */
}
HLE(_ZN2nn3hid18InitializeKeyboardEv) {}
HLE(_ZN2nn3hid15InitializeMouseEv) {}
HLE(_ZN2nn3hid14DisconnectNpadERKj) {}
HLE(_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE) {}
HLE(_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm) {}
HLE(_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE) {}
HLE(_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE) {}

/* ShowControllerSupport(ControllerSupportResultInfo*, ControllerSupportArg const&) -> Result: one player, No.1 */
HLE(_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE) {
    memset(GP(ARG(0)), 0, 8);
    *(uint8_t *)GP(ARG(0)) = 1;
    G32(ARG(0) + 4) = NPAD_NO1;
    RET(0);
}

/* Handles: six-axis ones are opaque u32s; a vibration handle is {u8 style type (3 = full key), u8 npad id, u8 device
   index (0 left, 1 right), u8 reserved}, which the SDK's vibration classes read. */
HLE(_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE) {
    /* (longshot) OoT asks for two (a Joy-Con pair) but runs its motion path only when three come back: at two its
       third source (the console's own, through JCMS) stays dead, and that branch is what marks motion active for the
       aim. The count says three; only the handles asked for are written, so a caller's array
       sized for two is never written past (the handles are opaque: GetSixAxisSensorStates does not read them). */
    const int asked = (int)ARG(1) < 0 ? 0 : (int)ARG(1) > 16 ? 16 : (int)ARG(1);
    static int logged;
    if (!logged) logged = 1, hos_log("hid: six-axis handles: %d asked for, %d reported", asked, asked < 3 ? 3 : asked);
    /* (Wondershot) the handle says whose it is, for GetSixAxisSensorStates: 0x100 + npad id x 16 + the sensor's place */
    const uint32_t npad = hos_guest_range(ARG(2), 4) ? G32(ARG(2)) & 3u : 0u;
    for (int i = 0; i < asked; i++) G32(ARG(0) + 4 * (uint64_t)i) = 0x100u + npad * 16u + (uint32_t)i;
    RET(asked < 3 ? 3 : asked);
}
/* SixAxisSensorState, 0x60 bytes: {i64 delta time (ns), i64 sampling number, f32 acceleration[3] (G), angular velocity[3]
   (revolutions a second), angle[3] (revolutions), direction[3][3], u32 attributes (1 connected), pad}. Newest first.
   (longshot) With Motion controls on and a pad with a gyroscope (host/pad_sdl.c), the state OoT aims with
   (host/hos_motion.h: the full state, as the console and Eden build it); else a pad lying still. */
HLE(_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE) {
    /* (the sampling number goes up once per reading, as the hardware's does: while live it is the readings' own count,
       moved on past the last number handed out; each entry is its own reading, with the time since the one before) */
    static int64_t six_sampling_p[4], six_base_p[4];   /* (Wondershot: each player's own numbering) */
    static int was_live_p[4];
    const uint32_t handle = hos_guest_range(ARG(2), 4) ? G32(ARG(2)) : 0x100u;
    const int pl = handle >= 0x100u ? (int)(((handle - 0x100u) >> 4) & 3u) : (int)kb_player;
    int64_t *const sixs = &six_sampling_p[pl], *const sixb = &six_base_p[pl];
    int *const was_live = &was_live_p[pl];
    static unsigned seen_p;   /* (Wondershot: the first read of each player's sensors, and who made it: does the game use motion at all?) */
    if (!(seen_p >> pl & 1)) seen_p |= 1u << pl, hos_log("hid: the game reads player %d's six-axis sensor (handle %#x, lr %#llx)", pl + 1, handle, (unsigned long long)c->x[30]);
    const uint64_t out = ARG(0);
    int count = (int)ARG(1) < 1 ? 0 : (int)ARG(1) > HOS_MOTION_HISTORY ? HOS_MOTION_HISTORY : (int)ARG(1);
    if (!hos_guest_range(out, (uint64_t)count * 0x60)) count = 0;   /* (longshot: the states in guest memory, or none) */
    static const float at_rest[18] = {0, 0, -1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1};
    int hos_sdl_motion_history(int player, HosMotionSample *out, int max);   /* pad_sdl.c */
    HosMotionSample h[HOS_MOTION_HISTORY];
    static const char *background_env;
    static int background_looked;
    if (!background_looked) background_looked = 1, background_env = getenv("HOS_INPUT_BACKGROUND");
    const int counts = motion_counts(game_in_front(), background_env, rx_option(4, 0));
    const int live = count && counts ? hos_sdl_motion_history(pl, h, count) : 0;
    /* (each switch between live and at rest moves the numbers a whole history past the last ones given out, so no entry
       of one ever has a number an entry of the other had) */
    if (live) {
        if (!(*was_live) || (*sixb) + h[0].n < (*sixs)) (*sixb) = (*sixs) + HOS_MOTION_HISTORY - h[0].n;
        (*sixs) = (*sixb) + h[0].n;
    } else {
        (*sixs) += (*was_live) ? HOS_MOTION_HISTORY : 1;
    }
    (*was_live) = live > 0;
    const int n = live ? live : count;
    for (int i = 0; i < n; i++) {
        const uint64_t e = out + (uint64_t)i * 0x60;
        float v[18];
        memset(GP(e), 0, 0x60);
        if (live) {
            const HosMotionState *m = &h[i].st;
            memcpy(v, m->accel, 12), memcpy(v + 3, m->gyro, 12), memcpy(v + 6, m->rotation, 12), memcpy(v + 9, m->direction, 36);
            G64(e) = (uint64_t)(h[i].dt_ns > 0 ? h[i].dt_ns : 5000000);
            G64(e + 8) = (uint64_t)((*sixb) + h[i].n);
        } else {
            memcpy(v, at_rest, sizeof v);
            G64(e) = 5000000;
            G64(e + 8) = (uint64_t)((*sixs) - i);
        }
        memcpy(GP(e + 0x10), v, sizeof v);
        G32(e + 0x58) = 1;
    }
    RET(n);
}
HLE(_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE) {
    int n = (int)ARG(1) < 2 ? (int)ARG(1) : 2;
    for (int i = 0; i < n; i++) G32(ARG(0) + 4 * (uint64_t)i) = 3u | (G32(ARG(2)) & 0xFF) << 8 | (uint32_t)i << 16;
    RET(n);
}
HLE(_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE) {}
HLE(_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE) { vibration_send(ARG(0), ARG(1)); }

/* nn::hid::detail vibration: what the SDK's own classes (VibrationNode, VibrationTarget, VibrationPlayer) call; on
   hardware each is an IPC to hid. A device is an LRA on its side of the controller, always mounted and permitted. */
/* A vibration value for one of the two motors of the pad (handle +2 = device index): the pads that rumble (SDL) get
   the stronger of the two sides' heavy and light motor strengths. (OoT sends both sides the same values.) */
/* An HD rumble amplitude is not a motor's: OoT asks for 0.02-0.06 for most effects, a few percent of a DualSense's or an
   Xbox pad's motor, nothing you feel. Eden's SDL driver's mapping (Eglantine src/input_common/drivers/sdl_driver.cpp, GPL-3.0):
   (a + a^0.35) / 2, then less for higher frequencies, to give some feel of them */
static float rumble_motor(float amp, float freq, float start, float width) {
    if (!(amp > 0.0f)) return 0.0f;
    float scale = 1.0f;
    if (freq > start) {
        scale = 1.0f - (freq - start) / width;
        if (scale < 0.3f) scale = 0.3f;
    }
    const float boosted = (amp + powf(amp, 0.35f)) * 0.5f;
    return boosted * scale > 1.0f ? 1.0f : boosted * scale;
}
/* How much of a band at this frequency the heavy (low-frequency) motor plays, 0 to 1; the light motor plays the rest.
   The Switch's HD rumble bands overlap (low about 41-626 Hz, high about 82-1253 Hz, 160 and 320 Hz by default; OoT asks
   for about 100-130 Hz low and 250-300 Hz high), so the band a value came in says less than its frequency: up to 160 Hz
   is all heavy, from 200 Hz all light, and between them a crossfade on a log scale (log2(1.25), about a third of an
   octave). The defaults and what OoT sends land on the same motors as before, with room below OoT's high band; a high
   band played low reaches the heavy motor, a low band played high the light one. */
#define RUMBLE_HEAVY_TOP 160.0f
#define RUMBLE_LIGHT_BOTTOM 200.0f
static float rumble_heavy_share(float freq) {
    if (!(freq > RUMBLE_HEAVY_TOP)) return 1.0f;   /* (also a NaN or a 0 Hz value: the heavy motor, as the low band went) */
    if (freq >= RUMBLE_LIGHT_BOTTOM) return 0.0f;
    const float s = 1.0f - log2f(freq / RUMBLE_HEAVY_TOP) / log2f(RUMBLE_LIGHT_BOTTOM / RUMBLE_HEAVY_TOP);
    return s < 0.0f ? 0.0f : s > 1.0f ? 1.0f : s;   /* (rounding: sqrtf below takes 1 - s) */
}
/* One VibrationValue {amp_low, freq_low, amp_high, freq_high} -> the motors' strengths, 0 to 1: motor[0] heavy, motor[1]
   light. Each band keeps its strength (rumble_motor, with its band's falloff) and is split between the motors by its
   frequency with constant power (sqrt of the shares), so a band in the crossfade is not felt weaker; each motor takes
   the stronger of the two bands' parts. */
static void rumble_map(const float v[4], float motor[2]) {
    const float low = rumble_motor(v[0], v[1], 140.0f, 400.0f), high = rumble_motor(v[2], v[3], 200.0f, 700.0f);
    const float lh = rumble_heavy_share(v[1]), hh = rumble_heavy_share(v[3]);
    const float heavy[2] = {low * sqrtf(lh), high * sqrtf(hh)}, light[2] = {low * sqrtf(1.0f - lh), high * sqrtf(1.0f - hh)};
    motor[0] = heavy[0] > heavy[1] ? heavy[0] : heavy[1];
    motor[1] = light[0] > light[1] ? light[0] : light[1];
}
static void vibration_send(uint64_t handle, uint64_t value) {
    if (!hos_guest_range(handle, 4) || !hos_guest_range(value, 16)) return;
    const uint32_t h = G32(handle);
    const int player = (h >> 8) & 0xff;
    const int dev = (h >> 16) & 0xff;
    if (player >= VIB_PLAYERS || dev > 1) return;
    float v[4], motors[2];
    memcpy(v, GP(value), sizeof v);
    rumble_map(v, motors);
    {   /* (longshot) what the game asks for: the first values, then a count now and then */
        static long long n, strong;
        static float peak;
        if (v[0] > peak) peak = v[0];
        if (v[2] > peak) peak = v[2];
        if ((v[0] > 0.01f || v[2] > 0.01f) && strong++ < 6)
            hos_log("hid: vibration #%lld: handle %08x, low %.2f @ %.0f Hz, high %.2f @ %.0f Hz", n, G32(handle), v[0], v[1], v[2], v[3]);
        if ((++n & 4095) == 0) hos_log("hid: %lld vibration values, strongest %.2f since the last count", n, peak), peak = 0;
    }
    hos_sdl_rumble(player, dev, v, motors);
}
static void vibration_value_idle(uint64_t v) {   /* VibrationValue {f32 amp_low, freq_low, amp_high, freq_high} */
    float idle[4] = {0.0f, 160.0f, 0.0f, 320.0f};
    memcpy(GP(v), idle, sizeof idle);
}
HLE(_ZN2nn3hid6detail15PermitVibrationEb) { RET(0); }
HLE(_ZN2nn3hid6detail20IsVibrationPermittedEPb) { *(uint8_t *)GP(ARG(0)) = 1; RET(0); }
HLE(_ZN2nn3hid6detail27BeginPermitVibrationSessionEv) { RET(0); }
HLE(_ZN2nn3hid6detail25EndPermitVibrationSessionEv) { RET(0); }
HLE(_ZN2nn3hid6detail25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE) { RET(0); }
/* GetVibrationDeviceInfo(VibrationDeviceInfo* {u32 type; u32 position}, handle const&): LRA (1), left 1 / right 2 */
HLE(_ZN2nn3hid6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE) {
    G32(ARG(0)) = 1;
    G32(ARG(0) + 4) = ((G32(ARG(1)) >> 16) & 1) + 1;
    RET(0);
}
HLE(_ZN2nn3hid6detail18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE) {
    vibration_send(ARG(0), ARG(1));
    RET(0);
}
HLE(_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi) {
    for (int i = 0; i < (int)ARG(2) && i < 8; i++) vibration_send(ARG(0) + 4 * (uint64_t)i, ARG(1) + 16 * (uint64_t)i);
    RET(0);
}
HLE(_ZN2nn3hid6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE) {
    vibration_value_idle(ARG(0));
    RET(0);
}
HLE(_ZN2nn3hid6detail25SendVibrationGcErmCommandERKNS0_21VibrationDeviceHandleERKNS0_21VibrationGcErmCommandE) { RET(0); }
HLE(_ZN2nn3hid6detail30GetActualVibrationGcErmCommandEPNS0_21VibrationGcErmCommandERKNS0_21VibrationDeviceHandleE) {
    G32(ARG(0)) = 0;   /* Stop */
    RET(0);
}
HLE(_ZN2nn3hid6detail24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE) { *(uint8_t *)GP(ARG(0)) = 1; RET(0); }
HLE(_ZN2nn3hid6detail21EnqueueVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE) {
    vibration_send(ARG(0), ARG(1));
    RET(0);
}
HLE(_ZN2nn3hid6detail28FlushEnqueuedVibrationValuesEv) { RET(0); }

/* ---- (mkw-recomp) the touch screen: none touched. GetTouchScreenStates<16>(TouchScreenState<16>*, int count) ->
   states written: one, with no touches (the lifted SDK version read the touch screen's shared memory, which this
   runtime does not have). TouchScreenState<16>: {s64 sampling number, s32 count, s32 reserved, TouchState[16]}. */
HLE(_ZN2nn3hid21InitializeTouchScreenEv) {}
HLE(_ZN2nn3hid20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi) {
    static volatile LONG64 sampling;
    if ((int)ARG(1) < 1) { RET(0); return; }
    memset(GP(ARG(0)), 0, 16 + 16 * 0x28);
    G64(ARG(0)) = (uint64_t)InterlockedIncrement64(&sampling);
    RET(1);
}
