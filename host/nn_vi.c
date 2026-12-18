/* nn::vi for MKW (TOTKPort's nn_vi.c is bound to its renderer and TOTK's frame pacing): the default display, one
   layer, and the display's vsync event, signaled at 60 Hz by a host thread. HDR and VRR are reported unsupported,
   so the game takes its SDR path. Frames are paced at the native NVN layer's window acquire (the end of this file). */
#include "hos.h"
#include "../gpu/vk/vk_api.h"   /* (HOS_OPT_HDR_*, HOS_OPT_CAMERA_SPEED: the Insert menu's HDR and Camera speed, answered by the renderer) */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __PROSPERO__
#include <errno.h>
#include <time.h>
#endif
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

void hos_system_event_init(uint64_t key, int autoclear);   /* nn_os_sync.c */
void hos_system_event_signal(uint64_t key);

static uint64_t display, layer;
static uint64_t vsync_events[8];
static volatile LONG nvsync;
static HANDLE vsync_thread;

static int fps_max(void);   /* (below: HOS_FPS_MAX) */
/* (longshot) The ticker's wait. hos_sleep_ns under a millisecond yields in a loop until the time (hos_thread.c), so an
   uncapped ticker (1 ms period) spun a core. This waits on a thread-local high-resolution waitable timer instead, as
   sleep_ns does for the game's own sleeps; the timer cannot be made: hos_sleep_ns. HOS_VSYNC_YIELD=1: hos_sleep_ns
   always, as before */
static void vsync_wait_ns(int64_t ns) {
    static _Thread_local HANDLE timer;
    static _Thread_local int tried;
    if (!tried) {
        tried = 1;
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) hos_log("vi: the vsync ticker has no high-resolution timer: it waits by yielding");
    }
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(ns / 100 > 0 ? ns / 100 : 1);   /* relative, 100 ns units */
        if (SetWaitableTimerEx(timer, &due, 0, NULL, NULL, NULL, 0)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    hos_sleep_ns(ns);
}
static void vsync_sleep(int64_t ns) {
    static int yield = -1;   /* (read once: only the ticker calls this) */
    if (yield < 0) yield = env_on("HOS_VSYNC_YIELD");
    if (yield) hos_sleep_ns(ns);
    else vsync_wait_ns(ns);
}
/* (Wonder) Local Wireless in use (set by hos_wonder_online_room below). Pia's background jobs tick on the vsync event, on the
   console always 60 a second. While a room is open the event stays at 60 Hz whatever the frame cap: the frames and their
   pacing still follow the cap. (Players reported less input delay from the others above 60 fps with it; not measured.) */
static volatile int wonder_online_hold;
#ifdef __PROSPERO__
int hos_ps5_display_mhz(void);   /* (host/ps5/hos_sdl_ps5.c) */
int hos_ps5_wait_vblank(void);
int hos_ps5_flip_counts(uint64_t *shown, uint64_t *pending);
/* The display's rate when the frame rate cap is it (60 on a 59.94 Hz mode, 120 on 119.88): 0 when they differ */
static int ps5_display_rate_mhz(int rate) {
    const int mhz = hos_ps5_display_mhz();
    return mhz > 0 && (mhz + 500) / 1000 == rate ? mhz : 0;
}
#endif
/* A frame's period at the rate cap: the display's own (16.683 ms at 59.94 Hz) on the PS5 when the cap is its rate */
static int64_t period_at(int rate) {
#ifdef __PROSPERO__
    const int mhz = ps5_display_rate_mhz(rate);
    if (mhz) return 1000000000000LL / mhz;
#endif
    return 1000000000LL / rate;
}
static DWORD WINAPI vsync_main(void *p) {
    (void)p;
    int64_t next = hos_now_ns() + 1000000000LL / fps_max();
    int ticking = 0;
    for (;;) {
        int rate = fps_max();   /* (each tick: the menu's cap changes in play) */
        if (wonder_online_hold && rate > 60) rate = 60;
        if (rate != ticking) {
            ticking = rate;
            hos_log("vi: the vsync event ticks at %d Hz%s", rate, wonder_online_hold && fps_max() > 60 ? " (a Local Wireless room: Pia's clock)" : "");
        }
        const int64_t period = period_at(rate);
#ifdef __PROSPERO__
        /* (the cap at the display's rate: each event at the display's own vblank, so the frames neither drift against
           the scan-out nor land on its edge) */
        if (ps5_display_rate_mhz(rate) && hos_ps5_wait_vblank()) {
            static int told;
            if (!told++) hos_log("vi: the vsync event follows the display's vblank (%.3f Hz)", hos_ps5_display_mhz() / 1000.0);
            next = hos_now_ns() + period;
            for (LONG i = 0; i < nvsync; i++) hos_system_event_signal(vsync_events[i]);
            continue;
        }
#endif
        const int64_t now = hos_now_ns();
#ifdef __PROSPERO__
        /* (the console's timed sleeps wake up to a millisecond or more late, and a late event moved the frame against
           the display's vblank: slept to a millisecond before the time, then spun to it. HOS_PS5_TICK_SPIN_US sets
           the spin, 0: the sleep alone) */
        if (next > now) {
            static int64_t spin_ns = -1;
            if (spin_ns < 0) spin_ns = getenv("HOS_PS5_TICK_SPIN_US") ? atoll(getenv("HOS_PS5_TICK_SPIN_US")) * 1000 : 1000000;
            const int64_t wake = next - spin_ns;
            if (wake > now) {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                int64_t mono = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec + (wake - now);
                ts.tv_sec = (time_t)(mono / 1000000000LL), ts.tv_nsec = (long)(mono % 1000000000LL);
                while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
            }
            while (hos_now_ns() < next) __builtin_ia32_pause();
            {   /* (how late the ticks were, every 5 s) */
                static int64_t late_max, late_sum, ticks, window;
                const int64_t late = hos_now_ns() - next;
                late_sum += late, ticks++;
                if (late > late_max) late_max = late;
                if (!window) window = next;
                if (next - window >= 5000000000LL) {
                    hos_log("vi: vsync ticks: %lld, late %.3f ms on average, %.3f ms at most (period %.3f ms)", (long long)ticks,
                            late_sum / 1e6 / ticks, late_max / 1e6, period / 1e6);
                    late_max = late_sum = ticks = 0, window = next;
                }
            }
        }
#else
        if (next > now) vsync_sleep(next - now);
#endif
        next += period;
        if (next < hos_now_ns()) next = hos_now_ns() + period;   /* (fell behind: no burst of vsyncs) */
        for (LONG i = 0; i < nvsync; i++) hos_system_event_signal(vsync_events[i]);
    }
    return 0;
}

/* nn::vi::Initialize() */
HLE(_ZN2nn2vi10InitializeEv) {}

/* nn::vi::OpenDefaultDisplay(nn::vi::Display**) -> Result */
HLE(_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE) {
    if (!display) display = hos_sys_alloc(0x100, 16);
    G64(ARG(0)) = display;
    RET(0);
}

/* nn::vi::CreateLayer(nn::vi::Layer**, nn::vi::Display*) -> Result */
HLE(_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE) {
    if (!layer) layer = hos_sys_alloc(0x100, 16);
    G64(ARG(0)) = layer;
    RET(0);
}

/* nn::vi::GetDisplayVsyncEvent(nn::os::SystemEventType*, nn::vi::Display*) -> Result */
HLE(_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE) {
    hos_system_event_init(ARG(0), 1);
    {   /* (longshot) under a lock: two threads checked the count at once and wrote past the table */
        static SRWLOCK vsync_lock = SRWLOCK_INIT;
        AcquireSRWLockExclusive(&vsync_lock);
        if (nvsync < (LONG)(sizeof vsync_events / sizeof vsync_events[0])) {
            vsync_events[nvsync] = ARG(0);
            InterlockedIncrement(&nvsync);
        }
        ReleaseSRWLockExclusive(&vsync_lock);
    }
    if (!vsync_thread) vsync_thread = CreateThread(NULL, 0, vsync_main, NULL, 0, NULL);
    RET(0);
}

/* nn::vi::QueryDisplayHdrStatus(bool* on, HdrOutputFormat*, unsigned short* max nits, Display const*) -> Result */
/* (longshot) the Insert menu's HDR set to Native on an HDR10 swapchain: an HDR10 display (format 1, which makes the game present PQ
   codes in 10 bits) of the menu's peak; otherwise SDR, as a desktop window is */
HLE(_ZN2nn2vi21QueryDisplayHdrStatusEPbPNS0_15HdrOutputFormatEPtPKNS0_7DisplayE) {
    const int native = rx_option(HOS_OPT_HDR_NATIVE, 0);
    *(uint8_t *)GP(ARG(0)) = (uint8_t)native;
    if (ARG(1)) G32(ARG(1)) = native ? 1 : 0;
    if (ARG(2)) *(uint16_t *)GP(ARG(2)) = native ? (uint16_t)rx_option(HOS_OPT_HDR_PEAK, 1000) : 0;
    static int logged = -1;
    if (logged != native) logged = native, hos_log("vi: QueryDisplayHdrStatus -> %s", native ? "HDR10 (the game's native HDR)" : "SDR");
    RET(0);
}
/* nn::vi::QueryDisplayHdrPaperWhite(unsigned short*, Display const*) -> Result */
HLE(_ZN2nn2vi25QueryDisplayHdrPaperWhiteEPtPKNS0_7DisplayE) {
    *(uint16_t *)GP(ARG(0)) = rx_option(HOS_OPT_HDR_NATIVE, 0) ? (uint16_t)rx_option(HOS_OPT_HDR_WHITE, 203) : 203;
    RET(0);
}
/* nn::vi::QueryDisplayVrrSupported(bool*, Display const*) -> Result */
HLE(_ZN2nn2vi24QueryDisplayVrrSupportedEPbPKNS0_7DisplayE) {
    *(uint8_t *)GP(ARG(0)) = 0;
    RET(0);
}
HLE(_ZN2nn2vi23SetDisplayVrrCapabilityEPNS0_7DisplayEb) { RET(0); }
HLE(_ZN2nn2vi28SetLayerExtendedSwapIntervalEPNS0_5LayerEii) { RET(0); }
HLE(_ZN2nn2vi30ClearLayerExtendedSwapIntervalEPNS0_5LayerE) { RET(0); }

/* nn::vi::GetNativeWindow(void**, nn::vi::Layer*) -> Result: a window object (NVN builds its window on it; the
   native NVN layer only keeps the pointer) */
HLE(_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE) {
    static uint64_t window;
    if (!window) window = hos_sys_alloc(0x100, 16);
    G64(ARG(0)) = window;
    hos_log("vi: GetNativeWindow -> %#llx", (unsigned long long)window);
    RET(0);
}

/* ---- frame pacing for the native NVN layer's window (nvn_native.c) ----
   The game acquires a window texture before each frame and presents it after; on the console the acquire blocks
   while every texture waits for the display. Here the acquire waits for the frame's display time: the present
   interval's vsyncs (1: 60 fps, 2: 30) after the last present, so the game runs at the display's rate.
   HOS_NO_PACING=1: as fast as it can. */
