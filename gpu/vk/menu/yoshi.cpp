// The Cheats tab's Yoshi colours (Wonder): a colour of the player's own for each of the four Yoshis, off by default. Cosmetic
// and local: only the textures this PC draws change (gpu/vk/yoshi_colour.h), so it works online too and nothing is sent.
#include "menu_module.h"

#include "yoshi.h"

namespace mkwvk {

namespace {
constexpr int kYoshis = yoshi_colour::kVariants;
const char* const kSaveKeys[kYoshis] = {"yoshi_colour_green", "yoshi_colour_red", "yoshi_colour_yellow", "yoshi_colour_blue"};
const char* const kHeadings[kYoshis] = {"Green Yoshi colour", "Red Yoshi colour", "Yellow Yoshi colour",
                                        "Light blue Yoshi colour"};
const char* const kIds[kYoshis][7] = {   // (the section, then its rows; the preset, shown first, last)
    {"yoshi_green", "yoshi_green_hex", "yoshi_green_hue", "yoshi_green_saturation", "yoshi_green_brightness", "yoshi_green_reset",
     "yoshi_green_preset"},
    {"yoshi_red", "yoshi_red_hex", "yoshi_red_hue", "yoshi_red_saturation", "yoshi_red_brightness", "yoshi_red_reset",
     "yoshi_red_preset"},
    {"yoshi_yellow", "yoshi_yellow_hex", "yoshi_yellow_hue", "yoshi_yellow_saturation", "yoshi_yellow_brightness",
     "yoshi_yellow_reset", "yoshi_yellow_preset"},
    {"yoshi_blue", "yoshi_blue_hex", "yoshi_blue_hue", "yoshi_blue_saturation", "yoshi_blue_brightness", "yoshi_blue_reset",
     "yoshi_blue_preset"}};
int sliders[kYoshis][3];   // hue 0..359, saturation and brightness 0..100
// the presets: Default (the game's colour), the colours below, and Custom (any other colour: shown, never stepped to)
constexpr uint32_t kPresets[] = {0xff78b4, 0x8a45c8, 0xf08018, 0x2848c8, 0x7c4620, 0x303038, 0xe4e4ec};
constexpr int kCustom = (int)(sizeof kPresets / sizeof kPresets[0]) + 1;
int preset[kYoshis];   // which of them the Yoshi's colour is: made from the colour, never saved

/// The preset a Yoshi's colour is
int named(int v) {
    const int own = yoshi_colour::custom(v);
    if (own < 0) return 0;
    for (int i = 0; i < kCustom - 1; i++)
        if (kPresets[i] == (uint32_t)own) return i + 1;
    return kCustom;
}
/// Left and Right: round Default and the colours
int next_preset(int p, int dir) { return p >= kCustom ? (dir > 0 ? 0 : kCustom - 1) : (p + dir + kCustom) % kCustom; }

/// The sliders as the colour shown: the player's, or the Yoshi's own
void follow(int v) {
    const int own = yoshi_colour::custom(v);
    const uint32_t rgb = own >= 0 ? (uint32_t)own : yoshi_colour::kDefault[v];
    const yoshi_colour::Hsv c = yoshi_colour::to_hsv(rgb >> 16, rgb >> 8 & 255, rgb & 255);
    sliders[v][0] = (int)(c.h + 0.5f) % 360, sliders[v][1] = (int)(c.s * 100 + 0.5f), sliders[v][2] = (int)(c.v * 100 + 0.5f);
    preset[v] = named(v);
}
template <int V> void picked(int p) {
    if (p < kCustom) yoshi_set(V, p ? (int)kPresets[p - 1] : -1);
    else follow(V);
}
/// A slider moved: the colour from all three
template <int V> void slid(int) {
    yoshi_colour::set_custom(V, (int)yoshi_colour::to_rgb({(float)sliders[V][0], sliders[V][1] / 100.0f, sliders[V][2] / 100.0f}));
    preset[V] = named(V);   // (not follow(): the sliders stay where the player put them)
}
template <int V> void reset() {
    yoshi_set(V, -1);
    menu_save_options();
}
std::string degrees(int v) { return std::to_string(v); }
std::string percent(int v) { return menu_text::percent(v); }

template <int V> void rows(menu::PageBuilder& tab) {
    follow(V);
    tab.heading(kIds[V][0], kHeadings[V])
        .row({.key = kIds[V][6], .label = "Colour preset", .help = "Ready-made body colours. Left and right to try them.",
              .kind = menu::Kind::Choice, .value = &preset[V],
              .choices = {"Default", "Pink", "Purple", "Orange", "Dark blue", "Brown", "Black", "White", "Custom"},
              .preset_exempt = true, .step_fn = next_preset, .on_change = picked<V>})
        .row({.key = kIds[V][1],
              .label = "Hex colour",
              .help = "The body colour as RRGGBB. Press confirm to type it; leave it empty for the game's own colour. Only the "
                      "colour changes, on this PC only.",
              .kind = menu::Kind::Action,
              .preset_exempt = true})
        .row({.key = kIds[V][2], .label = "Hue", .help = "The shade of the body colour.", .kind = menu::Kind::Slider,
              .value = &sliders[V][0], .lo = 0, .hi = 359, .preset_exempt = true, .text = degrees, .on_change = slid<V>})
        .row({.key = kIds[V][3], .label = "Saturation", .help = "How strong the colour is. 0 is grey.", .kind = menu::Kind::Slider,
              .value = &sliders[V][1], .lo = 0, .hi = 100, .preset_exempt = true, .text = percent, .on_change = slid<V>})
        .row({.key = kIds[V][4], .label = "Brightness", .help = "How light the colour is.", .kind = menu::Kind::Slider,
              .value = &sliders[V][2], .lo = 0, .hi = 100, .preset_exempt = true, .text = percent, .on_change = slid<V>})
        .row({.key = kIds[V][5], .label = "Reset to default", .help = "This Yoshi gets the game's own colour back.",
              .kind = menu::Kind::Action, .preset_exempt = true, .on_activate = reset<V>});
}
} // namespace

bool yoshi_transient(const int* value) {
    return (value >= &sliders[0][0] && value <= &sliders[kYoshis - 1][2]) || (value >= preset && value < preset + kYoshis);
}
int yoshi_hex_row(const char* key) {
    for (int v = 0; key && v < kYoshis; v++)
        if (!strcmp(key, kIds[v][1])) return v;
    return -1;
}
void yoshi_set(int variant, int rgb) {
    yoshi_colour::set_custom(variant, rgb);
    follow(variant);
}
bool yoshi_parse(const char* text, int* rgb) {
    if (*text == '#') text++;
    int n = 0, v = 0;
    for (; text[n] && text[n] != '\r' && text[n] != '\n'; n++) {
        const char c = text[n];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0 || n >= 6) return false;
        v = v * 16 + d;
    }
    if (n != 6) return false;
    *rgb = v;
    return true;
}
bool yoshi_key(const char* key) {
    for (const char* k : kSaveKeys)
        if (!strcmp(key, k)) return true;
    return false;
}
bool yoshi_load_line(const char* key, const char* value) {
    for (int v = 0; v < kYoshis; v++) {
        if (strcmp(key, kSaveKeys[v])) continue;
        int rgb;
        yoshi_set(v, yoshi_parse(value, &rgb) ? rgb : -1);
        return true;
    }
    return false;
}
void yoshi_save(FILE* f) {
    for (int v = 0; v < kYoshis; v++)
        if (yoshi_colour::custom(v) >= 0) fprintf(f, "%s=#%06X\n", kSaveKeys[v], yoshi_colour::custom(v));
}

MENU_MODULE(yoshi) {
    menu::PageBuilder tab = menu::tab("cheats");
    rows<0>(tab);
    rows<1>(tab);
    rows<2>(tab);
    rows<3>(tab);
}

} // namespace mkwvk
