/* (Wondershot) The game's console and the tail of its log (host/hos_console.c): Insert menu > Debug > Show console. */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    HOS_CONSOLE_REAL = 1,    /* this platform has a console to show (Windows); without it the renderer draws the log in a panel */
    HOS_CONSOLE_SHOWN = 2,   /* a console is on screen */
    HOS_CONSOLE_FIXED = 4    /* ... and it is a terminal the game was started from (or a console program's own): never hidden */
};

void hos_console_start(void);                 /* first thing in main: attaches to the terminal that started the game, if any */
int hos_console_state(void);                  /* HOS_CONSOLE_* bits */
int hos_console_set(int on);                  /* show or hide the game's own console; the state after */
void hos_err_write(const char *text, size_t n);   /* the log's lines to stderr (Windows: the handle itself when the C stream has no descriptor) */
void hos_console_note(const char *text, size_t n);   /* a log line, for the ring (host/hos_thread.c) */
size_t hos_log_read(uint64_t *pos, char *out, size_t cap);   /* the ring's lines from *pos on; *pos moves past what is read */
