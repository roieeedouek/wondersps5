// The Insert menu's languages (vk_menu_i18n.cpp): its English texts as written in vk_menu.cpp, shown in the language the Menu
// language row picks (Auto: the game's own language, language.txt). The tables are menu_i18n.h's. ui::text, ui::para,
// ui::size_of and ui::spaced (vk_ui.h) look every text up, so a row, a value or a help line is drawn translated without its
// own call; a text the table does not have is drawn as it is.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace mkwvk::i18n {

/// The language now: an index into menu_i18n::kLangs (0 English)
int lang_now();
/// Its code ("pt-BR", "ja", "en")
const char* lang_code();
/// The plural form a count takes in it: 0 one, 1 more than one, 2 many (Russian and Polish only: 5 and up, 11 to 14, ...)
int plural(int n);
/// The Menu language row's choices: 0 Auto, then each of menu_i18n::kLangs by its own name
int lang_count();
const char* lang_name(int index);
/// The language the game runs in, e.g. "pt-BR", read once as host/nn_applet.c reads it: HOS_LANGUAGE over language.txt (its
/// first line that is not blank or a comment and names a language the game has), any case, "en-US" when neither does. The
/// menu's Auto follows it until the next start
const std::string& game_language();

/// The game's languages (host/game_language.h: language.txt's codes), each by its own name
int game_lang_count();
const char* game_lang_code(int index);
const char* game_lang_name(int index);
/// Whether the game folder has that language's texts and voices (a game started without them runs in English (US))
bool game_lang_installed(int index);
/// The index of language.txt's language as last saved (the game's next start; the one it runs in until a change), 0 (English
/// (US)) when it is none of them
int game_lang_index();
/// language.txt's code line set to that language (its comments kept): the game reads it at its next start. False when the
/// file could not be written (it is then as it was). The menu's Auto stays on game_language() until the restart
bool set_game_language(int index);
/// The languages' names the Game language and Menu language rows showed (game_lang_name, lang_name) since the last call, as
/// {code, name}: those with letters past Latin (Русский, 日本語, 한국어, 简体中文 ...), each once. vk_imgui.cpp merges in a font
/// of their letters when the menu's fonts lack them, whatever language the menu is in
std::vector<std::pair<std::string, std::string>> names_shown_since();

/// A text as the menu shows it: s itself in English or when the table lacks it, else its translation. A text made from one
/// of the table's printf formats ("%d of %d") is translated through it. The pointer stays good for the process's life
const char* tr(const char* s);
std::string tr_text(const std::string& s);
/// A text of several sentences (the Mods tab's lines, host/mods.c), each looked up on its own
std::string tr_sentences(const std::string& s);
/// While one lives (and is on), tr and tr_text give a text back as it is, on this thread: for a name that is the player's or
/// a file's own, which must not be translated when it happens to be one of the menu's words
struct Verbatim {
    explicit Verbatim(bool on = true);
    ~Verbatim();
    Verbatim(const Verbatim&) = delete;
    Verbatim& operator=(const Verbatim&) = delete;

private:
    bool on_;
};

}  // namespace mkwvk::i18n
