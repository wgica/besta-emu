#include "input.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstring>

static uint32_t read_u32(const std::vector<uint8_t>& buf, size_t off) {
    if (off + 4 > buf.size()) return 0;
    uint32_t v = 0;
    std::memcpy(&v, buf.data() + off, 4);
    return v;
}

void InputController::configure_addresses(const std::vector<uint8_t>& rom, uint32_t get_pen_event_va) {
    uint32_t ring_va = 0x303CEE48u;
    uint32_t struct_va = 0x303800B0u;
    if (get_pen_event_va && get_pen_event_va >= BESTA_SDRAM_BASE) {
        uint32_t ins_va = get_pen_event_va + 0x0Cu;
        uint32_t w = read_u32(rom, ins_va - BESTA_SDRAM_BASE);
        if ((w & 0x0F7F0000u) == 0x051F0000u) {
            int32_t off = static_cast<int32_t>(w & 0xFFFu);
            uint32_t lit_va = ins_va + 8u + ((w & 0x00800000u) ? off : -off);
            if (lit_va >= BESTA_SDRAM_BASE && lit_va + 4 <= BESTA_SDRAM_BASE + rom.size()) {
                ring_va = read_u32(rom, lit_va - BESTA_SDRAM_BASE);
            }
        }

        uint32_t bl_va = get_pen_event_va + 0x3Cu;
        uint32_t bl_w = read_u32(rom, bl_va - BESTA_SDRAM_BASE);
        if ((bl_w & 0x0F000000u) == 0x0B000000u) {
            int32_t imm = static_cast<int32_t>(bl_w & 0xFFFFFFu);
            if (imm & 0x800000) imm -= 0x1000000;
            uint32_t fn_va = bl_va + 8u + static_cast<uint32_t>(imm << 2);
            if (fn_va >= BESTA_SDRAM_BASE && fn_va + 4 <= BESTA_SDRAM_BASE + rom.size()) {
                uint32_t w2 = read_u32(rom, fn_va - BESTA_SDRAM_BASE);
                if ((w2 & 0x0F7F0000u) == 0x051F0000u) {
                    int32_t off2 = static_cast<int32_t>(w2 & 0xFFFu);
                    uint32_t lit2 = fn_va + 8u + ((w2 & 0x00800000u) ? off2 : -off2);
                    if (lit2 >= BESTA_SDRAM_BASE && lit2 + 4 <= BESTA_SDRAM_BASE + rom.size()) {
                        struct_va = read_u32(rom, lit2 - BESTA_SDRAM_BASE);
                    }
                }
            }
        }
    }

    std::lock_guard<std::mutex> lk(_mu);
    _pen_ring_va = ring_va;
    _pen_struct_va = struct_va;
}

void InputController::clear() {
    std::lock_guard<std::mutex> lk(_mu);
    _queue.clear();
    _touch_queue.clear();
    _pen_held = false;
}

bool InputController::has_pending() const {
    std::lock_guard<std::mutex> lk(_mu);
    return !_queue.empty() || !_touch_queue.empty();
}

bool InputController::has_touch_pending() const {
    std::lock_guard<std::mutex> lk(_mu);
    return !_touch_queue.empty();
}

size_t InputController::touch_queue_size() const {
    std::lock_guard<std::mutex> lk(_mu);
    return _touch_queue.size();
}

bool InputController::pop_touch(TouchEvent& out) {
    std::lock_guard<std::mutex> lk(_mu);
    if (_touch_queue.empty()) return false;
    out = _touch_queue.front();
    _touch_queue.pop_front();
    return true;
}

bool InputController::is_pen_held() const {
    std::lock_guard<std::mutex> lk(_mu);
    return _pen_held;
}

void InputController::pen_down(int x, int y) {
    int cx = std::clamp(x, 0, 319);
    int cy = std::clamp(y, 0, 239);
    std::lock_guard<std::mutex> lk(_mu);
    _pen_held = true;
    _touch_queue.push_back(TouchEvent{true, cx, cy});
}

void InputController::pen_move(int x, int y) {
    int cx = std::clamp(x, 0, 319);
    int cy = std::clamp(y, 0, 239);
    std::lock_guard<std::mutex> lk(_mu);
    if (!_pen_held) return;
    if (!_touch_queue.empty() && _touch_queue.back().down) {
        if (_touch_queue.back().x == cx && _touch_queue.back().y == cy) return;
        if (_touch_queue.size() >= 256) {
            _touch_queue.back().x = cx;
            _touch_queue.back().y = cy;
            return;
        }
    }
    _touch_queue.push_back(TouchEvent{true, cx, cy});
}

void InputController::pen_up(int x, int y) {
    int cx = std::clamp(x, 0, 319);
    int cy = std::clamp(y, 0, 239);
    std::lock_guard<std::mutex> lk(_mu);
    _pen_held = false;
    _touch_queue.push_back(TouchEvent{false, cx, cy});
}