static volatile int present_interval = 1;
/* (longshot) The frame rate cap past the console's 60, the Insert menu's Game frame rate cap (frame_rate_cap=): the display pacing's
   interval, the game's own limiter (+0xfc) and the vsync event go up to it, and the game's time step is the frames' own time
   (realtime_step), so the game is not sped up. Uncapped is a cap of 1000 (FPS_UNCAPPED), the pacing's 1 ms: the frames
   come as fast as the PC makes them (a display that waits for its refresh, V-Sync On, still holds them to its rate).
   The row applies in play: fps_refresh reads it (HOS_OPT_FPS_CAP) at each present, and realtime_step gives the game back its
   own limiter and step when the cap comes down. HOS_FPS_MAX=30 or <61-1000> goes over the row for a run, with any number (a 75 or
   100 Hz screen) where the row has steps. Unset or 60: 60, as on the console */
int hos_ini_option(const char *key, int otherwise);   /* (nn_applet.c) */
int rx_option(int id, int otherwise);
enum { FPS_UNCAPPED = 1000, FPS_MOVIE = 240 };   /* (FPS_MOVIE: the pacing while a movie plays, issue #73, below) */
/* (longshot, issue #73: the wall time of the movie player's last update, ns, 0 before the first: stamped at the top of
   hos_movie_frames (the lift calls it once per update of a movie player, f_83b7c710) and watched by fps_refresh at each
   present. Fresh means a movie is playing: the player takes at most one picture per update, and at the console's 60 the
   updates follow a 60 fps loop that lands short of the movie's 59.95 pictures a second, so pictures get skipped: on a
   Deck OLED 48.3 acquisitions/s at cap 60 skipped 1,055-1,156 of the intro's 5,947, and 54/s at cap 240 skips 526-585
   (later movies 4-86 of 1,800), game clock 0.998-1.005, picture and sound within 34 ms. A movie that stops updates for
   over MOVIE_STALE_NS is over: fps_refresh comes back to the game's cap, so play keeps the 60 the game asked for) */
static volatile uint64_t movie_seen_at;
static const int64_t MOVIE_STALE_NS = 250000000LL;   /* (a quarter second: three 60 fps frames of grace) */
static volatile int fps_now;   /* (the cap this present runs at, 0 before the first: fps_refresh) */
static int fps_of(int want) { return want == 30 ? 30 : want > 60 ? (want > FPS_UNCAPPED ? FPS_UNCAPPED : want) : 60; }
static void fps_refresh(void) {
    /* (the Insert menu's Frame rate cap, frame_rate_cap=: 0 the console's 60, then 90, 120, 144, 165, 240, 6 Uncapped, -1 the 30 FPS cap; a value
       this build does not know is 60. The options file's until the renderer answers, HOS_FPS_MAX over both) */
    static const int caps[] = {60, 90, 120, 144, 165, 240, FPS_UNCAPPED};
    enum { CAPS = sizeof caps / sizeof caps[0] };
    static int env, start, read, movie_pace;
    if (!read) {
        read = 1;
        const char *e = getenv("HOS_FPS_MAX");
        env = e ? fps_of(atoi(e)) : 0;
        start = hos_ini_option("frame_rate_cap", 0);
        movie_pace = env_on_or("HOS_MOVIE_PACE", 1);   /* (0: the movie pacing off) */
    }
    const int i = env ? 0 : rx_option(HOS_OPT_FPS_CAP, start);
    const int row = env ? env : fps_of(i == -1 ? 30 : caps[i >= 0 && i < CAPS ? i : 0]);
    int v = row;
    /* (issue #73: while a movie's player is updating, pace at FPS_MOVIE even at the console's cap: its pictures come one
       per update and the updates follow the frame loop, so a 60 fps loop undersupplies a 59.95-picture-second movie.
       Raised at each present and lowered a quarter second after the movie's last update: a game not playing a movie
       keeps exactly the cap it asked for, and one decision per present keeps the cap steady through the present (the
       limiter's raise and restore below read fps_max() more than once). A cap the row or HOS_FPS_MAX set above 60 is
       left alone - the player asked for its own pacing. Measured on a Deck OLED at cap 240: intro skips 1,055 -> 567
       of 5,947, the title's looped movies 4-86 of 1,800, game clock 0.998-1.005; middle caps measured worse than both
       ends (cap 73 skipped 1,216, later movies 465/275), so jump straight to 240 rather than nudge past 60) */
    if (movie_pace && row == 60) {
        const uint64_t seen = __atomic_load_n(&movie_seen_at, __ATOMIC_RELAXED);
        if (seen && hos_now_ns() - (int64_t)seen < MOVIE_STALE_NS) v = FPS_MOVIE;
    }
    const int was = fps_now;
    if (v == was) return;
    fps_now = v;
    if (v == FPS_MOVIE && row == 60) hos_log("vi: a movie is playing: the frame rate goes to %d for it (HOS_MOVIE_PACE=0 leaves it)", FPS_MOVIE);
    else if (was == FPS_MOVIE && row == 60) hos_log("vi: the movie is over: back to the game's frame rate cap 60");
    else if (v == FPS_UNCAPPED) hos_log("vi: frame rate uncapped: pacing, the game's limiter and its time step follow the frames");
    else if (v != 60) hos_log("vi: frame rate cap %d: pacing, the game's limiter and its time step follow it", v);
    else if (was) hos_log("vi: frame rate cap 60: the game's own limiter and step");
}
/* (Wonder) The Poplin houses' dialogue (Course5NN stages, e.g. Course510 in Petal Isles) softlocks above 60 fps: while one is
   loaded the frame cap is held at 60, and the chosen cap comes back when the world map's music opens again. After SuperWonders
   v0.7.1 (games/wonder/game.cpp). nn_fs.c OpenFile calls this with each path the game opens. */
/* Wonder #56: uncapped save loads can spawn a player before the map's
   floor catches them. Use console timing only around the world-map stage
   and static-body load; never change the chosen cap or normal gameplay. */
static volatile int64_t wonder_map_spawn_at, wonder_world_audio_at;
static int wonder_map_spawn_hold(void) {
    const int64_t at = __atomic_load_n(&wonder_map_spawn_at, __ATOMIC_RELAXED);
    return at && hos_now_ns() - at < 1500000000LL;
}
static int wonder_numbered_world(const char *s, const char *suffix) {
    return !strncmp(s, "World", 5) && s[5] == '0' &&
           s[6] >= '0' && s[6] <= '9' && s[7] >= '0' && s[7] <= '9' &&
           !strcmp(s + 8, suffix);
}
static void wonder_map_spawn_open(const char *p) {
    static const char stage[] = "/Stage/StageLoadInfo/";
    static const char body[] = "/Phive/StaticCompoundBody/";
    static const char stage_suffix[] = ".game__stage__StageLoadInfo.bgyml";
    const char *s = strstr(p, stage);
    const char *b = strstr(p, body);
    if (s) {
        s += sizeof(stage) - 1;
        if (strcmp(s, "DefaultWorldMap.game__stage__StageLoadInfo.bgyml") &&
            strcmp(s, "WorldEnding.game__stage__StageLoadInfo.bgyml") &&
            !wonder_numbered_world(s, stage_suffix)) return;
    } else if (b) {
        b += sizeof(body) - 1;
        if (strcmp(b, "WorldEnding.Nin_Ounce_NVN2.bphsc.zs") &&
            !wonder_numbered_world(b, ".Nin_Ounce_NVN2.bphsc.zs")) return;
    } else return;
    __atomic_store_n(&wonder_map_spawn_at, hos_now_ns(), __ATOMIC_RELAXED);
    if (fps_now > 240) hos_log("vi: Wonder world-map spawn: console timing while the map loads (%s)", p);
}

/* At an uncapped course entry the same collision worker faulted twice
   with an uninitialized input pointer; at 180 the course opened. Hold
   native timing through the initial resource burst instead of skipping
   that collision call. Once quiet, only a new scene can re-arm the hold. */
/* The course's music starts after its actors are ready. Keep a time
   limit for courses/restarts with cached or different music. */
enum { WONDER_COURSE_LOAD_IDLE_MS = 12000, WONDER_COURSE_LOAD_MAX_MS = 30000,
       WONDER_COURSE_LOAD_READY_MS = 3500 };
