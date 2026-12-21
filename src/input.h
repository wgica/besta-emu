#pragma once

#include "profiles.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace bkey {
inline constexpr uint32_t UI_EVENT_TOUCH_BEGIN = 1;
inline constexpr uint32_t UI_EVENT_TOUCH_MOVE = 2;
inline constexpr uint32_t UI_EVENT_TOUCH_END = 8;
inline constexpr uint32_t UI_EVENT_KEY = 16;

inline constexpr uint32_t KEY_ESC = 0x01;
inline constexpr uint32_t KEY_LEFT = 0x02;
inline constexpr uint32_t KEY_UP = 0x03;
inline constexpr uint32_t KEY_RIGHT = 0x04;
inline constexpr uint32_t KEY_DOWN = 0x05;
inline constexpr uint32_t KEY_PGUP = 0x06;
inline constexpr uint32_t KEY_PGDN = 0x07;
inline constexpr uint32_t KEY_CAPS = 0x0A;
inline constexpr uint32_t KEY_DEL = 0x0C;
inline constexpr uint32_t KEY_ENTER = 0x0D;
inline constexpr uint32_t KEY_MENU = 0x11;
inline constexpr uint32_t KEY_FONT = 0x12;
inline constexpr uint32_t KEY_SPACE = 0x20;
inline constexpr uint32_t KEY_TAB = 0x22;

inline constexpr uint32_t KEY_F1 = 0x84;
inline constexpr uint32_t KEY_F2 = 0x85;
inline constexpr uint32_t KEY_F3 = 0x86;
inline constexpr uint32_t KEY_F4 = 0x87;
inline constexpr uint32_t KEY_F5 = 0x88;
inline constexpr uint32_t KEY_LANG_CHN = 0x80;
inline constexpr uint32_t KEY_LANG_YUE = 0x81;
inline constexpr uint32_t KEY_LANG_ENG = 0x82;
inline constexpr uint32_t KEY_POWER = 0x83;
inline constexpr uint32_t KEY_APP_REC = 0x89;
inline constexpr uint32_t KEY_SHIFT = 0x8B;
inline constexpr uint32_t KEY_IME = 0x8E;
inline constexpr uint32_t KEY_SYMBOL = 0x91;
inline constexpr uint32_t KEY_HOME = 0x93;
inline constexpr uint32_t KEY_TOGGLE_SC_TC = 0x94;
inline constexpr uint32_t KEY_HELP = 0x95;
inline constexpr uint32_t KEY_SAVE = 0x96;
inline constexpr uint32_t KEY_APP_MP3_PLAYER = 0x98;
inline constexpr uint32_t KEY_SYLLABLE = 0x9E;

inline constexpr uint32_t KEY_APP_VIDEO_PLAYER = 0xD0;
inline constexpr uint32_t KEY_APP_TRANSLATOR_EN_ZH = 0xD2;
inline constexpr uint32_t KEY_APP_TRANSLATOR_ZH_EN = 0xD3;

inline constexpr uint32_t KEY_APP_DICT_ZH_EN_BESTA = 0xE8;
inline constexpr uint32_t KEY_APP_DICT_EN_OXFORD = 0xF2;
inline constexpr uint32_t KEY_APP_DICT_EN_ZH_BESTA = 0xF3;
inline constexpr uint32_t KEY_EDIT = 0xF5;
inline constexpr uint32_t KEY_SEARCH = 0xF6;
inline constexpr uint32_t KEY_COMPARE = 0xF9;
inline constexpr uint32_t KEY_VOL = 0xFA;
inline constexpr uint32_t KEY_BATTERY = 0xFB;
inline constexpr uint32_t KEY_CONTRAST = 0xFC;
inline constexpr uint32_t KEY_REPEAT = 0xFF;
inline constexpr uint32_t KEY_INS = 0x101;
inline constexpr uint32_t KEY_TTS = 0x104;
inline constexpr uint32_t KEY_SHIFT_PGUP = 0xE047;
inline constexpr uint32_t KEY_SHIFT_PGDN = 0xE04F;
}  // namespace bkey

struct GuestEvent {
    uint32_t ev_type = 0;
    uint32_t param = 0;
    uint32_t extra = 0;
    int8_t pen_down = -1;  // -1: unchanged, 0: up, 1: down
};

struct TouchEvent {
    bool down = false;
    int x = 0;
    int y = 0;
};

class InputController {
public:
    void configure_addresses(const std::vector<uint8_t>& rom, uint32_t get_pen_event_va);
    void clear();
    bool has_pending() const;
    bool has_touch_pending() const;
    size_t touch_queue_size() const;
    bool pop_touch(TouchEvent& out);
    bool is_pen_held() const;

    void pen_down(int x, int y);
    void pen_move(int x, int y);
    void pen_up(int x, int y);
    void tap(int x, int y);
    void key_press(uint32_t keycode);
    void type_text(const std::string& text);

    // Returns 0 if unmapped
    static uint32_t map_vk(uint32_t vk);
    static uint32_t map_char(uint32_t ch);
    static uint32_t map_pc_key(uint32_t vk, bool shift, bool ctrl);

    int flush_to_guest(uint8_t* sdram_ptr, size_t sdram_size, bool include_touch = true);

    uint32_t pen_ring_va() const {
        std::lock_guard<std::mutex> lk(_mu);
        return _pen_ring_va;
    }
    uint32_t pen_struct_va() const {
        std::lock_guard<std::mutex> lk(_mu);
        return _pen_struct_va;
    }
    uint64_t injected_count() const {
        std::lock_guard<std::mutex> lk(_mu);
        return _injected_count;
    }

private:
    uint32_t _pen_ring_va = 0x303CEE48u;
    uint32_t _pen_struct_va = 0x303800B0u;
    mutable std::mutex _mu;
    std::deque<GuestEvent> _queue;
    std::deque<TouchEvent> _touch_queue;
    bool _pen_held = false;
    uint64_t _injected_count = 0;
};