void InputController::tap(int x, int y) {
    pen_down(x, y);
    pen_up(x, y);
}

void InputController::key_press(uint32_t keycode) {
    std::lock_guard<std::mutex> lk(_mu);
    _queue.push_back(GuestEvent{bkey::UI_EVENT_KEY, keycode, 0, -1});
}

void InputController::type_text(const std::string& text) {
    for (unsigned char ch : text) {
        if (ch == '\n' || ch == '\r') key_press(bkey::KEY_ENTER);
        else if (ch == '\b') key_press(bkey::KEY_DEL);
        else if (ch == ' ') key_press(bkey::KEY_SPACE);
        else if (ch >= 'a' && ch <= 'z') key_press(ch - 'a' + 'A');
        else key_press(ch);
    }
}

uint32_t InputController::map_vk(uint32_t vk) {
    switch (vk) {
        case VK_ESCAPE: return bkey::KEY_ESC;
        case VK_LEFT: return bkey::KEY_LEFT;
        case VK_UP: return bkey::KEY_UP;
        case VK_RIGHT: return bkey::KEY_RIGHT;
        case VK_DOWN: return bkey::KEY_DOWN;
        case VK_PRIOR: return bkey::KEY_PGUP;
        case VK_NEXT: return bkey::KEY_PGDN;
        case VK_BACK:
        case VK_DELETE: return bkey::KEY_DEL;
        case VK_INSERT: return bkey::KEY_INS;
        case VK_RETURN: return bkey::KEY_ENTER;
        case VK_TAB: return bkey::KEY_TAB;
        case VK_CAPITAL: return bkey::KEY_CAPS;
        case VK_HOME: return bkey::KEY_HOME;
        case VK_F1: return bkey::KEY_F1;
        case VK_F2: return bkey::KEY_F2;
        case VK_F3: return bkey::KEY_F3;
        case VK_F4: return bkey::KEY_F4;
        case VK_F5: return bkey::KEY_F5;
        case VK_F6: return bkey::KEY_MENU;
        case VK_F7: return bkey::KEY_HOME;
        case VK_F8: return bkey::KEY_TTS;
        case VK_F9: return bkey::KEY_IME;
        case VK_F10: return bkey::KEY_SEARCH;
        case VK_F11: return bkey::KEY_APP_DICT_EN_ZH_BESTA;
        case VK_F12: return bkey::KEY_APP_DICT_ZH_EN_BESTA;
        default: return 0;
    }
}

uint32_t InputController::map_char(uint32_t ch) {
    if (ch == ' ') return bkey::KEY_SPACE;
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 'A';
    if (ch >= 0x21 && ch <= 0x7E) return ch;
    return 0;
}

uint32_t InputController::map_pc_key(uint32_t vk, bool shift, bool ctrl) {
    if (ctrl) {
        if (vk == VK_SPACE) return bkey::KEY_IME;
        return 0;
    }
    if (vk >= 'A' && vk <= 'Z') {
        return vk;
    }
    if (vk >= '0' && vk <= '9') {
        if (!shift) return vk;
        static constexpr char kShiftDigits[10] = {')', '!', '@', '#', '$', '%', '^', '&', '*', '('};
        return static_cast<uint32_t>(kShiftDigits[vk - '0']);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return '0' + (vk - VK_NUMPAD0);
    }
    switch (vk) {
        case VK_ADD: return '+';
        case VK_SUBTRACT: return '-';
        case VK_MULTIPLY: return '*';
        case VK_DIVIDE: return '/';
        case VK_DECIMAL: return '.';
        case VK_OEM_MINUS: return shift ? static_cast<uint32_t>('-') : bkey::KEY_MENU;   // candidate Ⅰ / -
        case VK_OEM_PLUS:  return shift ? static_cast<uint32_t>('+') : bkey::KEY_FONT;   // candidate Ⅱ / +
        case VK_OEM_3:     return shift ? bkey::KEY_SYMBOL : bkey::KEY_IME;              // ` -> IME, ~ -> Symbol
        case VK_OEM_COMMA: return shift ? '<' : ',';
        case VK_OEM_PERIOD: return shift ? '>' : '.';
        case VK_OEM_2:     return shift ? '?' : '/';
        case VK_OEM_1:     return shift ? ':' : ';';
        case VK_OEM_7:     return shift ? '"' : '\'';
        case VK_OEM_4:     return '[';
        case VK_OEM_6:     return ']';
        case VK_ESCAPE:    return bkey::KEY_ESC;
        case VK_LEFT:      return bkey::KEY_LEFT;
        case VK_UP:        return bkey::KEY_UP;
        case VK_RIGHT:     return bkey::KEY_RIGHT;
        case VK_DOWN:      return bkey::KEY_DOWN;
        case VK_PRIOR:     return shift ? bkey::KEY_SHIFT_PGUP : bkey::KEY_PGUP;
        case VK_NEXT:      return shift ? bkey::KEY_SHIFT_PGDN : bkey::KEY_PGDN;
        case VK_BACK:
        case VK_DELETE:    return bkey::KEY_DEL;
        case VK_INSERT:    return bkey::KEY_INS;
        case VK_RETURN:    return bkey::KEY_ENTER;
        case VK_SPACE:     return bkey::KEY_SPACE;
        case VK_TAB:       return shift ? bkey::KEY_TOGGLE_SC_TC : bkey::KEY_TAB;
        case VK_CAPITAL:   return bkey::KEY_CAPS;
        case VK_HOME:      return bkey::KEY_HOME;
        case VK_F1:        return bkey::KEY_F1;
        case VK_F2:        return bkey::KEY_F2;
        case VK_F3:        return bkey::KEY_F3;
        case VK_F4:        return bkey::KEY_F4;
        case VK_F5:        return bkey::KEY_F5;
        case VK_F6:        return bkey::KEY_HOME;
        case VK_F7:        return bkey::KEY_LANG_ENG;
        case VK_F8:        return bkey::KEY_LANG_CHN;
        case VK_F9:        return bkey::KEY_IME;
        case VK_F10:       return bkey::KEY_SEARCH;
        case VK_F11:       return bkey::KEY_APP_DICT_EN_OXFORD;
        case VK_F12:       return bkey::KEY_APP_DICT_EN_ZH_BESTA;
        default:           return 0;
    }
}

