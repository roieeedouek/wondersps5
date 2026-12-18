// What the Insert menu's own code (vk_menu.cpp) needs of the Yoshi colour rows (menu/yoshi.cpp): their hex fields, the
// preview swatch and their line in the settings file. A Yoshi's colour is saved as yoshi_colour_<name>=#RRGGBB, only while
// it is the player's own: the sliders are a view of it, saved nowhere.
#pragma once

#include <cstdio>

#include "../yoshi_colour.h"

namespace mkwvk {

/// The value of a preset row or a slider of these rows (not a setting of its own in the file)
bool yoshi_transient(const int* value);
/// The Yoshi (0..3) a row's key belongs to, when it is a hex colour row; -1 any other
int yoshi_hex_row(const char* key);
/// The colour set (0xRRGGBB, -1 the game's): the sliders follow, the textures are uploaded again
void yoshi_set(int variant, int rgb);
/// "#RRGGBB" or "RRGGBB" into *rgb; false anything else
bool yoshi_parse(const char* text, int* rgb);
/// One line of the settings file; false when its key is not one of these
bool yoshi_load_line(const char* key, const char* value);
/// The settings file's lines for the colours of the player's own
void yoshi_save(FILE* f);
bool yoshi_key(const char* key);

} // namespace mkwvk
