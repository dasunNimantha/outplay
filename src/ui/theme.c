#include "theme.h"

#include <string.h>

/* Text on the accent stays readable: white on the darker accents, near-black on the light ones
   (gold, mint, orange, pink), each at least 3:1 for the large text on buttons. */
static const Theme THEMES[] = {
    {.id = "sky", .name = "Sky", .description = "Deep blue, like Home Hub",
     .background = HEX(0x081133FF), .sky_main = HEX(0x2F5BFFB0), .sky_side = HEX(0x6A35E090), .sky_fill = HEX(0x1C3FC040),
     .rail_shade = HEX(0x0710348C),
     .card_top = HEX(0xC8D8FF26), .card_bottom = HEX(0xA8C0FF10), .card_edge = HEX(0xC8D8FF24),
     .focus = HEX(0xF4F6FBFF), .on_focus = HEX(0x0E1747FF), .on_focus_dim = HEX(0x4B5A8CFF),
     .text = HEX(0xF4F6FBFF), .dim = HEX(0xC3CDEEFF), .faint = HEX(0x95A3CFFF),
     .accent = HEX(0x3D8BFFFF), .accent_soft = HEX(0x3D8BFF40), .accent_light = HEX(0x8FC0FFFF), .on_accent = HEX(0xFFFFFFFF),
     .accent_tile = HEX(0xE3ECFFFF), .on_accent_tile = HEX(0x1B4FC9FF),
     .panel_top = HEX(0x222B52FA), .panel_bottom = HEX(0x151B38FA), .keyboard_top = HEX(0x1C2449FC), .keyboard_bottom = HEX(0x10152EFC),
     .scrim = HEX(0x05081AB8),
     .folder_tile_top = HEX(0xE4E9F6FF), .folder_tile_bottom = HEX(0xD8DFF0FF), .folder_back = HEX(0x3A4878FF), .folder_front = HEX(0x56669CFF),
     .spectrum_low = HEX(0x5AA2FFFF), .spectrum_high = HEX(0x9B6BFFFF), .music_shade = HEX(0x070B22FF), .music_glow = HEX(0x6A35E0FF)},
    {.id = "graphite", .name = "Graphite", .description = "Neutral charcoal, so films bring the colour",
     .background = HEX(0x0F1013FF), .sky_main = HEX(0x3C414D90), .sky_side = HEX(0x2C2E3670), .sky_fill = HEX(0x22242A30),
     .rail_shade = HEX(0x0A0B0D8C),
     .card_top = HEX(0xFFFFFF1C), .card_bottom = HEX(0xFFFFFF0A), .card_edge = HEX(0xFFFFFF1F),
     .focus = HEX(0xF5F5F7FF), .on_focus = HEX(0x15161AFF), .on_focus_dim = HEX(0x5B5E66FF),
     .text = HEX(0xF5F5F7FF), .dim = HEX(0xC9CBD1FF), .faint = HEX(0x9A9DA6FF),
     .accent = HEX(0x3D8BFFFF), .accent_soft = HEX(0x3D8BFF40), .accent_light = HEX(0xA9CCFFFF), .on_accent = HEX(0xFFFFFFFF),
     .accent_tile = HEX(0xE6EEFBFF), .on_accent_tile = HEX(0x1F5FD6FF),
     .panel_top = HEX(0x26282EFA), .panel_bottom = HEX(0x18191DFA), .keyboard_top = HEX(0x222429FC), .keyboard_bottom = HEX(0x141518FC),
     .scrim = HEX(0x050506B8),
     .folder_tile_top = HEX(0xE8E9ECFF), .folder_tile_bottom = HEX(0xDCDEE2FF), .folder_back = HEX(0x3E4149FF), .folder_front = HEX(0x5C6069FF),
     .spectrum_low = HEX(0x6AA8FFFF), .spectrum_high = HEX(0xA98BFFFF), .music_shade = HEX(0x0A0B0DFF), .music_glow = HEX(0x3C414DFF)},
    {.id = "slate", .name = "Slate", .description = "Blue-grey with a warm gold accent",
     .background = HEX(0x10141CFF), .sky_main = HEX(0x3A4A6A80), .sky_side = HEX(0x5A4A3A50), .sky_fill = HEX(0x20283A30),
     .rail_shade = HEX(0x0A0D128C),
     .card_top = HEX(0xD8E2F01E), .card_bottom = HEX(0xC8D4E80C), .card_edge = HEX(0xD8E2F020),
     .focus = HEX(0xF6F5F2FF), .on_focus = HEX(0x141A24FF), .on_focus_dim = HEX(0x586273FF),
     .text = HEX(0xF4F5F7FF), .dim = HEX(0xCBD2DEFF), .faint = HEX(0x9AA3B3FF),
     .accent = HEX(0xF2A93BFF), .accent_soft = HEX(0xF2A93B40), .accent_light = HEX(0xF7CF8AFF), .on_accent = HEX(0x1F1606FF),
     .accent_tile = HEX(0xFCEFD9FF), .on_accent_tile = HEX(0xA8650CFF),
     .panel_top = HEX(0x262D3AFA), .panel_bottom = HEX(0x181D26FA), .keyboard_top = HEX(0x222834FC), .keyboard_bottom = HEX(0x141820FC),
     .scrim = HEX(0x06080CB8),
     .folder_tile_top = HEX(0xE9EAEDFF), .folder_tile_bottom = HEX(0xDDE0E5FF), .folder_back = HEX(0x3B4352FF), .folder_front = HEX(0x5A6476FF),
     .spectrum_low = HEX(0xF2A93BFF), .spectrum_high = HEX(0xFF6F61FF), .music_shade = HEX(0x0B0E14FF), .music_glow = HEX(0x5A4A3AFF)},
    {.id = "dusk", .name = "Dusk", .description = "Plum and rose, from the icon's violet",
     .background = HEX(0x140A1FFF), .sky_main = HEX(0x7A2E8FA0), .sky_side = HEX(0xC2457A70), .sky_fill = HEX(0x3A1A6040),
     .rail_shade = HEX(0x0E06168C),
     .card_top = HEX(0xF2D8FF22), .card_bottom = HEX(0xE0C0FF0E), .card_edge = HEX(0xF2D8FF22),
     .focus = HEX(0xFBF6FAFF), .on_focus = HEX(0x2A0F33FF), .on_focus_dim = HEX(0x7A5585FF),
     .text = HEX(0xFBF6FAFF), .dim = HEX(0xE3CDEAFF), .faint = HEX(0xB39BBDFF),
     .accent = HEX(0xFF5C8AFF), .accent_soft = HEX(0xFF5C8A40), .accent_light = HEX(0xFFA8C2FF), .on_accent = HEX(0x2A0714FF),
     .accent_tile = HEX(0xFCE6EEFF), .on_accent_tile = HEX(0xC2275AFF),
     .panel_top = HEX(0x3A1F48FA), .panel_bottom = HEX(0x22102CFA), .keyboard_top = HEX(0x32193FFC), .keyboard_bottom = HEX(0x1C0C25FC),
     .scrim = HEX(0x0A0410B8),
     .folder_tile_top = HEX(0xF3E7F1FF), .folder_tile_bottom = HEX(0xE9DAE7FF), .folder_back = HEX(0x5A3366FF), .folder_front = HEX(0x7C5089FF),
     .spectrum_low = HEX(0xFF7AA2FF), .spectrum_high = HEX(0xB07BFFFF), .music_shade = HEX(0x100618FF), .music_glow = HEX(0xC2457AFF)},
    {.id = "aurora", .name = "Aurora", .description = "Deep teal with a mint accent",
     .background = HEX(0x061A1CFF), .sky_main = HEX(0x0F8F87A0), .sky_side = HEX(0x1F5FA070), .sky_fill = HEX(0x0E5A4A40),
     .rail_shade = HEX(0x0410128C),
     .card_top = HEX(0xCCFFF422), .card_bottom = HEX(0xAEF0E00E), .card_edge = HEX(0xCCFFF422),
     .focus = HEX(0xF3FAF9FF), .on_focus = HEX(0x0A2A2BFF), .on_focus_dim = HEX(0x4E7472FF),
     .text = HEX(0xF3FAF9FF), .dim = HEX(0xC7E3E0FF), .faint = HEX(0x93B5B1FF),
     .accent = HEX(0x2DD4BFFF), .accent_soft = HEX(0x2DD4BF40), .accent_light = HEX(0x8FEBDDFF), .on_accent = HEX(0x04201CFF),
     .accent_tile = HEX(0xDDF7F2FF), .on_accent_tile = HEX(0x0F7A6CFF),
     .panel_top = HEX(0x173B3DFA), .panel_bottom = HEX(0x0E2527FA), .keyboard_top = HEX(0x143436FC), .keyboard_bottom = HEX(0x0B1F21FC),
     .scrim = HEX(0x020A0BB8),
     .folder_tile_top = HEX(0xE5F1EFFF), .folder_tile_bottom = HEX(0xD8E8E5FF), .folder_back = HEX(0x2F5856FF), .folder_front = HEX(0x4A7774FF),
     .spectrum_low = HEX(0x4FE0C8FF), .spectrum_high = HEX(0x5AA2FFFF), .music_shade = HEX(0x041214FF), .music_glow = HEX(0x0F8F87FF)},
    {.id = "ember", .name = "Ember", .description = "Warm charcoal, like a dimmed cinema",
     .background = HEX(0x15100DFF), .sky_main = HEX(0xB4561E80), .sky_side = HEX(0x7A2E3A60), .sky_fill = HEX(0x4A2A1840),
     .rail_shade = HEX(0x0D09078C),
     .card_top = HEX(0xFFE8D41E), .card_bottom = HEX(0xFFD8BC0C), .card_edge = HEX(0xFFE8D420),
     .focus = HEX(0xFBF7F3FF), .on_focus = HEX(0x2A1A10FF), .on_focus_dim = HEX(0x7A6252FF),
     .text = HEX(0xFBF7F3FF), .dim = HEX(0xE6D6CAFF), .faint = HEX(0xB5A090FF),
     .accent = HEX(0xFF8A3DFF), .accent_soft = HEX(0xFF8A3D40), .accent_light = HEX(0xFFC08FFF), .on_accent = HEX(0x2A1206FF),
     .accent_tile = HEX(0xFFEBDCFF), .on_accent_tile = HEX(0xB84E10FF),
     .panel_top = HEX(0x3A2A20FA), .panel_bottom = HEX(0x221812FA), .keyboard_top = HEX(0x32241BFC), .keyboard_bottom = HEX(0x1C130EFC),
     .scrim = HEX(0x0A0604B8),
     .folder_tile_top = HEX(0xF1EBE6FF), .folder_tile_bottom = HEX(0xE7DFD8FF), .folder_back = HEX(0x5E4A3DFF), .folder_front = HEX(0x7D6656FF),
     .spectrum_low = HEX(0xFFA14FFF), .spectrum_high = HEX(0xFF5C6AFF), .music_shade = HEX(0x0F0A07FF), .music_glow = HEX(0xB4561EFF)},
};

#define THEME_COUNT ((int)(sizeof THEMES / sizeof THEMES[0]))

const Theme *g_theme = &THEMES[0];

int theme_count(void) { return THEME_COUNT; }

const Theme *theme_at(int index) { return &THEMES[index >= 0 && index < THEME_COUNT ? index : 0]; }

int theme_index(void) { return (int)(g_theme - THEMES); }

void theme_use(int index) { g_theme = theme_at(index); }

void theme_use_id(const char *id) {
    if (!id) return;
    for (int i = 0; i < THEME_COUNT; i++)
        if (strcmp(THEMES[i].id, id) == 0) g_theme = &THEMES[i];
}
