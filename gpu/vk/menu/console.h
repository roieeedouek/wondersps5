// (Wondershot) The Debug tab's Show console (gpu/vk/menu/console.cpp): the log panel the renderer draws where the platform has no
// console of its own to show (Linux). The panel's lines are the log's tail kept in memory by the host (host/hos_console.h,
// MkwVkHost::log_read), from the start of the run.
#pragma once

#include <string>
#include <vector>

namespace mkwvk {

/// The panel is on screen: a platform with no console of its own, and Show console on
bool console_panel_on();
/// Takes the log lines the host has kept since the last call (the render thread's, in menu_record)
void console_panel_pull();
/// The lines to draw, oldest first (the render thread's)
const std::vector<std::string>& console_panel_lines();

} // namespace mkwvk
