#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

enum class KeyVisualStyle {
    DarkCap,
    LightCap,
    PowerCap,
    BezelIcon,
};

enum class KeyShape {
    RoundRect,
    Pill,
    EnterChamfer,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    BezelCell,
};

enum class BezelGlyph {
    None,
    Music,
    Video,
    Mic,
    Search,
    Edit,
    Volume,
    Contrast,
    Battery,
    DictEC,
    DictCE,
    DictOxford,
    DictBestEC,
    Escape,
    ArrowUp,
    ArrowDown,
    PageUp,
    PageDown,
    Enter,
};

struct HardwareKey {
    RECT rect{};
    std::wstring label;
    std::wstring sub_label;
    std::wstring shift_above;
    uint32_t keycode = 0;
    uint32_t shift_keycode = 0;
    bool is_power_btn = false;
    bool red_text = false;
    KeyVisualStyle style = KeyVisualStyle::DarkCap;
    KeyShape shape = KeyShape::RoundRect;
    BezelGlyph glyph = BezelGlyph::None;
};

struct HardwareFonts {
    HFONT bezel_lbl = nullptr;
    HFONT bezel_small = nullptr;
    HFONT key_main = nullptr;
    HFONT key_med = nullptr;
    HFONT key_sub = nullptr;
    HFONT key_legend = nullptr;
    HFONT brand_big = nullptr;
    HFONT brand_small = nullptr;
    HFONT chin_lbl = nullptr;

    void create(int scale);
    void destroy();
};

std::vector<HardwareKey> build_left_bezel_keys(int w, int h);
std::vector<HardwareKey> build_right_bezel_keys(int w, int h);
std::vector<HardwareKey> build_keyboard_deck_keys(int w, int h);

int hit_test_keys(const std::vector<HardwareKey>& keys, int x, int y);
int find_key_by_keycode(const std::vector<HardwareKey>& keys, uint32_t keycode);

void paint_bezel_panel(HDC hdc, int w, int h, const std::vector<HardwareKey>& keys,
                       int hover_idx, int pressed_idx, bool is_left, const HardwareFonts& fonts);

void paint_keyboard_deck(HDC hdc, int w, int h, const std::vector<HardwareKey>& keys,
                         int hover_idx, int pressed_idx, bool paused, const HardwareFonts& fonts);

void paint_chin_bar(HDC hdc, const RECT& rc, int lcd_left, int lcd_w, bool is_cd800, const HardwareFonts& fonts);
