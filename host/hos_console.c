/* (Wondershot) The game's console and the tail of its log, for the Insert menu's Debug > Show console.

   The log ring: every line hos_log writes is also kept here (the last 256 KiB, after the player's user name was taken out
   of it, as the file's lines are), whatever the run's stderr is, so the console and the menu's panel can show the lines of
   the start too, not only those from when they were switched on. hos_log_read hands them out from a position the reader keeps.

   Windows: the executable is a GUI program (nx2/build.py, RX_GUI_EXE), so a double click or the Builder's Play opens no
   console window. hos_console_start, first thing in main:
     - started from a terminal (cmd, PowerShell, Windows Terminal, a script): the game attaches to it, and its standard handles
       that the terminal did not redirect are that terminal's, as a console program's are. That terminal is not the game's to
       hide: the Debug row says so and does nothing.
     - started any other way (Explorer, the Builder, a shortcut): no console. Show console makes one (AllocConsole) and
       follows the ring into it, from its first line; hiding it frees that console again (and a window the player closes with its
       own button only hides it, the game goes on).
   A build that is a console program (a developer's: no RX_GUI_EXE) starts with a console already: that one is left alone, as
   a terminal's is.

   Linux has no console of its own to show: hos_console_state says 0 and the renderer draws the ring in a panel of its own. */
#include "hos.h"
#include <stdio.h>
#ifdef _WIN32
#include <io.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "hos_console.h"

#define RING_CAP (256u << 10)
static char ring[RING_CAP];
static uint64_t ring_total;   /* (bytes ever kept) */
static SRWLOCK ring_lock = SRWLOCK_INIT;

void hos_console_note(const char *text, size_t n) {
    if (!text || !n) return;
    if (n > RING_CAP) text += n - RING_CAP, n = RING_CAP;
    AcquireSRWLockExclusive(&ring_lock);
    const size_t at = (size_t)(ring_total % RING_CAP);
    const size_t first = n < RING_CAP - at ? n : RING_CAP - at;
    memcpy(ring + at, text, first);
    memcpy(ring, text + first, n - first);
    ring_total += n;
    ReleaseSRWLockExclusive(&ring_lock);
}

size_t hos_log_read(uint64_t *pos, char *out, size_t cap) {
    if (!pos || !out || !cap) return 0;
    AcquireSRWLockExclusive(&ring_lock);
    const uint64_t oldest = ring_total > RING_CAP ? ring_total - RING_CAP : 0;
    if (*pos < oldest) *pos = oldest;   /* (lines gone from the ring are skipped) */
    size_t n = (size_t)(ring_total - *pos);
    if (n > cap) n = cap;
    for (size_t i = 0; i < n; i++) out[i] = ring[(size_t)((*pos + i) % RING_CAP)];
    *pos += n;
    ReleaseSRWLockExclusive(&ring_lock);
    return n;
}

#ifdef _WIN32
static volatile LONG console_kind;    /* HOS_CONSOLE_FIXED once a terminal that is not ours is attached */
static volatile LONG console_shown;   /* our own console is on screen */
static HANDLE follower;               /* the thread that copies the ring into it */
static volatile LONG follow_run;
static HWND focus_back;               /* the game's window that had the focus when the console was opened */
static SRWLOCK console_lock = SRWLOCK_INIT;   /* (one show or hide at a time) */

/* A terminal's standard handles that the terminal did not redirect: the game's own, as a console program's are (a GUI
   program is given none by the system). A handle the starter gave (a file, a pipe) is kept. */