int InputController::flush_to_guest(uint8_t* sdram_ptr, size_t sdram_size, bool include_touch) {
    std::lock_guard<std::mutex> lk(_mu);
    if ((_queue.empty() && (!include_touch || _touch_queue.empty())) || !sdram_ptr) return 0;
    if (_pen_ring_va < BESTA_SDRAM_BASE || _pen_struct_va < BESTA_SDRAM_BASE) return 0;

    size_t ring_off = _pen_ring_va - BESTA_SDRAM_BASE;
    size_t struct_off = _pen_struct_va - BESTA_SDRAM_BASE;
    if (ring_off + 4 + 32 * 12 > sdram_size || struct_off + 12 > sdram_size) return 0;

    uint16_t r_idx = 0, w_idx = 0;
    std::memcpy(&r_idx, sdram_ptr + ring_off, 2);
    std::memcpy(&w_idx, sdram_ptr + ring_off + 2, 2);
    if (r_idx >= 32 || w_idx >= 32) return 0;

    int pushed = 0;
    while (!_queue.empty()) {
        uint16_t nxt = (w_idx + 1) % 32;
        if (nxt == r_idx) break;
        const GuestEvent& ev = _queue.front();
        if (ev.ev_type == bkey::UI_EVENT_KEY && pushed > 0) break;

        GuestEvent item = ev;
        _queue.pop_front();

        uint32_t pkt[3] = {item.ev_type, item.param, item.extra};
        std::memcpy(sdram_ptr + ring_off + 4 + size_t(w_idx) * 12, pkt, 12);
        w_idx = nxt;
        if (item.pen_down >= 0) {
            uint16_t down = item.pen_down ? 1 : 0;
            std::memcpy(sdram_ptr + struct_off + 0x0A, &down, 2);
        }
        ++pushed;
        ++_injected_count;
        if (item.ev_type == bkey::UI_EVENT_KEY) break;
    }

    if (include_touch) {
        while (!_touch_queue.empty()) {
            uint16_t nxt = (w_idx + 1) % 32;
            if (nxt == r_idx) break;
            TouchEvent tev = _touch_queue.front();
            _touch_queue.pop_front();

            uint32_t cx = static_cast<uint32_t>(std::clamp(tev.x, 0, 319));
            uint32_t cy = static_cast<uint32_t>(std::clamp(tev.y, 0, 239));
            uint32_t ev_type = tev.down ? bkey::UI_EVENT_TOUCH_BEGIN : bkey::UI_EVENT_TOUCH_END;
            uint32_t pkt[3] = {ev_type, (cy << 16) | cx, 0u};
            std::memcpy(sdram_ptr + ring_off + 4 + size_t(w_idx) * 12, pkt, 12);
            w_idx = nxt;
            uint16_t down = tev.down ? 1u : 0u;
            std::memcpy(sdram_ptr + struct_off + 0x0A, &down, 2);
            ++pushed;
            ++_injected_count;
        }
    }

    if (pushed > 0) {
        std::memcpy(sdram_ptr + ring_off + 2, &w_idx, 2);
    }
    return pushed;
}
