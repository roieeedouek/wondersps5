// The Insert menu's Show console (Debug tab, Developer section; Wondershot): the game's live output, off at every start.
//   Windows: the game's own console window (host/hos_console.c): made when the row is turned on and closed when it is turned off.
//            Started from a terminal, the game's output already goes there: that terminal is never hidden, and the row says so.
//   Linux:   no console of the game's own to show, so a panel on the game's picture (vk_menu.cpp draw_console_panel) that follows
//            the log: the lines of the start included.
// The row is a saved option like the others (Off at a first start): left On, the console or panel is there at every start.
// Fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK).
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "console.h"
#include "vk_internal.h"   // (host)
#include "vk_menu.h"       // (opts)
#endif

#include <string>

namespace mkwvk {

#ifndef MENU_LAYOUT_ONLY
namespace {
// (host/hos_console.h's HOS_CONSOLE_* bits)
constexpr int kReal = 1, kShown = 2, kFixed = 4;
std::vector<std::string> panel_lines;
std::string panel_partial;   // (the last line, until its end arrives)
uint64_t panel_pos = 0;
constexpr size_t kPanelKeep = 400;

int console_state() { return host && host->version >= 47 && host->console_state ? host->console_state() : 0; }
bool has_console() { return console_state() & kReal; }

/// The row was changed (or the saved value is applied at the start): the game's console follows it. A terminal the game was
/// started from is not the game's to hide: the host leaves it as it is.
void show_apply() {
    if (has_console() && host->console_set) host->console_set(opts.show_console);
}
const char* show_locked() {
    return console_state() & kFixed ? "The game was started from a terminal: its output is already there." : nullptr;
}
} // namespace

bool console_panel_on() {
    static bool applied = false;
    if (!applied) {   // (the saved value, once the options are read: the first frame)
        applied = true;
        show_apply();
    }
    const int st = console_state();
    if (st & kReal) {   // (a console closed with its own button: the row follows)
        if (!(st & kFixed) && opts.show_console != ((st & kShown) ? 1 : 0)) opts.show_console = (st & kShown) ? 1 : 0;
        return false;
    }
    return opts.show_console != 0;
}

void console_panel_pull() {
    if (!host || host->version < 47 || !host->log_read) return;
    char buf[4096];
    size_t n;
    while ((n = host->log_read(&panel_pos, buf, sizeof buf)) > 0) {
        for (size_t i = 0; i < n; i++) {
            if (buf[i] == '\n') {
                panel_lines.push_back(std::move(panel_partial));
                panel_partial.clear();
            } else if (buf[i] != '\r' && panel_partial.size() < 1024) {
                panel_partial.push_back(buf[i]);
            }
        }
    }
    if (panel_lines.size() > kPanelKeep) panel_lines.erase(panel_lines.begin(), panel_lines.end() - kPanelKeep);
}

const std::vector<std::string>& console_panel_lines() { return panel_lines; }
#endif

MENU_MODULE(console) {
    menu::tab("debug")
        .section("developer")
        .row({.key = "show_console",
              .label = "Show console",
              .help = "Shows the game's live output: a console window on Windows, a panel over the picture on Linux. Saved: leave it "
                      "On to have it at every start. The log file is written either way.",
              .kind = menu::Kind::Toggle,
              .value = &opts.show_console,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .locked = MENU_HOOK(show_locked),
              .on_change = MENU_HOOK([](int) { show_apply(); })}, menu::first().order(-10));
}

} // namespace mkwvk