static void bind_std(void) {
    static const DWORD which[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    for (int i = 0; i < 3; i++) {
        const HANDLE h = GetStdHandle(which[i]);
        if (h && h != INVALID_HANDLE_VALUE) continue;
        const HANDLE c = CreateFileA(i ? "CONOUT$" : "CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     NULL, OPEN_EXISTING, 0, NULL);
        if (c != INVALID_HANDLE_VALUE) SetStdHandle(which[i], c);
    }
    /* The C runtime's streams: a GUI program's start with no descriptor (fileno -2), so fprintf(stderr, ...) (the usage line,
       an early failure) went nowhere. On the console they are opened again; a file or a pipe is the handle hos_err_write
       writes to, for the log's lines. */
    for (int i = 0; i < 3; i++) {
        FILE *const stream = i == 0 ? stdin : i == 1 ? stdout : stderr;
        const HANDLE h = GetStdHandle(which[i]);
        if (_fileno(stream) >= 0 || !h || h == INVALID_HANDLE_VALUE || GetFileType(h) != FILE_TYPE_CHAR) continue;
        if (freopen(i ? "CONOUT$" : "CONIN$", i ? "w" : "r", stream) && i == 2) setvbuf(stderr, NULL, _IONBF, 0);
    }
}

/* What the log writes to stderr (host/hos_thread.c). A GUI program's C stream stderr has no descriptor (fileno -2) whatever
   the handle behind it is, and writes to it go nowhere: those lines go to the handle itself. */
void hos_err_write(const char *text, size_t n) {
    if (_fileno(stderr) >= 0) {
        fwrite(text, 1, n, stderr);
        fflush(stderr);
        return;
    }
    const HANDLE e = GetStdHandle(STD_ERROR_HANDLE);
    DWORD wrote;
    if (e && e != INVALID_HANDLE_VALUE) WriteFile(e, text, (DWORD)n, &wrote, NULL);
}

void hos_console_start(void) {
    if (GetConsoleWindow()) {   /* (a console program's own, or an inherited one: not ours to hide) */
        console_kind = HOS_CONSOLE_FIXED;
        return;
    }
    /* The terminal that started the game, when there is one. Explorer, the Builder and a shortcut have none (the call fails). */
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    console_kind = HOS_CONSOLE_FIXED;
    bind_std();
}

static DWORD WINAPI follow_main(void *unused) {
    (void)unused;
    const HANDLE out = CreateFileA("CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (out == INVALID_HANDLE_VALUE) return 0;
    uint64_t pos = 0;   /* (from the ring's start: the lines of the start-up too) */
    char buf[4096];
    /* (a new console takes the keyboard: the game's window has it back, as it was, when it was the game's that had it) */
    for (int waited = 0; follow_run && focus_back && waited < 600; waited += 50) {
        Sleep(50);
        if (waited == 300 && IsWindow(focus_back)) SetForegroundWindow(focus_back);
    }
    while (follow_run) {
        size_t n;
        while ((n = hos_log_read(&pos, buf, sizeof buf)) > 0) {
            DWORD wrote = 0;
            if (!WriteFile(out, buf, (DWORD)n, &wrote, NULL)) break;
        }
        Sleep(50);
    }
    CloseHandle(out);
    return 0;
}

/* (a console of ours closed with its own button hides it: the game keeps running; Ctrl+C and Ctrl+Break are left to
   host/windows_stop.c, which stops the game as it does from any terminal) */
static void hide_own_console(void);
static BOOL WINAPI own_console_ctrl(DWORD kind) {
    if (kind != CTRL_CLOSE_EVENT) return FALSE;
    hide_own_console();
    /* Windows ends the process once a close handler returns. Detached from the console now, this thread (one the console
       made for the handler) is left waiting: nothing is attached to end the game any more, and a new console can come. */
    for (;;) Sleep(60000);
    return TRUE;
}

static void hide_own_console(void) {
    AcquireSRWLockExclusive(&console_lock);
    if (console_shown) {
        follow_run = 0;
        if (follower && GetCurrentThreadId() != GetThreadId(follower)) WaitForSingleObject(follower, 2000);
        if (follower) CloseHandle(follower), follower = NULL;
        SetConsoleCtrlHandler(own_console_ctrl, FALSE);
        FreeConsole();
        console_shown = 0;
    }
    ReleaseSRWLockExclusive(&console_lock);
}

static int show_own_console(void) {
    int ok = 0;
    AcquireSRWLockExclusive(&console_lock);
    if (!console_shown) {
        HWND front = GetForegroundWindow();
        DWORD owner = 0;
        if (front) GetWindowThreadProcessId(front, &owner);
        focus_back = owner == GetCurrentProcessId() ? front : NULL;
    }
    if (!console_shown && AllocConsole()) {
        SetConsoleTitleA("Wondershot console");
        SetConsoleOutputCP(CP_UTF8);   /* (the ring holds UTF-8) */
        SetConsoleCtrlHandler(own_console_ctrl, TRUE);
        follow_run = 1;
        follower = CreateThread(NULL, 0, follow_main, NULL, 0, NULL);
        if (follower) console_shown = 1, ok = 1;
        else SetConsoleCtrlHandler(own_console_ctrl, FALSE), FreeConsole();
    } else ok = console_shown != 0;
    ReleaseSRWLockExclusive(&console_lock);
    return ok;
}

int hos_console_state(void) {
    return HOS_CONSOLE_REAL | (console_kind ? HOS_CONSOLE_FIXED | HOS_CONSOLE_SHOWN : console_shown ? HOS_CONSOLE_SHOWN : 0);
}

int hos_console_set(int on) {
    if (console_kind) return hos_console_state();   /* (a terminal that is not ours: never hidden, never opened again) */
    if (on) show_own_console();
    else hide_own_console();
    return hos_console_state();
}
#else
void hos_console_start(void) {}
void hos_err_write(const char *text, size_t n) { fwrite(text, 1, n, stderr), fflush(stderr); }
int hos_console_state(void) { return 0; }
int hos_console_set(int on) { (void)on; return 0; }
#endif
