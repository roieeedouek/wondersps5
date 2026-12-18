/* The game's languages, one table for the host (nn_applet.c: language.txt, nn::oe::GetDesiredLanguage) and the Insert menu
   (gpu/vk/vk_menu_i18n.cpp: the Game language row). The one answer to GetDesiredLanguage picks the game's texts
   (romfs/Mals/<assets>.*) and its voices (romfs/Voice/Resource/<assets>), so a language is chosen once for both.
   Needs <windows.h> (or host/posix's) included before it. C and C++. */
#ifndef HOS_GAME_LANGUAGE_H
#define HOS_GAME_LANGUAGE_H
#include <ctype.h>
#include <stdio.h>

typedef struct {
    const char *code;     /* language.txt's, and what the menu calls it */
    const char *system;   /* what GetDesiredLanguage answers (nn::settings::LanguageCode): the console calls European Portuguese "pt" */
    const char *name;     /* in English, for language.txt's comments */
    const char *native;   /* its own name, for the menu's row */
    const char *assets;   /* the dump's folder name for it, checked before the game is told this language; 0: not checked */
} HosGameLang;

static const HosGameLang hos_game_langs[] = {
    {"en-US", "en-US", "English (US)", "English (US)", 0},
    {"en-GB", "en-GB", "English (UK)", "English (UK)", 0},
    {"fr", "fr", "French (France)", "Français (France)", 0},
    {"fr-CA", "fr-CA", "French (Canada)", "Français (Canada)", 0},
    {"de", "de", "German", "Deutsch", 0},
    {"it", "it", "Italian", "Italiano", 0},
    {"es", "es", "Spanish (Spain)", "Español (España)", 0},
    {"es-419", "es-419", "Spanish (Latin America)", "Español (Latinoamérica)", 0},
    {"pt-BR", "pt-BR", "Portuguese (Brazil)", "Português (Brasil)", 0},
    {"pt-PT", "pt", "Portuguese (Portugal)", "Português (Portugal)", "EUpt"},
    {"nl", "nl", "Dutch", "Nederlands", 0},
    {"pl", "pl", "Polish", "Polski", 0},
    {"ru", "ru", "Russian", "Русский", 0},
    {"ja", "ja", "Japanese", "日本語", 0},
    {"ko", "ko", "Korean", "한국어", 0},
    {"zh-Hans", "zh-Hans", "Chinese (Simplified)", "简体中文", 0},
    {"zh-Hant", "zh-Hant", "Chinese (Traditional)", "繁體中文", 0},
};
enum { HOS_GAME_LANG_COUNT = sizeof hos_game_langs / sizeof hos_game_langs[0] };

static inline int hos_game_lang_same(const char *a, const char *b) {
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
    return !*a && !*b;
}
/* The language a code names, in any case, by language.txt's code or the console's ("pt" is pt-PT); -1: none the game has */
static inline int hos_game_lang_find(const char *code) {
    for (int i = 0; i < HOS_GAME_LANG_COUNT; i++)
        if (hos_game_lang_same(code, hos_game_langs[i].code) || hos_game_lang_same(code, hos_game_langs[i].system)) return i;
    return -1;
}
static inline int hos_game_lang_is_dir(const char *path) {
    const DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
/* Whether the romfs has the language's texts and voices. 1 as well when there is no telling: a language that is not checked,
   or a romfs folder that is not at that path (--romfs elsewhere, a path the ANSI calls cannot name). A language is only
   refused when the romfs is there and its files are not in it */
static inline int hos_game_lang_installed(int index, const char *romfs) {
    char path[1024];
    if (index < 0 || index >= HOS_GAME_LANG_COUNT || !hos_game_langs[index].assets || !romfs) return 1;
    if (!hos_game_lang_is_dir(romfs)) return 1;
    const char *assets = hos_game_langs[index].assets;
    snprintf(path, sizeof path, "%s/Voice/Resource/%s", romfs, assets);
    if (!hos_game_lang_is_dir(path)) return 0;
    snprintf(path, sizeof path, "%s/Mals/%s.*", romfs, assets);
    WIN32_FIND_DATAA found;
    const HANDLE h = FindFirstFileA(path, &found);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FindClose(h);
    return 1;
}
#endif