static volatile int wonder_course_load_ready;
static volatile int64_t wonder_course_load_begin, wonder_course_load_until;
static int wonder_course_has_suffix(const char *s, const char *suffix) {
    const size_t n = strlen(s), m = strlen(suffix);
    return n > m && !strcmp(s + n - m, suffix);
}
static int wonder_course_load_hold(void) {
    const int64_t until = __atomic_load_n(&wonder_course_load_until, __ATOMIC_RELAXED);
    return until && hos_now_ns() < until;
}
static void wonder_course_load_open(const char *p) {
    static const char stage[] = "/Stage/StageLoadInfo/";
    static const char bank[] = "/BancMapUnit/";
    const char *name = strstr(p, stage);
    int start = 0;
    if (name) {
        name += sizeof(stage) - 1;
        if (!strncmp(name, "Title.", 6) || !strcmp(name, "DefaultWorldMap.game__stage__StageLoadInfo.bgyml") ||
            !strncmp(name, "World", 5)) {
            __atomic_store_n(&wonder_course_load_until, 0, __ATOMIC_RELAXED);
            return;
        }
        start = !strcmp(name, "DefaultCourse.game__stage__StageLoadInfo.bgyml") ||
                wonder_course_has_suffix(name, "_Course.game__stage__StageLoadInfo.bgyml");
    } else if ((name = strstr(p, bank))) {
        name += sizeof(bank) - 1;
        start = wonder_course_has_suffix(name, "_Course.bcett.byml.zs");
    }
    if (fps_now <= 240) return;
    const int64_t idle = (int64_t)WONDER_COURSE_LOAD_IDLE_MS * 1000000;
    const int64_t now = hos_now_ns();
    int64_t until = __atomic_load_n(&wonder_course_load_until, __ATOMIC_RELAXED);
    if (start && now >= until) {
        __atomic_store_n(&wonder_course_load_ready, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&wonder_course_load_begin, now, __ATOMIC_RELAXED);
        __atomic_store_n(&wonder_course_load_until, now + idle, __ATOMIC_RELAXED);
        hos_log("vi: Wonder course load: console timing during initial asset loads (%s)", p);
    } else if (now < until && strstr(p, "/Sound/Resource/Stream/BGM_Course_")) {
        const int64_t next = now + (int64_t)WONDER_COURSE_LOAD_READY_MS * 1000000;
        __atomic_store_n(&wonder_course_load_ready, 1, __ATOMIC_RELAXED);
        if (next < until)
            __atomic_compare_exchange_n(&wonder_course_load_until, &until, next, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    } else if (now < until && !__atomic_load_n(&wonder_course_load_ready, __ATOMIC_RELAXED) &&
               (start || strstr(p, "/Pack/Actor/") || strstr(p, "/Model/") || strstr(p, "/Phive/"))) {
        const int64_t begin = __atomic_load_n(&wonder_course_load_begin, __ATOMIC_RELAXED);
        const int64_t ceiling = begin + (int64_t)WONDER_COURSE_LOAD_MAX_MS * 1000000;
        const int64_t next = now + idle < ceiling ? now + idle : ceiling;
        if (next > until)
            __atomic_compare_exchange_n(&wonder_course_load_until, &until, next, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
}

static volatile int64_t wonder_load_recover_until;
static volatile int wonder_load_recover_fps = 180;

static int wonder_course_warm_fps(void) {
    /* Diagnostic override for matching runs; the selected menu cap still
       wins if it is lower. The known-safe fallback retains 180 FPS. */
    const char *value = getenv("HOS_WONDER_LOAD_SETTLE_FPS");
    char *end;
    const long fps = value ? strtol(value, &end, 10) : 0;
    return fps >= 180 && fps <= 600 && !*end ? (int)fps : 360;
}
static int wonder_load_native_hold(void) {
    return fps_now > 240 && (wonder_map_spawn_hold() || wonder_course_load_hold());
}
static volatile int wonder_house_hold;
static int door_gateway_in_course;
void hos_wonder_scene_open(const char *p) {
    if (!p) return;
    const char *scene = strstr(p, "/Stage/StageLoadInfo/");
    if (scene) {
        scene += sizeof("/Stage/StageLoadInfo/") - 1;
        if (wonder_course_has_suffix(scene, "_Course.game__stage__StageLoadInfo.bgyml") && !strncmp(scene, "Course", 6))
            __atomic_store_n(&door_gateway_in_course, 1, __ATOMIC_RELAXED);
        else if (!strncmp(scene, "World", 5) || !strncmp(scene, "Title.", 6) ||
                 !strcmp(scene, "DefaultWorldMap.game__stage__StageLoadInfo.bgyml"))
            __atomic_store_n(&door_gateway_in_course, 0, __ATOMIC_RELAXED);
    } else {
        const char *bank = strstr(p, "/BancMapUnit/Course");
        if (bank && wonder_course_has_suffix(bank, "_Course.bcett.byml.zs"))
            __atomic_store_n(&door_gateway_in_course, 1, __ATOMIC_RELAXED);
    }

    wonder_map_spawn_open(p);
    wonder_course_load_open(p);
    if (strstr(p, "/Sound/Resource/Stream/BGM_World_")) {
        __atomic_store_n(&wonder_world_audio_at, hos_now_ns(), __ATOMIC_RELAXED);
        if (wonder_house_hold) wonder_house_hold = 0, hos_log("vi: Wonder house left for the world map: the chosen frame cap again");
        return;
    }
    const char *s = strstr(p, "/Stage/StageLoadInfo/");
    if (!s) return;
    s += 21;
    {   /* (Wonder HDR: the Title stage's menus stay SDR, vk_api.h HOS_OPT_WONDER_MENU) */
        void rx_option_set(int id, int value);
        static int title = -1;
        const int now = !strncmp(s, "Title", 5);
        if (now != title) title = now, rx_option_set(HOS_OPT_WONDER_MENU, now);
    }
    const int house = !strncmp(s, "Course5", 7) && s[7] >= '0' && s[7] <= '9' && s[8] >= '0' && s[8] <= '9' &&
                      !strcmp(s + 9, "_Course.game__stage__StageLoadInfo.bgyml");
    if (house != wonder_house_hold) {
        wonder_house_hold = house;
        hos_log("vi: Wonder house %s: %s", house ? "loading" : "left", house ? "frame cap held at 60 (its dialogue)" : "the chosen frame cap again");
    }
}
/* (Wonder) While a scripted event performs (the lifted f_800f65c0 calls this each frame, nx2/oot_patches.py), the frame cap is
   held at 60: some event commands wait on a check that passes only when the game's step is a whole frame (the world map's
   palace event, the way to Bellabel Park, stopped above 60 fps after its camera pan). The chosen cap comes back a quarter
   second after the event's last update. */
static volatile int64_t wonder_event_at;
/* NextGoTo request classification from entry/exit gateway arguments, not the script name alone. */
static uint64_t wonder_door_request;

void hos_wonder_note_gateway(uint64_t info) {
    if (info < 0x80000000ULL || !hos_mem_region(info, 0x30)) {
        __atomic_store_n(&wonder_door_request, 0, __ATOMIC_RELAXED);
        return;
    }
    const uint32_t enter = recomp_load32(NULL, info + 0x28);
    const uint32_t leave = recomp_load32(NULL, info + 0x2c);
    const int allow = enter == 6 && leave == 6 &&
        __atomic_load_n(&door_gateway_in_course, __ATOMIC_RELAXED);
    __atomic_store_n(&wonder_door_request, allow ? (uint64_t)hos_now_ns() : 0, __ATOMIC_RELAXED);
}

void hos_wonder_event_tick(void) {
    /* Switch 2 Wonder's named-event lookup (f_80130a60): the event manager's active flow and its name.
       The player model-change flow handles the short transformation pause on power-up gain or loss. */
    const uint64_t manager = recomp_load64(NULL, 0x83bb96d0ULL);
    const uint64_t flow = manager ? recomp_load64(NULL, manager + 0x60) : 0;
    const uint64_t name = flow ? recomp_load64(NULL, flow + 8) : 0;
    if (name && !strcmp(GP(name), "PlayerChangeModelGamePause")) return;
    if (name && fps_now > 60 &&
        __atomic_load_n(&door_gateway_in_course, __ATOMIC_RELAXED) && !strcmp(GP(name), "NextGoTo")) {
        const uint64_t now = (uint64_t)hos_now_ns();
        const uint64_t begin = __atomic_load_n(&wonder_door_request, __ATOMIC_RELAXED);
        if (begin && now >= begin && now - begin < 4000000000ULL) {
            static uint64_t last;
            if (__atomic_exchange_n(&last, begin, __ATOMIC_RELAXED) != begin)
                hos_log("vi: NextGoTo door pair: keeping selected FPS");
            return;
        }
    }


    __atomic_store_n(&wonder_event_at, hos_now_ns(), __ATOMIC_RELAXED);
}
/* (Wonder) Local Wireless in use (a Bellabel Park room, from nn::ldn::Initialize to Finalize: host/nn_wonder_ldn.c): holds
   the vsync event at 60 Hz (vsync_main above). The frame rate stays the player's. */
void hos_wonder_online_room(int active) {
    if (active == wonder_online_hold) return;
    wonder_online_hold = active;
    void rx_option_set(int id, int value);
    rx_option_set(HOS_OPT_WONDER_ONLINE, active);   /* (the Cheats tab locks) */
    hos_log("vi: Local Wireless %s", active ? "in use" : "stopped");
}
int hos_wonder_online_now(void) { return wonder_online_hold; }
static int wonder_event_hold(void) {
    const int64_t at = __atomic_load_n(&wonder_event_at, __ATOMIC_RELAXED);
    const int on = at && hos_now_ns() - at < 250000000;
    static int was;
    if (on != was) {
        was = on;
        hos_log("vi: Wonder event %s", on ? "performing: frame cap held at 60 (its commands)" : "over: the chosen frame cap again");
    }
    return on;
}
static int fps_max(void) {
    if (!fps_now) fps_refresh();
    if (fps_now > 60 && (wonder_house_hold || wonder_event_hold() || wonder_load_native_hold())) return 60;
    const int64_t until = __atomic_load_n(&wonder_load_recover_until, __ATOMIC_RELAXED);
    if (fps_now > 240 && until && hos_now_ns() < until) {
        const int rate = __atomic_load_n(&wonder_load_recover_fps, __ATOMIC_RELAXED);
        return rate < fps_now ? rate : fps_now;
    }
    return fps_now;
}
static int64_t next_frame_at, window_start, frames_in_window;
static volatile LONG64 presents;
int hos_vi_native_interval(Ctx *c, int requested) {
    (void)c;
    /* (longshot) OoT's frame-rate controller asks for 2, 3 or 4 vsyncs a frame whenever one runs long (480 changes a minute
       in Kokiri): paced to them, frames snapped to 33, 50 and 67 ms, the stutter, and the frame rate sat far under what the
       PC managed. With game time following the clock (the Insert menu's Real time, realtime_step), a frame is shown as soon
       as it is ready, 60 at most; the game still reads back its own interval. HOS_GAME_INTERVAL=1, or Game speed Per frame:
       paced to the game's interval, as before */
    static int game_interval = -1;
    if (game_interval < 0) game_interval = env_on("HOS_GAME_INTERVAL");
    int rx_option(int id, int otherwise);
    const int clamped = requested < 1 ? 1 : requested > 4 ? 4 : requested;
    /* (longshot) 30 has its own display period; interval 2 would pace it to 15.
       It also keeps real time even when the saved Game speed is Per frame. */
    fps_refresh();
    present_interval = fps_max() == 30 ? 1 : game_interval || !rx_option(0, 1) ? clamped : 1;
    return requested;
}
/* (longshot) The window's textures as the console's display queue has them: each present is shown at its display
   time, the later of its present and one interval after the frame shown before it, and a texture is free again once
   the frame presented after it is shown. The acquire of a frame waits for its texture: with `active` textures, the
   texture of the frame `active` back, freed when the frame after that one is shown. With three (OoT) a frame slower
   than the display waits for nothing and a fast one is held to the display's rate, two frames queued at most;
   the acquire waited for one interval after the last present before (two textures' behaviour), which held every
   frame over 16.7 ms to the next vsync step (gameplay at 27 ms frames, 5 ms of them in this sleep). HOS_VI_DOUBLE=1:
   that behaviour */
static int64_t shown_at[16];
static volatile LONG64 shown_count;
void hos_vi_native_acquire(int active) {
    static int no_pacing = -1, double_buffered = -1;
    if (no_pacing < 0) no_pacing = env_on("HOS_NO_PACING");
    if (double_buffered < 0) double_buffered = env_on("HOS_VI_DOUBLE");
    if (no_pacing || !next_frame_at) return;
    int64_t until = next_frame_at;
    if (!double_buffered && active >= 2) {
        const int64_t n = shown_count, frame = n - active + 1;   /* (the frame whose showing frees this texture) */
        until = frame >= 0 && frame < n ? shown_at[frame & 15] : 0;
    }
    const int64_t now = hos_now_ns();
    if (until > now) {
        extern volatile int64_t hos_acquire_slept_ns;   /* (host/hos_thread.c: the FPS counter's Breakdown, its pacing) */
        extern volatile int hos_fps_timing;
        hos_sleep_ns(until - now);
        if (hos_fps_timing) InterlockedAdd64(&hos_acquire_slept_ns, hos_now_ns() - now);
    }
}
/* (mkw-recomp) MKW's frame pacer (0x806bcbb0, x19 when it sets the interval: nvn_native.c): its measured frame time
   (+0x128, ticks), its running excess (+0x218) and interval (+0x214), logged with the frame rate */
volatile uint64_t hos_mkw_pacer;
/* HOS_SCAN_DT=<file prefix> (diagnostic): writes every float in guest memory between ~0.015 and ~0.04, with its
   address, four times 300 presents apart: the game's frame step is either one exact 1/60 or follows the frames */
static void scan_dt(long long presents) {
    static long long first; static const char *prefix; static int scans, read_env;
    if (!read_env) read_env = 1, prefix = getenv("HOS_SCAN_DT");
    if (!prefix) return;
    if (!first) {   /* (once <prefix>go exists) */
        if (presents % 60) return;
        char go[512];
        snprintf(go, sizeof go, "%sgo", prefix);
        FILE *g = fopen(go, "r");
        if (!g) return;
        fclose(g);
        first = presents;
    }
    if (presents < first + scans * 300 || scans >= 4) return;
    char name[512];
    snprintf(name, sizeof name, "%s%d.txt", prefix, scans++);
    FILE *f = fopen(name, "w");
    if (!f) return;
    size_t hits = 0;
    for (uint64_t a = 0x80000000ULL; a < 0x2000000000ULL && hits < 4000000;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(GP(a), &m, sizeof m)) break;
        const uint64_t size = m.RegionSize;
        if (m.State == MEM_COMMIT && (m.Protect & PAGE_READWRITE)) {
            const uint32_t *w = (const uint32_t *)m.BaseAddress;
            for (size_t i = 0; i < size / 4; i++)
                if (w[i] >= 0x3c800000 && w[i] <= 0x3d230000) {
                    fprintf(f, "%llx %08x\n", (unsigned long long)((uint8_t *)&w[i] - (uint8_t *)GP(0)), w[i]);
                    if (++hits >= 4000000) break;
                }
        }
        a = (uint64_t)((uint8_t *)m.BaseAddress - (uint8_t *)GP(0)) + size;
    }
    fclose(f);
    hos_log("vi: scan %s: %zu floats", name, hits);
}
/* (longshot) Game time follows the clock. The engine steps every frame by ratio = 60 / <the graphics module's nominal fps,
   an int at +0x2c8> (main+0x6e6cc4, f_83b6e300 makes seconds = ratio / 60 and the rest), so at 50 fps the game ran at 83%
   speed: walking the same 8 s at 52 and 33 fps went as far as those rates. Each present writes the rate of the last 5
   display intervals there, the rounding error carried to the next frame so that no time is lost; a step is at most
   1/15 s, as TotK Recomp's frame_rate.c (slower frames slow the game down, as on the console), at least 1/60 s (the game's
   own limit holds it at 60). HOS_REALTIME_STEP=0: the shipping whole steps. */
extern volatile uint64_t hos_gfx_module;
volatile int hos_fixed_resolution = 0;   /* (the lifted code reads these: nx2/oot_patches.py) */
volatile uint32_t hos_fixed_scale_bits = 0x3f800000;   /* (HOS_RES_SCALE: the fixed path's scale) */
volatile int hos_dynres_runs = 0;   /* (the dynamic path's frames: it fills fields the 3D reads, +8 +16 +168) */
volatile float hos_text_scale = 1.0f;   /* (the letters' clock of a text pane, f_80b1e140: nx2/oot_patches.py) */
/* The Insert menu's Text speed (0 Normal, 1 2x, 2 4x, 3 Instant), HOS_TEXT_SPEED=<0..3> over it: what the time of a letter
   animation's step is multiplied by. Instant: the page at once, as the game's own skip on A */
static float text_scale(const char *env, int menu) {
    const int v = env && *env ? atoi(env) : menu;
    return v == 1 ? 2.0f : v == 2 ? 4.0f : v >= 3 ? 1e6f : 1.0f;
}
volatile float hos_camera_scale = 1.0f;   /* (the right stick's camera turn speeds, f_80643f10 and three more: nx2/oot_patches.py) */
/* The Insert menu's Camera speed, in percent of the game's own turn speed (50 to 400; anything else, as without the Vulkan
   renderer's menu: the game's): what the turn speeds are multiplied by. Even the fastest of the game's own camera speeds turned
   slowly for players; it still picks the speed this multiplies */
static float camera_scale(int percent) {
    return (percent >= 50 && percent <= 400 ? percent : 100) / 100.0f;
}
volatile int hos_scene_rgba16f = 0;   /* (the scene buffer RGBA16F, not R11G11B10F, f_80672260: nx2/oot_patches.py; HDR set to
                                         Native with the PsychoV35 tone mapper: the temporal upscalers take only
                                         R11G11B10F, so Vanilla keeps it) */
volatile uint64_t hos_step_probe = 0;   /* (f_80706be0's object, set by the lifted code when the frame-time hook is in this build; its
                                            +0xd58 is the game clock in 1/60 s: nx2/oot_patches.py) */
volatile uint32_t hos_frame_seconds_bits = 0;   /* (the frame's seconds as a float's bits for that hook, 0: the game's own step) */

/* A seed leaving a pipe disables Target until the Land animation finishes. At short frame steps it can lose
   ground contact first and switch back to falling. Keep a successful contact for that actor until Target returns.
   After devall96's SuperWonders fix (PR #38), with the Switch 2 actor and AI node layouts. */
static SRWLOCK wonder_seed_lock = SRWLOCK_INIT;
static volatile uint64_t wonder_seed_actor;
static int64_t wonder_seed_started;
static int wonder_seed_landed;

static uint64_t wonder_node_actor(Ctx *c, uint64_t node) {
    const uint64_t ai = recomp_load64(c, node + 8);
    return ai ? recomp_load64(c, ai + 8) : 0;
}

static const char *wonder_actor_name(Ctx *c, uint64_t actor) {
    const uint64_t name = actor ? recomp_load64(c, actor + 0x138) : 0;
    return name ? GP(name) : "";
}

static int wonder_seed_name(const char *name) {
    return !strcmp(name, "ItemWonderFinishWonderSead") || !strcmp(name, "ItemOriFinishWonderSead");
}

static int wonder_seed_trace(void) {
    static int enabled = -1;
    int trace = __atomic_load_n(&enabled, __ATOMIC_RELAXED);
    if (trace < 0) {
        trace = env_on("HOS_WONDER_SEED_TRACE");
        __atomic_store_n(&enabled, trace, __ATOMIC_RELAXED);
    }
    return trace;
}

void hos_wonder_seed_target(Ctx *c, uint64_t node, int enabled) {
    /* The lift identifies the sensor callbacks. Check their actor and body name directly. */
    const uint64_t name = recomp_load64(c, node + 0x40) & ~3ULL;
    const uint64_t target = name ? recomp_load64(c, name) : 0;
    const char *body = target ? GP(target) : "";
    const uint64_t actor = wonder_node_actor(c, node);
    const int trace = wonder_seed_trace();
    const int pickup = !strcmp(body, "Target");

    if (trace || (!enabled && pickup && actor)) {
        const char *name = wonder_actor_name(c, actor);
        const int is_seed = wonder_seed_name(name);
        if (trace) {
            static unsigned other_calls;
            if (is_seed || (__atomic_load_n(&other_calls, __ATOMIC_RELAXED) < 32 &&
                            __atomic_fetch_add(&other_calls, 1, __ATOMIC_RELAXED) < 32))
                hos_log("vi: Wonder seed trace: sensor %s, body %.32s, actor %.40s (%#llx)",
                        enabled ? "restore" : "enter", body, name, (unsigned long long)actor);
        }
        if (!enabled && !is_seed) return;
    }
    if (!pickup || !actor) return;
    if (!enabled) hos_log("vi: Wonder Seed Target off");

    AcquireSRWLockExclusive(&wonder_seed_lock);
    if (!enabled) {
        wonder_seed_started = hos_now_ns();
        wonder_seed_landed = 0;
        __atomic_store_n(&wonder_seed_actor, actor, __ATOMIC_RELAXED);
    } else if (wonder_seed_actor == actor) {
        __atomic_store_n(&wonder_seed_actor, 0, __ATOMIC_RELAXED);
        hos_log("vi: Wonder Seed Target on");
    }
    ReleaseSRWLockExclusive(&wonder_seed_lock);
}

void hos_wonder_seed_contact(Ctx *c, uint64_t node) {
    const int trace = wonder_seed_trace();
    const uint64_t tracked = __atomic_load_n(&wonder_seed_actor, __ATOMIC_RELAXED);
    if (!tracked && !trace) return;
    const uint64_t actor = wonder_node_actor(c, node);
    if (trace) {
        const char *name = wonder_actor_name(c, actor);
        static unsigned samples;
        if (__atomic_load_n(&samples, __ATOMIC_RELAXED) < 32 &&
            __atomic_fetch_add(&samples, 1, __ATOMIC_RELAXED) < 32)
            hos_log("vi: Wonder seed trace: contact callback, actor %.40s (%#llx)",
                    name, (unsigned long long)actor);
        if (wonder_seed_name(name)) {
            static _Thread_local uint64_t last_actor;
            static _Thread_local int last_contact;
            const uint64_t result = recomp_load64(c, node + 0x30) & ~3ULL;
            const int contact = result ? (int)recomp_load8(c, result) : -1;
            if (actor != last_actor || contact != last_contact) {
                hos_log("vi: Wonder seed trace: seed contact %d, tracking %d (%#llx)",
                        contact, actor == tracked, (unsigned long long)actor);
                last_actor = actor;
                last_contact = contact;
            }
        }
    }
    if (!tracked) return;
    AcquireSRWLockExclusive(&wonder_seed_lock);
    if (wonder_seed_actor && hos_now_ns() - wonder_seed_started >= 3000000000LL) {
        if (trace) hos_log("vi: Wonder seed trace: tracking expired (landed %d)", wonder_seed_landed != 0);
        __atomic_store_n(&wonder_seed_actor, 0, __ATOMIC_RELAXED);
    }

    if (actor && actor == wonder_seed_actor) {
        const uint64_t result = recomp_load64(c, node + 0x30) & ~3ULL;
        if (result) {
            const uint32_t bits = __atomic_load_n(&hos_frame_seconds_bits, __ATOMIC_RELAXED);
            float seconds;
            memcpy(&seconds, &bits, sizeof(seconds));
            if (recomp_load8(c, result)) {
                if (!wonder_seed_landed) wonder_seed_landed = 1;
            } else if (wonder_seed_landed && seconds > 0 && seconds < 1.0f / 60.0f) {
                recomp_store8(c, result, 1);
                if (wonder_seed_landed == 1) {
                    wonder_seed_landed = 2;
                    hos_log("vi: Wonder Seed kept ground contact");
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&wonder_seed_lock);
}
/* Switch 2 Wonder's vertical course camera updates in units of 60 Hz frames. */
static float wonder_camera_load_float(Ctx *c, uint64_t at) {
    uint32_t bits = recomp_load32(c, at);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

/* CourseCameraScroll::update_: Switch 1's tested correction, mapped to Switch 2.
   The vertical target is already proportional to step; applying step again makes the camera too slow.
   Apply it in both directions, including the descent after a Wonder effect has ended. */
uint64_t hos_wonder_camera_scroll_owner(Ctx *c, uint64_t node) {
    if(fps_max()<=60) return 0;
    const uint64_t actor=wonder_node_actor(c,node);
    const uint64_t impl=actor?recomp_load64(c,actor+0x1f0):0;
    const uint64_t comps=impl?recomp_load64(c,impl+0x210):0;
    if(!comps || recomp_load32(c,impl+0x208)<=0x4b) return 0;
    return recomp_load64(c,comps+0x258);
}

static float wonder_camera_scroll_delta(float delta, float ratio) {
    const float scale=0.5f / -expm1f(-0.6931471805599453f*ratio);
    return fminf(fmaxf(delta*scale,-0.75f*ratio),0.75f*ratio);
}

void hos_wonder_camera_scroll_after(Ctx *c, uint64_t node, uint64_t pcam, uint32_t y_bits, uint32_t speed_bits) {
    if(!pcam) return;
    const float ratio=wonder_camera_load_float(c,node+0x104);
    if(!(ratio>0.01f && ratio<0.99f)) return;
    float before_y,before_speed;
    memcpy(&before_y,&y_bits,4);memcpy(&before_speed,&speed_bits,4);
    const float speed=wonder_camera_load_float(c,node+0xf4);
    const float delta=speed-before_speed;
    if(fabsf(delta)>1e-6f) {
        const float k=-expm1f(-0.2876820724517809f*ratio);
        const float target=(before_speed+delta/k)/ratio;
        const float fixed=before_speed+fminf(fmaxf(k*(target-before_speed),-0.1f),0.1f);
        uint32_t bits;memcpy(&bits,&fixed,4);recomp_store32_sp(c,node+0xf4,bits);
    }
    const float overshoot=wonder_camera_load_float(c,node+0xac);
    if(fabsf(overshoot)<1.5f*ratio-1e-3f) return;
    const float after_y=wonder_camera_load_float(c,pcam+0x2c);
    const float step_y=after_y-before_y;
    const float fixed_step=wonder_camera_scroll_delta(step_y,ratio);
    const float extra=fixed_step-step_y;
    if(fabsf(extra)<=1e-6f) return;
    const float fixed_y=before_y+fixed_step;
    const float target_y=wonder_camera_load_float(c,pcam+0x38)+extra;
    uint32_t bits;memcpy(&bits,&fixed_y,4);recomp_store32_sp(c,pcam+0x2c,bits);
    memcpy(&bits,&target_y,4);recomp_store32_sp(c,pcam+0x38,bits);

}

/* Switch 1's keep-jump workaround, with the Switch 2 player layout. Keep history per node/owner.
   The wrapper runs before the original update and samples its flag after the original returns. */
static SRWLOCK wonder_float_lock = SRWLOCK_INIT;
static struct { uint64_t node, impl, used; unsigned active; } wonder_float_players[64];
static uint64_t wonder_float_serial;

static uint64_t wonder_float_value(Ctx *c, uint64_t bb, uint64_t key_at, int flag) {
    const uint32_t key = recomp_load32(c, key_at);
    if (!bb || key >= recomp_load32(c, bb + (flag ? 0x198 : 0xa8))) return 0;
    const uint64_t values = recomp_load64(c, bb + (flag ? 0x1a0 : 0xb0));
    return values ? values + (flag ? key : 4ULL * key) : 0;
}

void hos_wonder_float_gravity(Ctx *c, uint64_t node, int after) {
    if (!node) return;
    const uint64_t link = recomp_load64(c, node + 8);
    const uint64_t actor = link ? recomp_load64(c, link + 8) : 0;
    const uint64_t impl = actor ? recomp_load64(c, actor + 0x1f0) : 0;
    const uint64_t bb = actor ? recomp_load64(c, actor + 0x1f8) : 0;
    const uint64_t components = impl ? recomp_load64(c, impl + 0x210) : 0;
    const uint64_t pc = components && recomp_load32(c, impl + 0x208) > 0x24
            ? recomp_load64(c, components + 0x120) : 0;
    if (!pc || !bb) return;
    const uint64_t flag = wonder_float_value(c, bb, pc + 0x31c, 1);
    if (!flag) return;
    AcquireSRWLockExclusive(&wonder_float_lock);
    unsigned slot = 0, oldest = 0;
    while (slot < 64 && (wonder_float_players[slot].node != node || wonder_float_players[slot].impl != impl)) {
        if (wonder_float_players[slot].used < wonder_float_players[oldest].used) oldest = slot;
        slot++;
    }
    if (slot == 64) {
        slot = oldest;
        wonder_float_players[slot].node = node;
        wonder_float_players[slot].impl = impl;
        wonder_float_players[slot].active = 0;
    }
    wonder_float_players[slot].used = ++wonder_float_serial;
    const unsigned was_active = wonder_float_players[slot].active;
    if (after) wonder_float_players[slot].active = (recomp_load8(c, flag) & 1u) != 0;
    ReleaseSRWLockExclusive(&wonder_float_lock);
    if (after || !was_active || !(recomp_load8(c, node + 0x18) & 2u)) return;

    const uint32_t bits = __atomic_load_n(&hos_frame_seconds_bits, __ATOMIC_RELAXED);
    float seconds;
    memcpy(&seconds, &bits, sizeof seconds);
    const float ratio = seconds * 60.0f;
    if (!(ratio > 0.01f && ratio < 0.99f)) return;
    const uint64_t keep = wonder_float_value(c, bb, pc + 0x2ac, 1);
    const uint64_t area = wonder_float_value(c, bb, pc + 0x320, 1);
    const uint64_t mode = wonder_float_value(c, bb, pc + 0x380, 0);
    const uint64_t gravity = wonder_float_value(c, bb, node + 0x64, 0);
    if (!keep || !area || !mode || !gravity || !(recomp_load8(c, keep) & 1u) ||
        !(recomp_load8(c, area) & 1u) || recomp_load32(c, mode) != 1 || recomp_load32(c, gravity) != 6) return;
    const float velocity = wonder_camera_load_float(c, impl + 0x32c);
    if (!(velocity > 0.0f && velocity < 39.1f)) return;
    const float corrected = 39.1f;
    uint32_t corrected_bits;
    memcpy(&corrected_bits, &corrected, sizeof corrected_bits);
    recomp_store32_sp(c, impl + 0x32c, corrected_bits);
    recomp_store8_sp(c, flag, 1);
    static unsigned logged;
    if (__atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED) < 12)
        hos_log("wonder: Switch 1 float bypass restored speed %.3f -> 39.1 (step %.3f)", velocity, ratio);
}

volatile uint64_t hos_wonder_step_probe = 0;    /* (Wonder: its frame function's x19, set by the lifted step hook: nx2/oot_patches.py) */
/* A movie's frame count while the frames' time is given (a Frame rate cap above 60): how many 60ths of a second this update of
   that movie player is worth, the rest carried to its next one, so the count the cutscene's cues are placed by keeps the clock
   as the movie's picture does (otherwise the narration runs ahead above 60 fps). 1, the game's own step, otherwise, and with
   HOS_FPS_MOVIE=0 (for comparisons). Called by the lifted f_83b7c710 (nx2/oot_patches.py).
   The step is more than 1 when a frame takes longer than a 60th (up to 4, realtime_step's longest), and the count then passes
   values over. The timeline does not need each one: it fires the events whose time lies between its last frame and the new one,
   walking a list sorted by time (f_8124cfc0, which the in-engine timelines run with a rate times the time step). Measured at 36
   fps under a cap of 120, steps of 1 and 2 all the way: every narration line and the rumble as at 60. A step held at 1 would
   lose that time instead, and the cues would come late, as they do at a cap of 60 under 60 fps. */
uint32_t hos_movie_frames(uint64_t player) {
    enum { PLACES = 16 };
    /* (longshot, issue #73: a movie player just updated - fps_refresh watches this and paces the movie, above. First
       thing, before the frame time is read: at the console's cap the bits are 0 and the return below is the movie's
       normal path - it still needs the pacing) */
    __atomic_store_n(&movie_seen_at, (uint64_t)hos_now_ns(), __ATOMIC_RELAXED);
    const uint32_t bits = __atomic_load_n(&hos_frame_seconds_bits, __ATOMIC_RELAXED);   /* (realtime_step writes it at each present) */
    if (!bits) return 1;
    static SRWLOCK lock = SRWLOCK_INIT;
    static int timed = -1;   /* (these four under the lock) */
    static struct { uint64_t player, used; double part; } carry[PLACES];
    static uint64_t calls;
    static unsigned made;
    float secs;
    uint32_t n = 1;
    memcpy(&secs, &bits, 4);
    AcquireSRWLockExclusive(&lock);
    if (timed < 0) timed = env_on_or("HOS_FPS_MOVIE", 1);
    if (timed) {
        int i = 0;
        while (i < PLACES && carry[i].player != player) i++;
        if (i == PLACES) {
            /* (a player not seen yet takes the place used longest ago, so a movie that plays keeps its own while others come
               and go: its count is exact while no more than PLACES players, itself among them, update in turn. It starts at a part
               of a 60th drawn from a hash of how many places were made: with that many players at once every update is a first
               one, and each count then still grows by the frames' time on average, whatever the number of players, instead of
               standing still. A sequence with a fixed step, the golden ratio's multiples, stood still for one player in 233) */
            uint32_t x = made++;
            x ^= x >> 16, x *= 0x85ebca6bu, x ^= x >> 13, x *= 0xc2b2ae35u, x ^= x >> 16;   /* (MurmurHash3's last step) */
            i = 0;
            for (int k = 1; k < PLACES; k++)
                if (carry[k].used < carry[i].used) i = k;
            carry[i].player = player, carry[i].part = x / 4294967296.0;
        }
        carry[i].used = ++calls;
        carry[i].part += (double)secs * 60.0;
        n = (uint32_t)carry[i].part;
        carry[i].part -= n;
    }
    ReleaseSRWLockExclusive(&lock);
    return n;
}
/* (longshot) Whether the carries below keep the fractions of the game's step per counter: while the frames' own time is the step
   (a cap other than 60), and at a cap of 60 while the rate the game was given (+0x2c8, realtime_step's) makes a step 60 / rate
   that is not a whole frame (HOS_FRAME_CARRY, on). 46 fps steps 1.30, and the game's cuts counted 46 whole frames a second, not
   60: the time of day, the water's ripples, the floor web and the Scarecrow's Song ran at 77 %. A rate of 60, 30, 20 or 15 (steps
   1, 2, 3, 4), Per frame's 60, and a cap above 60 without the frames' time (HOS_FPS_STEP=0) are cut as the game cuts them, as
   before. The rate is read where the game reads it, so the decision follows the step the game makes from it */
static int carry_fractions(void) {
    if (__atomic_load_n(&hos_frame_seconds_bits, __ATOMIC_RELAXED) != 0) return 1;
    static int on = -1;   /* (read by the game's threads) */
    int v = __atomic_load_n(&on, __ATOMIC_RELAXED);
    if (v < 0) v = env_on_or("HOS_FRAME_CARRY", 1), __atomic_store_n(&on, v, __ATOMIC_RELAXED);
    const uint64_t mod = hos_gfx_module;
    if (!v || !mod || fps_now != 60) return 0;
    const int rate = __atomic_load_n((const int *)GP(mod + 0x2c8), __ATOMIC_RELAXED);
    return rate >= 15 && rate <= 60 && 60 % rate != 0;
}
/* (nx2/oot_patches.py patch_whole_frames) the whole frames a game counter at `at` takes for an amount of the frame step (its
   float's bits): with the frames' own time as the step, their fractions carried per counter; else cut as the game cuts it */
#include "frame_whole.h"
static FrameWhole frame_whole_state;
static SRWLOCK frame_whole_lock = SRWLOCK_INIT;   /* (the game's update threads) */
/* (HOS_FPS_LOG, every 3000 calls: the whole frames the counters took against the step they were handed, 1.000 while their
   fractions are kept, under 1 while they are cut: (int)(2 * 1.30) / 2.6 = 0.77 for the time of day at 46 fps. Under the lock) */
static void whole_seen(uint32_t amount_bits, uint32_t times, uint32_t whole, int carry) {
    static int log_on = -1;
    static double asked;
    static uint64_t given, calls;
    if (log_on < 0) log_on = env_on("HOS_FPS_LOG");
    float amount;
    memcpy(&amount, &amount_bits, 4);
    if (!log_on || !(amount > 0.0f) || amount >= 2147483648.0f) return;
    asked += (double)amount * times, given += whole;
    if (++calls % 3000) return;
    hos_log("vi: whole-frame counters took %llu whole frames for %.1f of the step (%.3f), fractions %s", (unsigned long long)given,
            asked, given / asked, carry ? "kept" : "cut");
    asked = 0, given = 0;
}
/* These three Wonder actions need integer ticks for their original guest
   counters. Their clocks advance at the game's rate, with no global change
   to the meaning of either FCVTAS or FCVTZS. Keep stock at 60 Hz and below. */
#include "wonder_actor_ticks.h"
static WonderActorTicks wonder_actor_state;
static SRWLOCK wonder_actor_ticks_lock = SRWLOCK_INIT;

void hos_wonder_actor_ticks_reset(uint64_t node, uint32_t kind) {
    AcquireSRWLockExclusive(&wonder_actor_ticks_lock);
    wonder_actor_ticks_reset(&wonder_actor_state, node, kind);
    ReleaseSRWLockExclusive(&wonder_actor_ticks_lock);
}

uint32_t hos_wonder_actor_ticks(uint64_t node, uint32_t kind, uint32_t bits, uint32_t stock) {
    float step;
    memcpy(&step, &bits, sizeof step);
    const int timed = __atomic_load_n(&fps_now, __ATOMIC_RELAXED) > 60
                      && __atomic_load_n(&hos_frame_seconds_bits, __ATOMIC_RELAXED) != 0;
    AcquireSRWLockExclusive(&wonder_actor_ticks_lock);
    uint32_t whole = wonder_actor_ticks(&wonder_actor_state, node, kind, step, stock, timed);
    ReleaseSRWLockExclusive(&wonder_actor_ticks_lock);
    return whole;
}


uint32_t hos_frame_whole(uint64_t at, uint32_t amount_bits) {
    AcquireSRWLockExclusive(&frame_whole_lock);
    const int carry = carry_fractions();
    const uint32_t whole = frame_whole(&frame_whole_state, at, amount_bits, carry);
    whole_seen(amount_bits, 1, whole, carry);
    ReleaseSRWLockExclusive(&frame_whole_lock);
    return whole;
}
/* (the same for a counter that runs `times` substeps a frame: the whole substeps, so a frame above 60 fps runs some of them
   instead of all or none) */
uint32_t hos_frame_whole_times(uint64_t at, uint32_t amount_bits, uint32_t times) {
    AcquireSRWLockExclusive(&frame_whole_lock);
    const int carry = carry_fractions();
    const uint32_t whole = frame_whole_times(&frame_whole_state, at, amount_bits, times, carry);
    whole_seen(amount_bits, times, whole, carry);
    ReleaseSRWLockExclusive(&frame_whole_lock);
    return whole;
}
/* (Wonder, nx2/oot_patches.py patch_exb_step_cast) the logic graphs' expressions count frames with CastToInt(StepRate()): above
   60 fps the step (0.25 at 240) is cut to 0 and the counter never moves (Roy's Showdown, #37). StepRate tells which float it
   wrote and for which expression (begin: its address and context, end: its bits), per thread; the cast of that same float
   hands out its whole frames with the fractions kept per counter (the context and the address), in a table of its own so the
   graphs and the game's other counters do not evict each other. -1: any other cast, or a step that is cut as the game cuts it. */
static FrameWhole exb_whole_state;
static __thread struct { uint64_t out, ctx; uint32_t bits; int ready; } exb_step;
void hos_exb_step_begin(uint64_t out, uint64_t ctx) {
    exb_step.out = out, exb_step.ctx = ctx, exb_step.ready = 0;
}
void hos_exb_step_end(uint32_t bits) {
    exb_step.bits = bits, exb_step.ready = 1;
}
int64_t hos_exb_step_int(uint64_t at, uint32_t bits) {
    if (!exb_step.ready || at != exb_step.out || bits != exb_step.bits) return -1;
    exb_step.ready = 0;
    float step;
    memcpy(&step, &bits, 4);
    if (!(step > 0.0f && step < 1.0f)) return -1;   /* (stopped, or whole frames or more: the game's cut is right) */
    AcquireSRWLockExclusive(&frame_whole_lock);
    const int carry = carry_fractions();
    const uint32_t whole = carry ? frame_whole(&exb_whole_state, exb_step.ctx * 0x9e3779b97f4a7c15ULL ^ at, bits, 1) : 0;
    if (carry) whole_seen(bits, 1, whole, carry);
    ReleaseSRWLockExclusive(&frame_whole_lock);
    return carry ? (int64_t)whole : -1;
}
/* (nx2/oot_patches.py patch_loop_steps, patch_loop_pose) the step of an animation entry's clock, and the time a skeleton is drawn at,
   for a loop of one frame or less while the frames' own time is the step: whole frames, and the loop's start (host/loop_step.h,
   the frozen Zoras would twitch above a 60 cap), and at a cap of 60 while the step is not a whole frame (carry_fractions).
   Anything else, and a whole step, as the game has it. */
#include "loop_step.h"
static LoopStep loop_step_state;
static SRWLOCK loop_step_lock = SRWLOCK_INIT;   /* (the game's update threads) */
uint32_t hos_loop_step(uint64_t at, uint32_t step_bits, uint32_t start_bits, uint32_t end_bits) {
    const int timed = carry_fractions();
    if (!timed || !loop_is_pose(start_bits, end_bits)) return step_bits;   /* (most entries: no lock) */
    AcquireSRWLockExclusive(&loop_step_lock);
    const uint32_t whole = loop_step(&loop_step_state, at, step_bits, start_bits, end_bits, timed);
    ReleaseSRWLockExclusive(&loop_step_lock);
    return whole;
}
uint32_t hos_loop_pose(uint32_t time_bits, uint32_t start_bits, uint32_t end_bits) {
    return loop_pose(time_bits, start_bits, end_bits, carry_fractions());
}
volatile uint64_t hos_res_module = 0;   /* (f_831f3200's object, whose +0xe5c is the 3D's scale: nx2/oot_patches.py) */
/* Quantize the time step to the engine's integer nominal rate. Keep debt from a short frame even when the minimum
   step is 1/60: discarding it made alternating short/long frames advance more game time than elapsed wall time.
   Keep at most four nominal frames of debt so unpaced fast presents cannot leave a long recovery. Steps beyond
   1/15 s are still dropped, rather than caught up after a long stall. */
static int realtime_rate(double ratio, int maximum, double *carry) {
    ratio += *carry;
    if (ratio > 4.0) ratio = 4.0;
    const double least = 60.0 / maximum;
    const double bounded = ratio < least ? least : ratio;
    int fps = (int)(60.0 / bounded + 0.5);
    fps = fps < 15 ? 15 : fps > maximum ? maximum : fps;
    *carry = ratio - 60.0 / fps;
    if (*carry < -4.0) *carry = -4.0;
    return fps;
}
/* Opening the music file alone is too early (physics can still be
   initializing). Let the load cap go after the entry event and a short
   run of actual scene renders, instead of waiting out the full safety
   timeout. Keep the conservative fallback for unknown/quiet scenes. */
static int wonder_transition_render_ready(int64_t now) {
    static int64_t generation, last_frame, last_draws;
    static int scene_frames;
    const int64_t recover = __atomic_load_n(&wonder_load_recover_until, __ATOMIC_RELAXED);
    if (fps_now <= 240 || (!wonder_load_native_hold() && now >= recover)) {
        generation = last_frame = last_draws = 0;
        scene_frames = 0;
        return 0;
    }
    int64_t map_at = __atomic_load_n(&wonder_map_spawn_at, __ATOMIC_RELAXED);
    const int64_t course_at = __atomic_load_n(&wonder_course_load_begin, __ATOMIC_RELAXED);
    int64_t course_until = __atomic_load_n(&wonder_course_load_until, __ATOMIC_RELAXED);
    const int64_t event_at = __atomic_load_n(&wonder_event_at, __ATOMIC_RELAXED);
    const int map = map_at > course_at;
    const int64_t scene = map ? map_at : course_at;
    const int ready_signal = map ? (__atomic_load_n(&wonder_world_audio_at, __ATOMIC_RELAXED) >= map_at || event_at >= map_at)
                                 : __atomic_load_n(&wonder_course_load_ready, __ATOMIC_RELAXED);
    if (!scene || !ready_signal || (event_at && now - event_at < 250000000)) {
        generation = last_frame = last_draws = 0;
        scene_frames = 0;
        return 0;
    }
    int64_t frame = 0, draws = 0;
    int width = 0, height = 0;
    int rx_control_frame_info(int64_t *, int64_t *, int *, int *);
    if (!rx_control_frame_info(&frame, &draws, &width, &height)) return 0;
    if (scene != generation || frame < last_frame || draws < last_draws) {
        generation = scene;
        last_frame = frame;
        last_draws = draws;
        scene_frames = 0;
        return 0;
    }
    const int64_t count = frame - last_frame;
    if (!count) return 0;
    /* The loading/title card is a handful of UI passes; the measured
       playable scene draws hundreds. Count distinct renderer presents. */
    scene_frames = count <= 4 && draws - last_draws >= count * 150 ? scene_frames + (int)count : 0;
    last_frame = frame;
    last_draws = draws;
    if (scene_frames < (map ? 12 : 3)) return 0;
    if (map) {
        if (!__atomic_compare_exchange_n(&wonder_map_spawn_at, &map_at, 0, 0,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return 0;
    } else {
        if (__atomic_load_n(&wonder_course_load_begin, __ATOMIC_RELAXED) != scene ||
            !__atomic_compare_exchange_n(&wonder_course_load_until, &course_until, 0, 0,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return 0;
    }
    /* A rendered course is not proof its physics worker is ready for
       uncapped stepping. Colour-Switch Dungeon still faulted immediately
       when releasing straight to uncapped here. Keep the known-good 180
       cadence briefly, without keeping the visible scene locked at 60. */
    if (map) {
        __atomic_store_n(&wonder_load_recover_until, 0, __ATOMIC_RELAXED);
    } else {
        const int64_t settle = now + 1500000000LL;
        const int rate = wonder_course_warm_fps();
        __atomic_store_n(&wonder_load_recover_fps, rate, __ATOMIC_RELAXED);
        __atomic_store_n(&wonder_load_recover_until, settle, __ATOMIC_RELAXED);
        hos_log("vi: Wonder course warm-up: cap %d, start_ns=%lld, end_ns=%lld",
                rate < fps_now ? rate : fps_now, (long long)now, (long long)settle);
        /* This scene must not repeatedly re-arm on subsequent presents. */
        __atomic_store_n(&wonder_course_load_ready, 0, __ATOMIC_RELAXED);
    }
    hos_log("vi: Wonder %s picture ready: %s after %d rendered frames",
            map ? "world map" : "course", map ? "restored selected cap" : "physics warm-up", scene_frames);
    scene_frames = 0;
    return 1;
}

static void realtime_step(int64_t now) {
    fps_refresh();   /* (the menu's Game frame rate cap, in play: this present and the pacing after it run at it) */
    /* (Resolution 100% from the start: the fixed path skipped the dynamic block from the first frame, its fields stayed
       unset and the 3D came out black. The dynamic path runs a few frames first, as when the menu turns it on in game) */
    hos_fixed_resolution = !rx_option(2, 1) && hos_dynres_runs >= 30;
    {
        static const char *env;
        static int looked;
        if (!looked) looked = 1, env = getenv("HOS_TEXT_SPEED");
        hos_text_scale = text_scale(env, rx_option(5, 0));
    }
    hos_camera_scale = camera_scale(rx_option(HOS_OPT_CAMERA_SPEED, 100));
    hos_scene_rgba16f = rx_option(HOS_OPT_HDR_TONEMAP, 0) != 0;
    {   /* (the Insert menu's Resolution: the fixed path's scale in 1/10000, live; HOS_RES_SCALE
           below stays over it) */
        const int scale = rx_option(3, 0);
        if (scale > 0 && !getenv("HOS_RES_SCALE")) {
            const float v = scale / 10000.0f;
            memcpy((void *)&hos_fixed_scale_bits, &v, 4);
        }
    }
    {
        static int read_scale;
        if (!read_scale) {
            read_scale = 1;
            if (getenv("HOS_RES_SCALE")) { float v = (float)atof(getenv("HOS_RES_SCALE")); memcpy((void *)&hos_fixed_scale_bits, &v, 4); }
        }
    }
    {   /* HOS_RES_LOG=1: the 3D's scale every 300 presents. +0xe20: flags (bit 3: 0.75, bit 4: 0.5 in place of the scale),
           +0xe2c bit 3: recompute asked, +0xe50/+0xe54/+0xe58: the sizes the scale is taken against, +0xe5c: the scale */
        static int on = -1;
        static long long n;
        if (on < 0) on = env_on("HOS_RES_LOG");
        const uint64_t m = hos_res_module;
        if (on && m && !(n++ % 300)) {
            float f[4], s;
            memcpy(f, GP(m + 0xe50), sizeof f);
            memcpy(&s, (const void *)&hos_fixed_scale_bits, 4);
            hos_log("vi: res: fixed %d (scale %.3f), +0xe20 %llx, +0xe2c %x, +0xe50 %.0f %.0f %.0f, 3D scale %.3f", hos_fixed_resolution, s,
                    (unsigned long long)*(uint64_t *)GP(m + 0xe20), *(uint32_t *)GP(m + 0xe2c), f[0], f[1], f[2], f[3]);
        }
    }
    if (!hos_gfx_module && hos_wonder_step_probe) {
        /* (Wonder) Its governor asks for a rate of 30 whenever a frame runs past 15.8 ms and then steps 1/30 s a frame; shown at
           the cap that ran the game twice as fast, and any cap above 60 ran it fps / 60 times too fast. With Game speed Real time
           its one step divide (60 / rate) becomes 60 * the frames' own time: the last 5 frames averaged, snapped to the cap when
           within 6% of it, between 1/240 s (1/cap uncapped) and 1/15 s. After SuperWonders' real-time step (games/wonder). Per
           frame at a cap of 60: the game's own step. */
        static int64_t wlast;
        static double ws[5];
        static unsigned wc, wn;
        const double dt = (now - wlast) / 1e9;
        wlast = now;
        /* The governor (f_801dbee0, its object the framework + 0x258: the frame function's x0 + 0x258) picks 1 or 2 vsyncs a
           frame from the main thread's time, between a least ([+0]) and a most ([+4]), and the game steps by that choice past
           the divide above. Real time: the most is 1, so the game never takes itself for a 30 fps game; Per frame: the game's own. */
        int *most = (int *)GP(hos_wonder_step_probe + 0x258 + 4);
        static int saved_most;
        static int was_load_hold;
        const int pictured = wonder_transition_render_ready(now);
        const int load_hold = wonder_load_native_hold();
        const int release = pictured || (was_load_hold && !load_hold);
        was_load_hold = load_hold;
        if (release && !pictured) {
            __atomic_store_n(&wonder_load_recover_fps, 180, __ATOMIC_RELAXED);
            __atomic_store_n(&wonder_load_recover_until, now + 3000000000LL, __ATOMIC_RELAXED);
        }
        if (!load_hold && !rx_option(0, 1) && fps_max() == 60) {
            if (saved_most && *most == 1) *most = saved_most, saved_most = 0;
            __atomic_store_n(&hos_frame_seconds_bits, 0, __ATOMIC_RELAXED);
            return;
        }
        if (*most > 1 && *most <= 4) {
            hos_log("vi: Wonder governor: vsyncs a frame %d..%d -> %d..1 (Real time)", *(int *)GP(hos_wonder_step_probe + 0x258), *most,
                    *(int *)GP(hos_wonder_step_probe + 0x258));
            saved_most = *most, *most = 1;
        }
        /* Keep the governor pinned across the temporary load cap. Letting it
           return to a 30-Hz simulation while presenting at 60 can advance
           two ticks per frame. Keep a whole tick during the guard for
           scene initialization, then discard the paced interval on exit. */
        if (load_hold || release) {
            const float secs = load_hold ? 1.0f / 60.0f : 1.0f / fps_max();
            uint32_t bits;
            memcpy(&bits, &secs, sizeof bits);
            wc = wn = 0;
            __atomic_store_n(&hos_frame_seconds_bits, bits, __ATOMIC_RELAXED);
            if (release) hos_log("vi: Wonder load timing released: fresh game step, cap %d", fps_max());
            return;
        }
        if (dt <= 0 || dt > 0.25) { wc = wn = 0; return; }   /* (a load: the average starts again, the last step stays) */
        ws[wn++ % 5] = dt;
        if (wc < 5) wc++;
        double secs = 0;
        for (unsigned i = 0; i < wc; i++) secs += ws[i];
        secs /= wc;
        const double target = 1.0 / fps_max(), shortest = 1.0 / (fps_max() > 240 ? fps_max() : 240);
        if (secs > target * 0.94 && secs < target * 1.06) secs = target;
        secs = secs > 1.0 / 15.0 ? 1.0 / 15.0 : secs < shortest ? shortest : secs;
        const float f = (float)secs;
        uint32_t bits;
        memcpy(&bits, &f, 4);
        __atomic_store_n(&hos_frame_seconds_bits, bits, __ATOMIC_RELAXED);
        static int told;
        if (!told++) hos_log("vi: Wonder real-time step on (cap %d): the game steps by the frames' own time", fps_max());
        return;
    }
    const uint64_t mod = hos_gfx_module;
    if (!mod) return;
    {   /* (longshot) The frame limiter (f_8042cd20 sleeps to 1 / +0xfc). The engine's adaptive controller writes +0xfc when
           variable refresh is on (+0x231, f_804fc0f0), any rate from 40 up. HOS_FPS_TARGET=<fps>: that rate kept, 0: left alone;
           HOS_FPS_LOG=1: what the game asks for, every 300 presents */
        static int target = -1, log_on = -1;
        static long long n;
        if (target < 0) target = getenv("HOS_FPS_TARGET") ? atoi(getenv("HOS_FPS_TARGET")) : 0, log_on = env_on("HOS_FPS_LOG");
        int *limit = (int *)GP(mod + 0xfc);
        if (log_on && !(n++ % 300))
            hos_log("vi: frame limiter %d, vrr %d %d, nominal %d, controller +0x58.. %d %d %d %d", *limit, *(uint8_t *)GP(mod + 0x231),
                    *(uint8_t *)GP(mod + 0x232), *(int *)GP(mod + 0x2c8), *(int *)GP(mod + 0x270 + 0x58), *(int *)GP(mod + 0x270 + 0x28),
                    *(int *)GP(mod + 0x270 + 0x2c), *(int *)GP(mod + 0x270 + 0x30));
        if (log_on && !((n - 1) % 300) && hos_step_probe) {   /* (game speed: the game clock's 1/60 s units a second of wall time, 60.0 at speed 1) */
            static double clock_before;
            static int64_t at_before;
            double game_clock;
            memcpy(&game_clock, GP(hos_step_probe + 0xd58), 8);
            if (at_before && now > at_before) {
                const double rate = (game_clock - clock_before) * 1e9 / (double)(now - at_before);
                hos_log("vi: game clock %.1f: %.2f a second of wall time (speed %.3f) at %.1f fps; now_ns=%lld", game_clock, rate, rate / 60.0,
                        300e9 / (double)(now - at_before), (long long)now);
            }
            clock_before = game_clock, at_before = now;
        }
        if (target && *limit > 0 && *limit < target) *limit = target;
        /* (longshot) 30 lowers the limiter; higher caps raise it. On return to 60, restore the game's value
           from before the override, unless the game has written a new one since. */
        static int raised, game_limit;
        if (fps_max() != 60 && *limit > 0 && (fps_max() == 30 || *limit < fps_max())) {
            if (*limit != raised) game_limit = *limit;
            *limit = raised = fps_max();
        } else if (raised && *limit == raised && fps_max() != raised) {
            *limit = fps_max() != 60 ? fps_max() : game_limit;
            raised = fps_max() != 60 ? fps_max() : 0;
        }
    }
    /* (longshot) Per frame advances a 60th of game time per frame. 30 always uses wall time to avoid half speed;
       caps above 60 do too, to avoid running fast. Keep the saved preference for when the cap returns to 60. */
    static int slot_set;   /* (the rate this function last wrote: one over the cap is ours from before it came down) */
    if (!rx_option(0, 1) && fps_max() == 60) {
        int *slot = (int *)GP(mod + 0x2c8);
        __atomic_store_n(&hos_frame_seconds_bits, 0, __ATOMIC_RELAXED);   /* (the cap came down from past 60: the game's own step) */
        if ((*slot >= 15 && *slot <= 60) || (slot_set && *slot == slot_set)) *slot = slot_set = 60;
        return;
    }
    static int64_t last;
    static double samples[5], carry;
    static unsigned count, next;
    static long long steps;
    const double dt = (now - last) / 1e9;
    last = now;
    if (dt <= 0 || dt > 0.25) { count = next = 0; carry = 0; return; }   /* (a load: the average starts again) */
    /* (HOS_REALTIME_WINDOW=<1-5>: frames averaged for the step; 1: each step the last frame's own time) */
    static int window = -1;
    if (window < 0) {
        window = getenv("HOS_REALTIME_WINDOW") ? atoi(getenv("HOS_REALTIME_WINDOW")) : 5;
        window = window < 1 ? 1 : window > 5 ? 5 : window;
    }
    samples[next++ % window] = dt;
    if (count < (unsigned)window) count++;
    double sum = 0;
    for (unsigned i = 0; i < count; i++) sum += samples[i];
    /* (longshot) A cap above 60: the engine's own rate is 60 / <whole display intervals>, and its controller puts 60 back over a
       higher +0x2c8 before the step is made from it, so every frame still stepped 1/60 s and the game ran fps / 60 times too fast.
       The step is then the frames' own time at the two places the engine makes it (nx2/oot_patches.py, hos_frame_seconds_bits):
       this same average, at most 1/15 s as below and at least 1/240 s (a 1000th uncapped: a shorter frame stepped a 240th ran the
       game fast), and the rate under it stays the engine's, 60 at most.
       HOS_FPS_STEP=0, or a lift without the hook (hos_step_probe unset): the rate up to the cap, as before */
    static int timed_step = -1;
    if (timed_step < 0) timed_step = env_on_or("HOS_FPS_STEP", 1);
    const int timed = fps_max() != 60 && timed_step && hos_step_probe;
    if (timed) {
        const double secs = sum / count, shortest = 1.0 / (fps_max() > 240 ? fps_max() : 240);
        const float f = (float)(secs > 4.0 / 60.0 ? 4.0 / 60.0 : secs < shortest ? shortest : secs);
        uint32_t bits;
        memcpy(&bits, &f, 4);
        __atomic_store_n(&hos_frame_seconds_bits, bits, __ATOMIC_RELAXED);   /* (read by the game's threads) */
    } else {
        __atomic_store_n(&hos_frame_seconds_bits, 0, __ATOMIC_RELAXED);
    }
    const int top = timed ? 60 : fps_max();
    const double ratio = sum / count * 60.0;
    int *slot = (int *)GP(mod + 0x2c8);
    if (*slot < 15 || (*slot > (fps_max() < 60 ? 60 : fps_max()) && *slot != slot_set)) {
        static int logged;
        if (!logged++) hos_log("vi: the graphics module's frame rate reads %d: no real-time step", *slot);
        return;
    }
    /* The timed hook already supplies the actual frame time. Its nominal rate tracks this frame without debt. */
    double frame_carry = timed ? 0 : carry;
    const int fps = realtime_rate(ratio, top, &frame_carry);
    carry = timed ? 0 : frame_carry;
    *slot = slot_set = fps;
    if (!(steps++ % 3000)) hos_log("vi: real-time step on: ratio %.3f, game's frame rate %d", ratio, fps);
}
/* HOS_PRESENT_TRACE=<csv>: native game present-call returns, not GPU completion or display times.
   Uses the existing frame ID/clock; a forced stop can lose the last second of buffered present records. */
int hos_vi_present_trace_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *path = getenv("HOS_PRESENT_TRACE");
        enabled = path && *path;
    }
    return enabled;
}
static void present_trace(int64_t frame, int64_t now, const int64_t phases[4]) {
    static FILE *file;
    static char buffer[64 * 1024];
    static int looked;
    static int64_t last, flushed;
    if (!looked) {
        const char *path = getenv("HOS_PRESENT_TRACE");
        looked = 1;
        if (path && *path) {
            file = fopen(path, "w");
            if (!file) hos_log("vi: could not open present trace %s", path);
        }
        if (file) {
            setvbuf(file, buffer, _IOFBF, sizeof buffer);
            fputs("frame,return_ns,interval_ns,present_begin_ns,renderer_begin_ns,renderer_end_ns,vcore_back_ns\n", file);
            flushed = now;
        }
    }
    if (!file) return;
    fprintf(file, "%lld,%lld,%lld,%lld,%lld,%lld,%lld\n", (long long)frame, (long long)now,
            (long long)(frame > 1 ? now - last : 0), (long long)phases[0], (long long)phases[1],
            (long long)phases[2], (long long)phases[3]);
    last = now;
    if (now - flushed >= 1000000000LL) {
        fflush(file);
        flushed = now;
    }
}
void hos_vi_native_presented(const int64_t phases[4]) {
    static long long scan_n;
    scan_dt(++scan_n);
    {   /* HOS_FRAME_SLEEP_MS (diagnostic): slower frames, for game speed against frame rate */
        static int ms = -1;
        if (ms < 0) ms = getenv("HOS_FRAME_SLEEP_MS") ? atoi(getenv("HOS_FRAME_SLEEP_MS")) : 0;
        if (ms) hos_sleep_ns(ms * 1000000LL);
    }
    const int64_t now = hos_now_ns();
    realtime_step(now);   /* (first: it reads the menu's cap, fps_refresh) */
    const int64_t period = period_at(fps_max()) * present_interval;
    /* (longshot, PS5) HOS_PACE_GRID (on by default on the PS5): a late frame keeps the pacing's phase, as a display does: it
       is shown at the next vblank of the grid, not "now". Re-anchored at every late frame (~5% of them), the schedule moved
       against the display's real vblank by a random part of a frame each time, and the frames after it landed on the
       vblank's edge (one shown twice, the next skipped). Behind by more than half a second (a load): from now again */
    static int grid = -1;
#ifdef __PROSPERO__
    if (grid < 0) grid = env_on_or("HOS_PACE_GRID", 1);
#else
    if (grid < 0) grid = env_on("HOS_PACE_GRID");
#endif
    /* the first slot of the grid through `at` (period apart) after `now` */
    #define GRID_AFTER(at) ((at) + period * ((now - (at)) / period + 1))
    if (grid && next_frame_at && now - next_frame_at < 500000000LL)
        next_frame_at = now < next_frame_at ? next_frame_at + period : GRID_AFTER(next_frame_at);
    else
    /* (behind by more than a frame: the next one is paced from now, with no burst to catch up) */
        next_frame_at = next_frame_at && now - next_frame_at < period ? next_frame_at + period : now + period;
    {   /* (the display queue: this frame is shown one interval after the last, or now when the display waits) */
        const int64_t n = shown_count, last = n ? shown_at[(n - 1) & 15] : 0;
        if (grid && last && last + period <= now && now - last < 500000000LL)
            shown_at[n & 15] = GRID_AFTER(last);   /* (late: the grid's next vblank) */
        else
            shown_at[n & 15] = last + period > now ? last + period : now;
        shown_count = n + 1;
    }
    #undef GRID_AFTER
    const int64_t n = InterlockedIncrement64(&presents);
    present_trace(n, now, phases);
    {   /* (hookshot) the mods' cheats that are on, once a presented frame (host/cheats.c) */
        void hos_cheats_frame(void);
        hos_cheats_frame();
    }
    {   /* HOS_MKW_INTERVAL=<0|1|2>: the interval MKW's pacer is held at, through its own override (+0x210, any
           non-zero value is used as the interval): 1 (the default): a steady 60 fps; 2: 30; 0: the game's choice,
           which with frames between 16.7 and 33 ms swings between the two (25-27 fps, stutters). Its timing counts
           vsyncs, so an interval the renderer cannot keep slows the game down rather than dropping frames */
        static int forced = -1;
        if (forced < 0) forced = getenv("HOS_MKW_INTERVAL") ? atoi(getenv("HOS_MKW_INTERVAL")) : 1;
        if (hos_mkw_pacer && forced >= 0 && forced <= 2) G32(hos_mkw_pacer + 0x210) = (uint32_t)forced;
    }
    if (!window_start) window_start = now;
    frames_in_window++;
    /* (present-to-present intervals of the window, in buckets: which frames miss their vsync) */
    static int64_t last_present;
    static int hist[6];
    if (last_present) {
        const int64_t d = now - last_present;
        hist[d < 15500000 ? 0 : d < 17800000 ? 1 : d < 22000000 ? 2 : d < 30000000 ? 3 : d < 40000000 ? 4 : 5]++;
    }
    last_present = now;
    if (now - window_start >= 5000000000LL) {
        hos_log("vi: %lld frames presented (%.1f fps over the last %.1f s, interval %d)", (long long)n,
                frames_in_window * 1e9 / (double)(now - window_start), (now - window_start) / 1e9, present_interval);
        hos_log("vi: present intervals: <15.5 ms %d, 15.5-17.8 %d, 17.8-22 %d, 22-30 %d, 30-40 %d, over 40 %d", hist[0],
                hist[1], hist[2], hist[3], hist[4], hist[5]);
        memset(hist, 0, sizeof hist);
#ifdef __PROSPERO__
        {   /* (what the display showed of them: its flips against the presents of the window) */
            static uint64_t last_shown, last_presents;
            uint64_t shown, pending;
            if (hos_ps5_flip_counts(&shown, &pending)) {
                if (last_shown)
                    hos_log("vi: the display flipped %llu times for %lld presents (%llu still queued)",
                            (unsigned long long)(shown - last_shown), (long long)(n - (int64_t)last_presents),
                            (unsigned long long)pending);
                last_shown = shown, last_presents = (uint64_t)n;
            }
        }
#endif
        window_start = now, frames_in_window = 0;
        const uint64_t pacer = hos_mkw_pacer, freq = pacer ? G64(0x837de940) : 0;   /* (MKW only: nvn_native.c) */
        if (pacer && freq)
            hos_log("vi: the game's pacer: frame work %.1f ms, excess %.1f ms, interval %d",
                    (double)(int64_t)G64(pacer + 0x128) * 1e3 / (double)freq,
                    (double)(int64_t)G64(pacer + 0x218) * 1e3 / (double)freq, (int)G32(pacer + 0x214)),
            hos_log("vi: pacer raw: now %llx f0 %llx 128 %llx e8 %llx 50 %x 210 %x 22c %x freq %llu", (unsigned long long)hos_ticks(),
                    (unsigned long long)G64(pacer + 0xf0), (unsigned long long)G64(pacer + 0x128),
                    (unsigned long long)G64(pacer + 0xe8), G32(pacer + 0x50), G32(pacer + 0x210), *(const uint8_t *)GP(pacer + 0x22c),
                    (unsigned long long)freq);
    }
}
