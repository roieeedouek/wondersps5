// The Insert menu's Cheats tab (Wonder): off by default. The ones here do not work while online play is active (the game
// side checks that itself: host/wonder_damage.c). The Yoshi colours below them (yoshi.cpp) are cosmetic and do.
#include "menu_module.h"

namespace mkwvk {

namespace {
const char* const kOnlineLock = "Not available while playing online.";
MODULE_HINTS(hn_damage, 0, "The game as it is: Yoshi and Nabbit take no damage.", "The first hit is lethal.",
             "The first hit knocks back, the next one is lethal. A power-up heals.",
             "Two hits knock back; the third is lethal. A mushroom or checkpoint restores one hit only from critical health. Other power-ups heal fully.")
} // namespace

MENU_MODULE(cheats) {
    menu::tab("cheats")
        .row({.key = "yoshi_nabbit_damage",
              .label = "Yoshi & Nabbit damage",
              .help = "Lets the four Yoshis and Nabbit be hurt. Hazards that already defeat them stay as they are. Offline only.",
              .value = &opts.player_damage,
              .lo = 0, .hi = 3,
              .choices = {"Off", "1 hit", "2 hits", "3 hits"},
              .preset_exempt = true,
              .locked = []() -> const char* { return menu_wonder_online() ? kOnlineLock : nullptr; },
              .hint = hn_damage});
}

} // namespace mkwvk
