#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <imm.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>

#include "hardware_ui.h"
#include "input.h"
#include "lcd.h"
#include "machine.h"
#include "profiles.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr COLORREF COL_SHELL      = RGB(28, 32, 40);
constexpr COLORREF COL_PANEL      = RGB(37, 42, 53);
constexpr COLORREF COL_LCD_FRAME  = RGB(16, 19, 24);
constexpr COLORREF COL_KEY        = RGB(52, 59, 73);
constexpr COLORREF COL_KEY_HOT    = RGB(47, 61, 82);
constexpr COLORREF COL_KEY_NAV    = RGB(72, 82, 102);
constexpr COLORREF COL_KEY_ACCENT = RGB(224, 123, 36);
constexpr COLORREF COL_TEXT       = RGB(237, 241, 247);
constexpr COLORREF COL_MUTED      = RGB(155, 166, 184);
constexpr COLORREF COL_ERROR      = RGB(255, 107, 107);
constexpr COLORREF COL_BORDER     = RGB(75, 85, 105);

constexpr UINT_PTR TIMER_UI_REFRESH = 1;
constexpr UINT WM_APP_UI_EVENT = WM_APP + 1;

enum ControlId : int {
    ID_COMBO_PROFILE = 1001,
    ID_COMBO_SPEED   = 1002,
    ID_BTN_QUICK     = 1003,
    ID_BTN_RESET     = 1004,
    ID_BTN_PAUSE     = 1005,
    ID_BTN_SCALE     = 1006,
    ID_BTN_SAVE_Q    = 1007,
    ID_BTN_LOAD_Q    = 1008,
    ID_BTN_SAVE_AS   = 1009,
    ID_BTN_LOAD_FROM = 1010,
    ID_BTN_MOUNT_SD  = 1011,
    ID_BTN_RESET_C   = 1012,
    ID_BTN_SHOT      = 1013,
    ID_BTN_AUDIO     = 1014,
    ID_BTN_PC_KBD    = 1015,
    ID_BTN_FW_DIR    = 1016,
    ID_LCD_VIEW      = 1020,
    ID_BEZEL_L       = 1021,
    ID_BEZEL_R       = 1022,
    ID_KBD_DECK      = 1023,
    ID_KEY_BASE      = 2000,
};

enum class PanelKind { LeftBezel, RightBezel, KeyboardDeck };

struct ButtonMeta {
    std::wstring label;
    COLORREF bg = COL_KEY;
    uint32_t keycode = 0;  // nonzero if Besta virtual key
};

enum class CmdType {
    ResetProfile,
    ResetOverlay,
    MountSD,
    QuickSetup,
    SaveState,
    LoadState,
    TakeScreenshot,
    SetAudioEnabled,
};

struct WorkerCmd {
    CmdType type;
    std::string str_arg;
    std::wstring wstr_arg;
    bool bool_arg = false;
};

struct UiSnapshot {
    uint64_t frame_seq = 0;
    std::vector<uint32_t> bgra;
    std::string profile_key;
    bool gpb10_high = false;
    uint32_t pc = 0;
    uint64_t total_insns = 0;
    uint64_t swi_count = 0;
    uint64_t irq_count = 0;
    uint64_t nand_reads = 0;
    uint64_t nand_writes = 0;
    size_t overlay_pages = 0;
    bool audio_streaming = false;
    std::string last_app = "-";
    std::string halted_error;
};

struct UiNotice {
    bool is_error = false;
    std::wstring title;
    std::wstring message;
    bool update_sd_badge = false;
    std::wstring sd_badge_text;
    bool update_status_flash = false;
    std::wstring status_flash;
    bool invalidate_chin = false;
};

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring out(n, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
        return out;
    }
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

class EmulatorWindow {
public:
    bool init(HINSTANCE hInst, const std::string& profile_key, int scale, SpeedMode speed,
              const std::wstring& sd_dir, bool auto_setup, bool audio_on) {
        _hInst = hInst;
        _scale = std::clamp(scale, 1, 3);
        _audio_on = audio_on;

        _br_shell = CreateSolidBrush(COL_SHELL);
        _br_panel = CreateSolidBrush(COL_PANEL);
        _br_lcd_frame = CreateSolidBrush(COL_LCD_FRAME);

        _font_ui = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        _font_key = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        _font_mono = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

        _machine = std::make_unique<BestaMachine>(profile_key, true, audio_on);
        _machine->set_speed_mode(speed);
        if (!sd_dir.empty()) {
            _machine->mount_sd_dir(sd_dir);
            _sd_text = L"SD(只读): " + fs::path(sd_dir).filename().wstring() + L" (" +
                       std::to_wstring(_machine->sd_card()->files().size()) + L")";
        } else {
            _sd_text = L"SD: 未挂载";
        }

        _ui_profile_key = _machine->profile().key;
        _ui_gpb10_high = _machine->profile().gpb10_high;
        _worker_bgra.resize(BESTA_LCD_PIXELS, 0xFFFFFFFFu);
        _frame_bgra.resize(BESTA_LCD_PIXELS, 0xFFFFFFFFu);
        publish_snapshot(true);
        {
            std::lock_guard<std::mutex> lk(_snap_mu);
            _frame_bgra = _published_snap.bgra;
            _drawn_seq = _published_snap.frame_seq;
        }

        register_classes();

        _hwnd = CreateWindowExW(
            0, L"BestaEmuMainWnd", L"Besta BA707 / BA709 全系统真机模拟器 (C++20 原生极速版)",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
            CW_USEDEFAULT, CW_USEDEFAULT, 800, 760,
            nullptr, nullptr, _hInst, this);
        if (!_hwnd) return false;

        build_controls(profile_key, speed);
        layout_window();
        if (_pc_kbd_on) {
            _saved_himc = ImmAssociateContext(_hwnd, nullptr);
        }
        ShowWindow(_hwnd, SW_SHOW);
        UpdateWindow(_hwnd);
        SetFocus(_hwnd);

        if (auto_setup) {
            enqueue_cmd(WorkerCmd{CmdType::QuickSetup, "", L""});
        }

        _last_mips_time = std::chrono::steady_clock::now();
        _worker = std::thread(&EmulatorWindow::worker_loop, this);
        SetTimer(_hwnd, TIMER_UI_REFRESH, 16, nullptr);
        return true;
    }

    ~EmulatorWindow() {
        shutdown();
        _hw_fonts.destroy();
        if (_br_shell) DeleteObject(_br_shell);
        if (_br_panel) DeleteObject(_br_panel);
        if (_br_lcd_frame) DeleteObject(_br_lcd_frame);
        if (_font_ui) DeleteObject(_font_ui);
        if (_font_key) DeleteObject(_font_key);
        if (_font_mono) DeleteObject(_font_mono);
    }

    bool pre_translate_message(const MSG& msg) {
        if (!_pc_kbd_on || !_hwnd || GetActiveWindow() != _hwnd) return false;
        if (SendMessageW(_combo_profile, CB_GETDROPPEDSTATE, 0, 0) != 0 ||
            SendMessageW(_combo_speed, CB_GETDROPPEDSTATE, 0, 0) != 0) {
            return false;
        }

        if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
            uint32_t vk = static_cast<uint32_t>(msg.wParam);
            bool alt = (msg.lParam & (1LL << 29)) != 0;
            if (alt && vk == VK_F4) return false;

            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (ctrl && vk == 'V') {
                paste_clipboard_text();
                return true;
            }
            uint32_t code = InputController::map_pc_key(vk, shift, ctrl);
            if (code != 0) {
                _machine->input().key_press(code);
                int idx = find_key_by_keycode(_kbd_keys, code);
                if (idx != _pc_pressed_kbd_idx) {
                    _pc_pressed_kbd_idx = idx;
                    InvalidateRect(_hwnd_kbd, nullptr, FALSE);
                }
                return true;
            }
        } else if (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP) {
            if (_pc_pressed_kbd_idx != -1) {
                _pc_pressed_kbd_idx = -1;
                InvalidateRect(_hwnd_kbd, nullptr, FALSE);
            }
        }
        return false;
    }

    HWND hwnd() const { return _hwnd; }

private:
    void shutdown() {
        if (!_closing.exchange(true)) {
            _cancel_quick = true;
            if (_worker.joinable()) _worker.join();
            if (_machine) _machine->close();
        }
    }

    void register_classes() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &EmulatorWindow::wnd_proc_thunk;
        wc.hInstance = _hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = _br_shell;
        wc.lpszClassName = L"BestaEmuMainWnd";
        RegisterClassExW(&wc);

        WNDCLASSEXW lwc{};
        lwc.cbSize = sizeof(lwc);
        lwc.lpfnWndProc = &EmulatorWindow::lcd_proc_thunk;
        lwc.hInstance = _hInst;
        lwc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        lwc.lpszClassName = L"BestaEmuLcdWnd";
        RegisterClassExW(&lwc);

        WNDCLASSEXW pwc{};
        pwc.cbSize = sizeof(pwc);
        pwc.lpfnWndProc = &EmulatorWindow::panel_proc_thunk;
        pwc.hInstance = _hInst;
        pwc.hCursor = LoadCursorW(nullptr, IDC_HAND);
        pwc.hbrBackground = nullptr;
        pwc.lpszClassName = L"BestaEmuPanelWnd";
        RegisterClassExW(&pwc);
    }

    HWND make_button(int id, const std::wstring& label, COLORREF bg, uint32_t keycode = 0) {
        _btn_meta[id] = ButtonMeta{label, bg, keycode};
        HWND h = CreateWindowExW(
            0, L"BUTTON", label.c_str(),
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            0, 0, 60, 28,
            _hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), _hInst, nullptr);
        return h;
    }

    void build_controls(const std::string& profile_key, SpeedMode speed) {
        _lbl_fw = CreateWindowExW(0, L"STATIC", L"固件:", WS_CHILD | WS_VISIBLE,
                                  0, 0, 40, 22, _hwnd, nullptr, _hInst, nullptr);
        SendMessageW(_lbl_fw, WM_SETFONT, reinterpret_cast<WPARAM>(_font_ui), TRUE);

        _combo_profile = CreateWindowExW(0, L"COMBOBOX", nullptr,
                                         WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                                         0, 0, 230, 200, _hwnd, reinterpret_cast<HMENU>(ID_COMBO_PROFILE), _hInst, nullptr);
        SendMessageW(_combo_profile, WM_SETFONT, reinterpret_cast<WPARAM>(_font_ui), TRUE);
        const auto& profs = get_all_profiles();
        int sel_prof = 0;
        for (size_t i = 0; i < profs.size(); ++i) {
            SendMessageW(_combo_profile, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(profs[i].label.c_str()));
            if (profs[i].key == profile_key) sel_prof = static_cast<int>(i);
        }
        SendMessageW(_combo_profile, CB_SETCURSEL, sel_prof, 0);

        _lbl_speed = CreateWindowExW(0, L"STATIC", L"速度:", WS_CHILD | WS_VISIBLE,
                                     0, 0, 40, 22, _hwnd, nullptr, _hInst, nullptr);
        SendMessageW(_lbl_speed, WM_SETFONT, reinterpret_cast<WPARAM>(_font_ui), TRUE);

        _combo_speed = CreateWindowExW(0, L"COMBOBOX", nullptr,
                                       WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                                       0, 0, 90, 200, _hwnd, reinterpret_cast<HMENU>(ID_COMBO_SPEED), _hInst, nullptr);
        SendMessageW(_combo_speed, WM_SETFONT, reinterpret_cast<WPARAM>(_font_ui), TRUE);
        const wchar_t* spd_labels[5] = {L"0.5x 慢速", L"1x 真机", L"2x 加速", L"4x 极速", L"全速 (Max)"};
        for (auto* sl : spd_labels) {
            SendMessageW(_combo_speed, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(sl));
        }
        SendMessageW(_combo_speed, CB_SETCURSEL, static_cast<int>(speed), 0);

        _btn_quick    = make_button(ID_BTN_QUICK,     L"快速进桌面", COL_KEY_ACCENT);
        _btn_reset    = make_button(ID_BTN_RESET,     L"重启",       COL_KEY);
        _btn_pause    = make_button(ID_BTN_PAUSE,     L"暂停",       COL_KEY);
        _btn_fw_dir   = make_button(ID_BTN_FW_DIR,    L"选固件",     COL_KEY_HOT);
        _btn_scale    = make_button(ID_BTN_SCALE,     L"缩放:" + std::to_wstring(_scale) + L"x", COL_KEY);
        _btn_save_q   = make_button(ID_BTN_SAVE_Q,    L"快速存档",   COL_KEY_HOT);
        _btn_load_q   = make_button(ID_BTN_LOAD_Q,    L"快速读档",   COL_KEY_HOT);
        _btn_save_as  = make_button(ID_BTN_SAVE_AS,   L"另存快照",   COL_KEY);
        _btn_load_from= make_button(ID_BTN_LOAD_FROM, L"加载快照",   COL_KEY);
        _btn_mount_sd = make_button(ID_BTN_MOUNT_SD,  L"挂载SD(A:)", COL_KEY);
        _btn_reset_c  = make_button(ID_BTN_RESET_C,   L"重置C:盘",   COL_KEY);
        _btn_shot     = make_button(ID_BTN_SHOT,      L"截图",       COL_KEY);
        _btn_audio    = make_button(ID_BTN_AUDIO,     _audio_on ? L"声音:开" : L"声音:关", COL_KEY);
        _btn_pc_kbd   = make_button(ID_BTN_PC_KBD,    L"键盘:开",    COL_KEY_HOT);

        _lbl_brand = CreateWindowExW(0, L"STATIC", L"BESTA CD-700+/CD-800+  //  W55PA71 80MHz ARM7TDMI (C++20)",
                                     WS_CHILD | WS_VISIBLE, 0, 0, 440, 20, _hwnd, nullptr, _hInst, nullptr);
        SendMessageW(_lbl_brand, WM_SETFONT, reinterpret_cast<WPARAM>(_font_mono), TRUE);

        _lbl_sd = CreateWindowExW(0, L"STATIC", _sd_text.c_str(),
                                  WS_CHILD | WS_VISIBLE | SS_RIGHT, 0, 0, 200, 20, _hwnd, nullptr, _hInst, nullptr);
        SendMessageW(_lbl_sd, WM_SETFONT, reinterpret_cast<WPARAM>(_font_ui), TRUE);

        _panel_bezel_l = PanelState{PanelKind::LeftBezel, this};
        _panel_bezel_r = PanelState{PanelKind::RightBezel, this};
        _panel_kbd     = PanelState{PanelKind::KeyboardDeck, this};

        _hwnd_bezel_l = CreateWindowExW(
            0, L"BestaEmuPanelWnd", nullptr,
            WS_CHILD | WS_VISIBLE,
            0, 0, 88, BESTA_LCD_HEIGHT * _scale,
            _hwnd, reinterpret_cast<HMENU>(ID_BEZEL_L), _hInst, &_panel_bezel_l);

        _hwnd_lcd = CreateWindowExW(
            0, L"BestaEmuLcdWnd", nullptr,
            WS_CHILD | WS_VISIBLE,
            0, 0, BESTA_LCD_WIDTH * _scale, BESTA_LCD_HEIGHT * _scale,
            _hwnd, reinterpret_cast<HMENU>(ID_LCD_VIEW), _hInst, this);

        _hwnd_bezel_r = CreateWindowExW(
            0, L"BestaEmuPanelWnd", nullptr,
            WS_CHILD | WS_VISIBLE,
            0, 0, 88, BESTA_LCD_HEIGHT * _scale,
            _hwnd, reinterpret_cast<HMENU>(ID_BEZEL_R), _hInst, &_panel_bezel_r);

        _hwnd_kbd = CreateWindowExW(
            0, L"BestaEmuPanelWnd", nullptr,
            WS_CHILD | WS_VISIBLE,
            0, 0, 800, 262,
            _hwnd, reinterpret_cast<HMENU>(ID_KBD_DECK), _hInst, &_panel_kbd);

        _lbl_status1 = CreateWindowExW(0, L"STATIC", L"初始化完成...",
                                       WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
                                       0, 0, 600, 20, _hwnd, nullptr, _hInst, nullptr);
        SendMessageW(_lbl_status1, WM_SETFONT, reinterpret_cast<WPARAM>(_font_mono), TRUE);
        _lbl_status2 = CreateWindowExW(0, L"STATIC", L"准备就绪",
                                       WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
                                       0, 0, 600, 20, _hwnd, nullptr, _hInst, nullptr);
        SendMessageW(_lbl_status2, WM_SETFONT, reinterpret_cast<WPARAM>(_font_mono), TRUE);
    }

    void layout_window() {
        _hw_fonts.create(_scale);

        const int lcd_w = BESTA_LCD_WIDTH * _scale;
        const int lcd_h = BESTA_LCD_HEIGHT * _scale;
        const int bezel_w = (_scale == 1) ? 72 : (_scale == 2 ? 88 : 104);
        const int glass_w = lcd_w + 2 * bezel_w;
        const int win_w = std::max(860, glass_w + 28);
        const int pad = 10;

        int y = 8;
        // Row 1 toolbar
        int x = pad;
        MoveWindow(_lbl_fw, x, y + 4, 38, 22, TRUE); x += 40;
        MoveWindow(_combo_profile, x, y, 278, 200, TRUE); x += 284;
        MoveWindow(_lbl_speed, x, y + 4, 38, 22, TRUE); x += 40;
        MoveWindow(_combo_speed, x, y, 104, 200, TRUE); x += 112;
        MoveWindow(_btn_quick, x, y, 88, 26, TRUE); x += 94;
        MoveWindow(_btn_reset, x, y, 54, 26, TRUE); x += 60;
        MoveWindow(_btn_pause, x, y, 54, 26, TRUE); x += 60;
        MoveWindow(_btn_fw_dir, x, y, 62, 26, TRUE);

        // Row 2 toolbar
        y += 32;
        x = pad;
        HWND r2[10] = {_btn_scale, _btn_save_q, _btn_load_q, _btn_save_as, _btn_load_from,
                       _btn_mount_sd, _btn_reset_c, _btn_shot, _btn_audio, _btn_pc_kbd};
        int w2[10]  = {66, 70, 70, 70, 70, 82, 66, 52, 66, 68};
        for (int i = 0; i < 10; ++i) {
            MoveWindow(r2[i], x, y, w2[i], 26, TRUE);
            x += w2[i] + 6;
        }

        // Brand + SD badge aligned with glass screen assembly
        y += 34;
        int glass_x = (win_w - glass_w) / 2;
        _lcd_x = glass_x + bezel_w;
        _lcd_w = lcd_w;
        MoveWindow(_lbl_brand, glass_x, y, std::max(340, glass_w - 170), 20, TRUE);
        MoveWindow(_lbl_sd, glass_x + glass_w - 170, y, 170, 20, TRUE);
        y += 22;

        // Touch bezels flush with LCD inside glass frame + silver chin directly below
        _glass_rc = RECT{glass_x - 2, y - 2, glass_x + glass_w + 2, y + lcd_h + 2};
        MoveWindow(_hwnd_bezel_l, glass_x, y, bezel_w, lcd_h, TRUE);
        MoveWindow(_hwnd_lcd, _lcd_x, y, _lcd_w, lcd_h, TRUE);
        MoveWindow(_hwnd_bezel_r, _lcd_x + _lcd_w, y, bezel_w, lcd_h, TRUE);
        y += lcd_h;

        _chin_rc = RECT{glass_x - 2, y, glass_x + glass_w + 2, y + 20};
        y += 26;

        // Hardware metallic keyboard deck
        int kbd_w = win_w - 2 * pad;
        int kbd_h = 262;
        MoveWindow(_hwnd_kbd, pad, y, kbd_w, kbd_h, TRUE);
        y += kbd_h + 6;

        _bezel_l_keys = build_left_bezel_keys(bezel_w, lcd_h);
        _bezel_r_keys = build_right_bezel_keys(bezel_w, lcd_h);
        _kbd_keys = build_keyboard_deck_keys(kbd_w, kbd_h);

        MoveWindow(_lbl_status1, pad, y, win_w - 2 * pad, 20, TRUE);
        y += 22;
        MoveWindow(_lbl_status2, pad, y, win_w - 2 * pad, 20, TRUE);
        y += 26;

        RECT rc{0, 0, win_w, y};
        DWORD style = static_cast<DWORD>(GetWindowLongW(_hwnd, GWL_STYLE));
        AdjustWindowRectEx(&rc, style, FALSE, 0);
        SetWindowPos(_hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                     SWP_NOMOVE | SWP_NOZORDER);
        InvalidateRect(_hwnd, nullptr, TRUE);
        InvalidateRect(_hwnd_bezel_l, nullptr, FALSE);
        InvalidateRect(_hwnd_bezel_r, nullptr, FALSE);
        InvalidateRect(_hwnd_kbd, nullptr, FALSE);
    }

    void enqueue_cmd(WorkerCmd cmd) {
        std::lock_guard<std::mutex> lk(_cmd_mu);
        _cmd_q.push_back(std::move(cmd));
    }

    void push_ui_notice(UiNotice n) {
        std::lock_guard<std::mutex> lk(_ui_mu);
        _ui_q.push_back(std::move(n));
    }

    std::wstring default_quick_slot_path() const {
        return (fs::path(get_state_dir()) / utf8_to_wide(_ui_profile_key + "_quick.bst")).wstring();
    }

    static std::wstring quick_slot_path_for(const std::string& profile_key) {
        return (fs::path(get_state_dir()) / utf8_to_wide(profile_key + "_quick.bst")).wstring();
    }

    void publish_snapshot(bool force_frame = false) {
        if (!_machine) return;
        uint64_t seq = _machine->lcd().frame_seq();
        bool frame_changed = force_frame || (seq != _worker_published_seq);
        if (frame_changed) {
            if (_worker_bgra.size() != BESTA_LCD_PIXELS) {
                _worker_bgra.resize(BESTA_LCD_PIXELS);
            }
            _machine->lcd().snapshot_bgra(_worker_bgra.data());
            _worker_published_seq = seq;
        }

        std::string app = _machine->last_app();
        std::string err = _machine->halted_error();
        const auto& prof = _machine->profile();
        const auto& nand = _machine->nand();

        std::lock_guard<std::mutex> lk(_snap_mu);
        _published_snap.frame_seq = seq;
        if (frame_changed) {
            _published_snap.bgra = _worker_bgra;
        }
        _published_snap.profile_key = prof.key;
        _published_snap.gpb10_high = prof.gpb10_high;
        _published_snap.pc = _machine->pc();
        _published_snap.total_insns = _machine->total_insns();
        _published_snap.swi_count = _machine->swi_count();
        _published_snap.irq_count = _machine->irq_count();
        _published_snap.nand_reads = nand.read_count();
        _published_snap.nand_writes = nand.write_count();
        _published_snap.overlay_pages = nand.overlay_page_count();
        _published_snap.audio_streaming = _machine->is_audio_streaming();
        _published_snap.last_app = std::move(app);
        _published_snap.halted_error = std::move(err);
    }

    void worker_loop() {
        using clock = std::chrono::steady_clock;
        auto master_epoch = clock::now();
        uint64_t master_ticks = 0;
        uint64_t master_paced = 0;
        SpeedMode last_pace_mode = _machine->speed_mode();

        auto reset_master_clock = [&]() {
            master_epoch = clock::now();
            master_ticks = 0;
            master_paced = 0;
        };

        while (!_closing.load(std::memory_order_relaxed)) {
            bool did_cmd = false;
            // Drain pending commands
            while (!_closing.load(std::memory_order_relaxed)) {
                WorkerCmd cmd;
                {
                    std::lock_guard<std::mutex> lk(_cmd_mu);
                    if (_cmd_q.empty()) break;
                    cmd = std::move(_cmd_q.front());
                    _cmd_q.pop_front();
                }
                did_cmd = true;

                try {
                    if (cmd.type == CmdType::ResetProfile) {
                        _cancel_quick = false;
                        _machine->reset(cmd.str_arg);
                        reset_master_clock();
                        UiNotice n;
                        n.invalidate_chin = true;
                        push_ui_notice(std::move(n));
                    } else if (cmd.type == CmdType::ResetOverlay) {
                        _cancel_quick = false;
                        if (!_machine->nand().reset_overlay()) {
                            UiNotice n;
                            n.is_error = true;
                            n.title = L"重置 C: 盘失败";
                            n.message = L"无法删除本地 C: 修改副本文件，请检查文件占用或权限。";
                            push_ui_notice(std::move(n));
                        } else {
                            _machine->reset("");
                            reset_master_clock();
                            UiNotice n;
                            n.invalidate_chin = true;
                            push_ui_notice(std::move(n));
                        }
                    } else if (cmd.type == CmdType::MountSD) {
                        VirtualSDCard* sd = _machine->mount_sd_dir(cmd.wstr_arg);
                        UiNotice n;
                        n.update_sd_badge = true;
                        n.sd_badge_text = L"SD(只读): " + fs::path(cmd.wstr_arg).filename().wstring() +
                                          L" (" + std::to_wstring(sd->files().size()) + L")";
                        push_ui_notice(std::move(n));
                    } else if (cmd.type == CmdType::QuickSetup) {
                        _cancel_quick = false;
                        _machine->run_quick_setup(_cancel_quick, [this]() { publish_snapshot(); });
                        reset_master_clock();
                    } else if (cmd.type == CmdType::SaveState) {
                        std::wstring target = cmd.wstr_arg.empty()
                                                  ? quick_slot_path_for(_machine->profile().key)
                                                  : cmd.wstr_arg;
                        std::string err;
                        if (_machine->save_state(target, err)) {
                            UiNotice n;
                            n.update_status_flash = true;
                            n.status_flash = L"已保存快照 -> " + target;
                            push_ui_notice(std::move(n));
                        } else {
                            UiNotice n;
                            n.is_error = true;
                            n.title = L"保存快照失败";
                            n.message = utf8_to_wide(err);
                            push_ui_notice(std::move(n));
                        }
                    } else if (cmd.type == CmdType::LoadState) {
                        std::wstring target = cmd.wstr_arg.empty()
                                                  ? quick_slot_path_for(_machine->profile().key)
                                                  : cmd.wstr_arg;
                        std::string err;
                        if (_machine->load_state(target, err)) {
                            reset_master_clock();
                            UiNotice n;
                            n.update_status_flash = true;
                            n.status_flash = L"已加载快照 <- " + target;
                            n.invalidate_chin = true;
                            push_ui_notice(std::move(n));
                        } else {
                            UiNotice n;
                            n.is_error = true;
                            n.title = L"加载快照失败";
                            n.message = utf8_to_wide(err);
                            push_ui_notice(std::move(n));
                        }
                    } else if (cmd.type == CmdType::TakeScreenshot) {
                        SYSTEMTIME st{};
                        GetLocalTime(&st);
                        wchar_t fn[128];
                        swprintf(fn, 128, L"screenshot_%hs_%04d%02d%02d_%02d%02d%02d.png",
                                 _machine->profile().key.c_str(),
                                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
                        std::wstring out = (fs::path(get_state_dir()) / fn).wstring();
                        if (_machine->lcd().save_png(out)) {
                            UiNotice n;
                            n.update_status_flash = true;
                            n.status_flash = L"已保存截图 -> " + out;
                            push_ui_notice(std::move(n));
                        } else {
                            UiNotice n;
                            n.is_error = true;
                            n.title = L"保存截图失败";
                            n.message = L"无法写入截图文件: " + out;
                            push_ui_notice(std::move(n));
                        }
                    } else if (cmd.type == CmdType::SetAudioEnabled) {
                        _machine->set_audio_enabled(cmd.bool_arg);
                    }
                } catch (const std::exception& ex) {
                    UiNotice n;
                    n.is_error = true;
                    n.title = (cmd.type == CmdType::MountSD) ? L"挂载虚拟 SD 卡失败" : L"操作失败";
                    n.message = utf8_to_wide(ex.what());
                    if (cmd.type == CmdType::MountSD) {
                        n.update_sd_badge = true;
                        n.sd_badge_text = _machine->sd_card()
                                              ? (L"SD(只读): " + fs::path(_machine->sd_card()->host_dir()).filename().wstring())
                                              : L"SD: 未挂载";
                    }
                    push_ui_notice(std::move(n));
                }
            }

            if (did_cmd) {
                publish_snapshot();
            }

            if (_paused.load(std::memory_order_relaxed) || !_machine->halted_error().empty()) {
                publish_snapshot();
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
                reset_master_clock();
                continue;
            }

            SpeedMode mode = _machine->speed_mode();
            if (mode != last_pace_mode) {
                last_pace_mode = mode;
                reset_master_clock();
            }

            if (mode == SpeedMode::Speed_Max) {
                if (_machine->last_slice_wfi() && !_machine->has_pending_activity()) {
                    int burst = 0;
                    auto wfi_deadline = clock::now() + std::chrono::milliseconds(6);
                    while (burst < 40 &&
                           !_closing.load(std::memory_order_relaxed) &&
                           !_paused.load(std::memory_order_relaxed) &&
                           !_machine->has_pending_activity()) {
                        {
                            std::lock_guard<std::mutex> lk(_cmd_mu);
                            if (!_cmd_q.empty()) break;
                        }
                        try {
                            if (!_machine->step_slice()) break;
                        } catch (const std::exception& ex) {
                            push_ui_notice(UiNotice{true, L"CPU 异常", utf8_to_wide(ex.what())});
                            break;
                        }
                        ++burst;
                        if (!_machine->last_slice_wfi() || clock::now() >= wfi_deadline) break;
                    }
                    publish_snapshot();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }

                auto batch_end = clock::now() + std::chrono::milliseconds(10);
                while (!_closing.load(std::memory_order_relaxed) &&
                       !_paused.load(std::memory_order_relaxed)) {
                    {
                        std::lock_guard<std::mutex> lk(_cmd_mu);
                        if (!_cmd_q.empty()) break;
                    }
                    if (!_machine->step_slice(250000u, true)) break;
                    if (_machine->last_slice_wfi() && !_machine->has_pending_activity()) break;
                    if (clock::now() >= batch_end) break;
                }
                publish_snapshot();
                continue;
            }

            // Unified wall-clock master scheduler for paced modes (0.5x, 1x, 2x, 4x):
            //   Exact W55PA71 Timer0 rate: 32768 / (17 * 2) = 963.765 Hz @ 1x
            //   CPU + accelerated bus budget: 67.5 MIPS @ 1x (never reset across Active <-> WFI)
            static constexpr uint64_t kTickNum[4] = {16384ULL, 32768ULL, 65536ULL, 131072ULL};
            static constexpr uint64_t kIpsTable[4] = {33750000ULL, 67500000ULL, 135000000ULL, 270000000ULL};
            int mi = static_cast<int>(mode);
            uint64_t max_credit = kIpsTable[mi] / 100ULL;

            auto batch_end = clock::now() + std::chrono::milliseconds(8);
            bool caught_up = false;
            while (!_closing.load(std::memory_order_relaxed) &&
                   !_paused.load(std::memory_order_relaxed)) {
                {
                    std::lock_guard<std::mutex> lk(_cmd_mu);
                    if (!_cmd_q.empty()) break;
                }

                auto elapsed_us_raw = std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - master_epoch).count();
                uint64_t elapsed_us = static_cast<uint64_t>(elapsed_us_raw > 0 ? elapsed_us_raw : 0);
                uint64_t target_ticks = (elapsed_us * kTickNum[mi]) / 34000000ULL;
                if (target_ticks > master_ticks + 250ULL) {
                    reset_master_clock();
                    elapsed_us = 0;
                    target_ticks = 0;
                }
                uint64_t target_paced = (elapsed_us * kIpsTable[mi]) / 1000000ULL;
                if (target_paced > master_paced + max_credit) {
                    master_paced = target_paced - max_credit;
                }

                bool tick_due = (master_ticks < target_ticks);
                bool in_wfi = _machine->last_slice_wfi() && !_machine->has_pending_activity();

                if (in_wfi) {
                    if (!tick_due) {
                        caught_up = true;
                        break;
                    }
                    uint64_t before = _machine->paced_insns();
                    bool ok = false;
                    try {
                        ok = _machine->step_slice(35000u, true);
                    } catch (const std::exception& ex) {
                        push_ui_notice(UiNotice{true, L"CPU 异常", utf8_to_wide(ex.what())});
                        break;
                    }
                    master_paced += (_machine->paced_insns() - before);
                    ++master_ticks;
                    if (!ok) break;
                } else {
                    if (master_paced >= target_paced && !tick_due) {
                        caught_up = true;
                        break;
                    }
                    uint32_t slice_n = (target_paced > master_paced)
                        ? static_cast<uint32_t>(std::clamp<uint64_t>(target_paced - master_paced, 8000ULL, 35000ULL))
                        : 600u;
                    uint64_t before = _machine->paced_insns();
                    bool ok = false;
                    try {
                        ok = _machine->step_slice(slice_n, tick_due);
                    } catch (const std::exception& ex) {
                        push_ui_notice(UiNotice{true, L"CPU 异常", utf8_to_wide(ex.what())});
                        break;
                    }
                    master_paced += (_machine->paced_insns() - before);
                    if (tick_due) ++master_ticks;
                    if (!ok) break;
                }

                if (clock::now() >= batch_end) break;
            }
            publish_snapshot();
            if (caught_up) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    }

    void on_ui_timer() {
        // Drain UI notices from worker
        for (;;) {
            UiNotice n;
            {
                std::lock_guard<std::mutex> lk(_ui_mu);
                if (_ui_q.empty()) break;
                n = std::move(_ui_q.front());
                _ui_q.pop_front();
            }
            if (n.update_sd_badge) {
                _sd_text = n.sd_badge_text;
                SetWindowTextW(_lbl_sd, _sd_text.c_str());
            }
            if (n.update_status_flash) {
                _flash_text = n.status_flash;
                _flash_until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            }
            if (n.invalidate_chin) {
                InvalidateRect(_hwnd, &_chin_rc, FALSE);
            }
            if (n.is_error) {
                MessageBoxW(_hwnd, n.message.c_str(), n.title.c_str(), MB_ICONERROR | MB_OK);
            }
        }

        // Copy telemetry and (when changed) framebuffer from worker's published snapshot
        uint64_t cur_seq = 0;
        std::string snap_profile_key;
        bool snap_gpb10 = false;
        uint32_t snap_pc = 0;
        uint64_t snap_insns = 0, snap_swi = 0, snap_irq = 0;
        uint64_t snap_nr = 0, snap_nw = 0;
        size_t snap_ov = 0;
        bool snap_audio_streaming = false;
        std::string snap_app, snap_err;
        bool frame_copied = false;
        {
            std::lock_guard<std::mutex> lk(_snap_mu);
            cur_seq = _published_snap.frame_seq;
            if (cur_seq != _drawn_seq && _published_snap.bgra.size() == BESTA_LCD_PIXELS) {
                _frame_bgra = _published_snap.bgra;
                _drawn_seq = cur_seq;
                frame_copied = true;
            }
            snap_profile_key = _published_snap.profile_key;
            snap_gpb10 = _published_snap.gpb10_high;
            snap_pc = _published_snap.pc;
            snap_insns = _published_snap.total_insns;
            snap_swi = _published_snap.swi_count;
            snap_irq = _published_snap.irq_count;
            snap_nr = _published_snap.nand_reads;
            snap_nw = _published_snap.nand_writes;
            snap_ov = _published_snap.overlay_pages;
            snap_audio_streaming = _published_snap.audio_streaming;
            snap_app = _published_snap.last_app;
            snap_err = _published_snap.halted_error;
        }

        if (snap_gpb10 != _ui_gpb10_high) {
            InvalidateRect(_hwnd, &_chin_rc, FALSE);
        }
        if (!snap_profile_key.empty()) {
            _ui_profile_key = snap_profile_key;
        }
        _ui_gpb10_high = snap_gpb10;

        if (frame_copied) {
            ++_fps_frames;
            InvalidateRect(_hwnd_lcd, nullptr, FALSE);
        }

        // Update telemetry every 350ms
        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - _last_mips_time).count();
        if (dt >= 0.35) {
            uint64_t d_insns = (snap_insns >= _last_insns) ? (snap_insns - _last_insns) : snap_insns;
            _mips = (static_cast<double>(d_insns) / dt) / 1000000.0;
            _fps = static_cast<double>(_fps_frames) / dt;
            _last_insns = snap_insns;
            _last_mips_time = now;
            _fps_frames = 0;

            wchar_t line1[256];
            const wchar_t* model = snap_gpb10 ? L"CD-800+" : L"CD-700+";
            swprintf(line1, 256,
                     L"%6.2f MIPS | %4.1f FPS | %ls | PC=%08x | SWI=%llu | IRQ=%llu",
                     _mips, _fps, model, snap_pc,
                     static_cast<unsigned long long>(snap_swi),
                     static_cast<unsigned long long>(snap_irq));
            SetWindowTextW(_lbl_status1, line1);

            if (now < _flash_until && !_flash_text.empty()) {
                _status_is_err = false;
                _status_is_flash = true;
                SetWindowTextW(_lbl_status2, _flash_text.c_str());
            } else {
                wchar_t line2[512];
                const wchar_t* aud = snap_audio_streaming ? L"播放中" : (_audio_on ? L"开" : L"关");
                std::wstring app = utf8_to_wide(snap_app);
                std::wstring err = utf8_to_wide(snap_err);
                _status_is_err = !err.empty();
                _status_is_flash = false;
                swprintf(line2, 512,
                         L"NAND %llu/%llu (ov=%zu) | 音频:%ls | 当前:%ls%ls%ls",
                         static_cast<unsigned long long>(snap_nr),
                         static_cast<unsigned long long>(snap_nw),
                         snap_ov,
                         aud, app.c_str(),
                         err.empty() ? L"" : L" | ERR: ",
                         err.empty() ? L"" : err.c_str());
                SetWindowTextW(_lbl_status2, line2);
            }
        }
    }

    void paint_lcd(HWND hwnd) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = BESTA_LCD_WIDTH;
        bmi.bmiHeader.biHeight = -BESTA_LCD_HEIGHT;  // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        SetStretchBltMode(hdc, COLORONCOLOR);
        StretchDIBits(hdc, 0, 0, rc.right, rc.bottom,
                      0, 0, BESTA_LCD_WIDTH, BESTA_LCD_HEIGHT,
                      _frame_bgra.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
        EndPaint(hwnd, &ps);
    }

    static std::pair<int, int> map_client_to_lcd(HWND hwnd, LPARAM lp) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        int cw = std::max<int>(1, rc.right);
        int ch = std::max<int>(1, rc.bottom);
        int mx = static_cast<int>(static_cast<short>(LOWORD(lp)));
        int my = static_cast<int>(static_cast<short>(HIWORD(lp)));
        return {(mx * BESTA_LCD_WIDTH) / cw, (my * BESTA_LCD_HEIGHT) / ch};
    }

    static LRESULT CALLBACK lcd_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        EmulatorWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<EmulatorWindow*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<EmulatorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            switch (msg) {
                case WM_PAINT:
                    self->paint_lcd(hwnd);
                    return 0;
                case WM_ERASEBKGND:
                    return 1;
                case WM_LBUTTONDOWN: {
                    SetFocus(self->_hwnd);
                    SetCapture(hwnd);
                    auto [x, y] = map_client_to_lcd(hwnd, lp);
                    self->_last_pen_x = x;
                    self->_last_pen_y = y;
                    self->_machine->input().pen_down(x, y);
                    return 0;
                }
                case WM_MOUSEMOVE:
                    if (self->_machine->input().is_pen_held()) {
                        auto [x, y] = map_client_to_lcd(hwnd, lp);
                        self->_last_pen_x = x;
                        self->_last_pen_y = y;
                        self->_machine->input().pen_move(x, y);
                    }
                    return 0;
                case WM_LBUTTONUP:
                    {
                        auto [x, y] = map_client_to_lcd(hwnd, lp);
                        self->_last_pen_x = x;
                        self->_last_pen_y = y;
                        self->_machine->input().pen_up(x, y);
                    }
                    if (GetCapture() == hwnd) ReleaseCapture();
                    return 0;
                case WM_CAPTURECHANGED:
                    if (self->_machine->input().is_pen_held()) {
                        self->_machine->input().pen_up(self->_last_pen_x, self->_last_pen_y);
                    }
                    return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    struct PanelState {
        PanelKind kind = PanelKind::KeyboardDeck;
        EmulatorWindow* owner = nullptr;
        int hover_idx = -1;
        int pressed_idx = -1;
        bool tracking_leave = false;
    };

    std::vector<HardwareKey>& panel_keys(PanelKind kind) {
        if (kind == PanelKind::LeftBezel) return _bezel_l_keys;
        if (kind == PanelKind::RightBezel) return _bezel_r_keys;
        return _kbd_keys;
    }

    void toggle_pause() {
        bool p = !_paused.load();
        _paused.store(p);
        _btn_meta[ID_BTN_PAUSE].label = p ? L"继续" : L"暂停";
        InvalidateRect(_btn_pause, nullptr, TRUE);
        InvalidateRect(_hwnd_kbd, nullptr, FALSE);
    }

    static LRESULT CALLBACK panel_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        PanelState* ps = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            ps = static_cast<PanelState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ps));
        } else {
            ps = reinterpret_cast<PanelState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (ps && ps->owner) {
            EmulatorWindow* self = ps->owner;
            auto& keys = self->panel_keys(ps->kind);
            switch (msg) {
                case WM_ERASEBKGND:
                    return 1;
                case WM_PAINT: {
                    PAINTSTRUCT p{};
                    HDC hdc = BeginPaint(hwnd, &p);
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    int w = std::max<int>(1, rc.right);
                    int h = std::max<int>(1, rc.bottom);
                    if (ps->kind == PanelKind::KeyboardDeck) {
                        int active_pressed = (ps->pressed_idx >= 0) ? ps->pressed_idx : self->_pc_pressed_kbd_idx;
                        paint_keyboard_deck(hdc, w, h, keys, ps->hover_idx, active_pressed,
                                            self->_paused.load(std::memory_order_relaxed), self->_hw_fonts);
                    } else {
                        paint_bezel_panel(hdc, w, h, keys, ps->hover_idx, ps->pressed_idx,
                                          ps->kind == PanelKind::LeftBezel, self->_hw_fonts);
                    }
                    EndPaint(hwnd, &p);
                    return 0;
                }
                case WM_MOUSEMOVE: {
                    if (!ps->tracking_leave) {
                        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                        TrackMouseEvent(&tme);
                        ps->tracking_leave = true;
                    }
                    int mx = static_cast<int>(static_cast<short>(LOWORD(lp)));
                    int my = static_cast<int>(static_cast<short>(HIWORD(lp)));
                    int idx = hit_test_keys(keys, mx, my);
                    if (idx != ps->hover_idx) {
                        ps->hover_idx = idx;
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                }
                case WM_MOUSELEAVE:
                    ps->tracking_leave = false;
                    if (ps->hover_idx != -1) {
                        ps->hover_idx = -1;
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                case WM_LBUTTONDOWN:
                case WM_RBUTTONDOWN: {
                    SetFocus(self->_hwnd);
                    SetCapture(hwnd);
                    int mx = static_cast<int>(static_cast<short>(LOWORD(lp)));
                    int my = static_cast<int>(static_cast<short>(HIWORD(lp)));
                    int idx = hit_test_keys(keys, mx, my);
                    ps->pressed_idx = idx;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                case WM_LBUTTONUP:
                case WM_RBUTTONUP: {
                    int mx = static_cast<int>(static_cast<short>(LOWORD(lp)));
                    int my = static_cast<int>(static_cast<short>(HIWORD(lp)));
                    int idx = hit_test_keys(keys, mx, my);
                    int was = ps->pressed_idx;
                    ps->pressed_idx = -1;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    if (GetCapture() == hwnd) ReleaseCapture();
                    if (idx >= 0 && idx == was && idx < static_cast<int>(keys.size())) {
                        const HardwareKey& k = keys[idx];
                        if (k.is_power_btn) {
                            self->toggle_pause();
                        } else if (msg == WM_RBUTTONUP && k.shift_keycode != 0) {
                            self->_machine->input().key_press(k.shift_keycode);
                        } else if (k.keycode != 0) {
                            self->_machine->input().key_press(k.keycode);
                        }
                    }
                    return 0;
                }
                case WM_CAPTURECHANGED:
                    if (ps->pressed_idx != -1) {
                        ps->pressed_idx = -1;
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK wnd_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        EmulatorWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<EmulatorWindow*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->_hwnd = hwnd;
        } else {
            self = reinterpret_cast<EmulatorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) return self->wnd_proc(hwnd, msg, wp, lp);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_TIMER:
                if (wp == TIMER_UI_REFRESH) on_ui_timer();
                return 0;
            case WM_ERASEBKGND: {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(reinterpret_cast<HDC>(wp), &rc, _br_shell);
                return 1;
            }
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd, &ps);
                HBRUSH br_glass = CreateSolidBrush(RGB(18, 21, 26));
                FillRect(hdc, &_glass_rc, br_glass);
                DeleteObject(br_glass);
                HBRUSH br_bdr = CreateSolidBrush(RGB(72, 80, 92));
                FrameRect(hdc, &_glass_rc, br_bdr);
                DeleteObject(br_bdr);
                paint_chin_bar(hdc, _chin_rc, _lcd_x, _lcd_w, _ui_gpb10_high, _hw_fonts);
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                HWND hctrl = reinterpret_cast<HWND>(lp);
                SetBkColor(hdc, COL_SHELL);
                if (hctrl == _lbl_status2) {
                    SetTextColor(hdc, _status_is_err ? COL_ERROR : (_status_is_flash ? COL_TEXT : COL_MUTED));
                } else if (hctrl == _lbl_brand || hctrl == _lbl_sd || hctrl == _lbl_status1) {
                    SetTextColor(hdc, COL_MUTED);
                } else {
                    SetTextColor(hdc, COL_TEXT);
                }
                return reinterpret_cast<LRESULT>(_br_shell);
            }
            case WM_DRAWITEM: {
                auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
                auto it = _btn_meta.find(static_cast<int>(dis->CtlID));
                if (it != _btn_meta.end()) {
                    bool pressed = (dis->itemState & ODS_SELECTED) != 0;
                    COLORREF bg = pressed ? COL_KEY_ACCENT : it->second.bg;
                    HBRUSH br = CreateSolidBrush(bg);
                    FillRect(dis->hDC, &dis->rcItem, br);
                    DeleteObject(br);
                    HBRUSH bdr = CreateSolidBrush(COL_BORDER);
                    FrameRect(dis->hDC, &dis->rcItem, bdr);
                    DeleteObject(bdr);

                    HFONT oldf = static_cast<HFONT>(SelectObject(dis->hDC, (dis->CtlID >= ID_KEY_BASE) ? _font_key : _font_ui));
                    SetBkMode(dis->hDC, TRANSPARENT);
                    SetTextColor(dis->hDC, COL_TEXT);
                    RECT trc = dis->rcItem;
                    if (pressed) OffsetRect(&trc, 1, 1);
                    DrawTextW(dis->hDC, it->second.label.c_str(), -1, &trc,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(dis->hDC, oldf);
                    return TRUE;
                }
                break;
            }
            case WM_KILLFOCUS:
                if (_machine && _machine->input().is_pen_held()) {
                    _machine->input().pen_up(_last_pen_x, _last_pen_y);
                }
                if (_pc_pressed_kbd_idx != -1) {
                    _pc_pressed_kbd_idx = -1;
                    InvalidateRect(_hwnd_kbd, nullptr, FALSE);
                }
                return 0;
            case WM_ACTIVATE:
                if (LOWORD(wp) == WA_INACTIVE && _pc_pressed_kbd_idx != -1) {
                    _pc_pressed_kbd_idx = -1;
                    InvalidateRect(_hwnd_kbd, nullptr, FALSE);
                }
                return 0;
            case WM_COMMAND:
                handle_command(LOWORD(wp), HIWORD(wp));
                return 0;
            case WM_CLOSE:
                KillTimer(hwnd, TIMER_UI_REFRESH);
                shutdown();
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void paste_clipboard_text() {
        if (!OpenClipboard(_hwnd)) return;
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            if (const wchar_t* ws = static_cast<const wchar_t*>(GlobalLock(h))) {
                std::string s = wide_to_utf8(ws);
                _machine->input().type_text(s);
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
    }

    void handle_command(int id, int notif) {
        if (id == ID_COMBO_PROFILE) {
            if (notif == CBN_SELCHANGE) {
                int idx = static_cast<int>(SendMessageW(_combo_profile, CB_GETCURSEL, 0, 0));
                const auto& profs = get_all_profiles();
                if (idx >= 0 && idx < static_cast<int>(profs.size())) {
                    enqueue_cmd(WorkerCmd{CmdType::ResetProfile, profs[idx].key, L""});
                }
                SetFocus(_hwnd);
            } else if (notif == CBN_CLOSEUP) {
                SetFocus(_hwnd);
            }
            return;
        }
        if (id == ID_COMBO_SPEED) {
            if (notif == CBN_SELCHANGE) {
                int idx = static_cast<int>(SendMessageW(_combo_speed, CB_GETCURSEL, 0, 0));
                if (idx >= 0 && idx <= 4) {
                    _machine->set_speed_mode(static_cast<SpeedMode>(idx));
                }
                SetFocus(_hwnd);
            } else if (notif == CBN_CLOSEUP) {
                SetFocus(_hwnd);
            }
            return;
        }

        if (id >= ID_KEY_BASE) {
            auto it = _btn_meta.find(id);
            if (it != _btn_meta.end() && it->second.keycode) {
                _machine->input().key_press(it->second.keycode);
            }
            SetFocus(_hwnd);
            return;
        }

        switch (id) {
            case ID_BTN_QUICK:
                _cancel_quick = true;
                enqueue_cmd(WorkerCmd{CmdType::QuickSetup, "", L""});
                break;
            case ID_BTN_RESET:
                _cancel_quick = true;
                enqueue_cmd(WorkerCmd{CmdType::ResetProfile, "", L""});
                break;
            case ID_BTN_PAUSE:
                toggle_pause();
                break;
            case ID_BTN_FW_DIR: {
                std::wstring picked = pick_firmware_folder_dialog(_hwnd);
                if (!picked.empty()) {
                    set_firmware_root(picked);
                    save_firmware_root_setting(picked);
                    const auto& profs = get_all_profiles();
                    int found_idx = -1;
                    for (size_t i = 0; i < profs.size(); ++i) {
                        if (profs[i].key == _ui_profile_key && profile_files_exist(profs[i])) {
                            found_idx = static_cast<int>(i);
                            break;
                        }
                    }
                    if (found_idx < 0) {
                        for (size_t i = 0; i < profs.size(); ++i) {
                            if (profile_files_exist(profs[i])) {
                                found_idx = static_cast<int>(i);
                                break;
                            }
                        }
                    }
                    if (found_idx < 0) {
                        MessageBoxW(_hwnd,
                                    L"所选文件夹中未检测到可用的固件镜像。\n\n"
                                    L"请确认包含：\n"
                                    L"• 单文件整片镜像（>= 256 MB，任意文件名），或\n"
                                    L"• 三段式镜像（ROM + DAT + tail，任意文件名/子目录）。",
                                    L"未找到固件文件", MB_ICONWARNING);
                    } else {
                        _cancel_quick = true;
                        _ui_profile_key = profs[found_idx].key;
                        SendMessageW(_combo_profile, CB_SETCURSEL, found_idx, 0);
                        enqueue_cmd(WorkerCmd{CmdType::ResetProfile, profs[found_idx].key, L""});
                    }
                }
                break;
            }
            case ID_BTN_SCALE:
                _scale = (_scale % 3) + 1;
                _btn_meta[ID_BTN_SCALE].label = L"缩放:" + std::to_wstring(_scale) + L"x";
                layout_window();
                break;
            case ID_BTN_SAVE_Q:
                enqueue_cmd(WorkerCmd{CmdType::SaveState, "", L""});
                break;
            case ID_BTN_LOAD_Q:
                enqueue_cmd(WorkerCmd{CmdType::LoadState, "", L""});
                break;
            case ID_BTN_SAVE_AS: {
                wchar_t file[MAX_PATH]{};
                std::wstring def = fs::path(default_quick_slot_path()).filename().wstring();
                wcsncpy_s(file, def.c_str(), _TRUNCATE);
                OPENFILENAMEW ofn{};
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = _hwnd;
                ofn.lpstrFilter = L"Besta Snapshot (*.bst)\0*.bst\0All Files\0*.*\0";
                ofn.lpstrFile = file;
                ofn.nMaxFile = MAX_PATH;
                std::wstring st = get_state_dir();
                ofn.lpstrInitialDir = st.c_str();
                ofn.lpstrDefExt = L"bst";
                ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
                if (GetSaveFileNameW(&ofn)) {
                    enqueue_cmd(WorkerCmd{CmdType::SaveState, "", file});
                }
                break;
            }
            case ID_BTN_LOAD_FROM: {
                wchar_t file[MAX_PATH]{};
                OPENFILENAMEW ofn{};
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = _hwnd;
                ofn.lpstrFilter = L"Besta Snapshot (*.bst)\0*.bst\0All Files\0*.*\0";
                ofn.lpstrFile = file;
                ofn.nMaxFile = MAX_PATH;
                std::wstring st = get_state_dir();
                ofn.lpstrInitialDir = st.c_str();
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
                if (GetOpenFileNameW(&ofn)) {
                    enqueue_cmd(WorkerCmd{CmdType::LoadState, "", file});
                }
                break;
            }
            case ID_BTN_MOUNT_SD: {
                BROWSEINFOW bi{};
                bi.hwndOwner = _hwnd;
                bi.lpszTitle = L"选择要挂载为虚拟 SD 卡 (A:) 的本地文件夹（只读映射，写入仅保存在内存）";
                bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
                PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
                if (pidl) {
                    wchar_t path[MAX_PATH]{};
                    if (SHGetPathFromIDListW(pidl, path)) {
                        SetWindowTextW(_lbl_sd, L"SD: 挂载中...");
                        enqueue_cmd(WorkerCmd{CmdType::MountSD, "", path});
                    }
                    CoTaskMemFree(pidl);
                }
                break;
            }
            case ID_BTN_RESET_C:
                if (MessageBoxW(_hwnd,
                                L"清除当前固件的 C: 修改副本并重启？\n（原始固件文件不会被改动）",
                                L"重置 C: 用户盘", MB_ICONQUESTION | MB_YESNO) == IDYES) {
                    enqueue_cmd(WorkerCmd{CmdType::ResetOverlay, "", L""});
                }
                break;
            case ID_BTN_SHOT:
                enqueue_cmd(WorkerCmd{CmdType::TakeScreenshot, "", L""});
                break;
            case ID_BTN_AUDIO:
                _audio_on = !_audio_on;
                _btn_meta[ID_BTN_AUDIO].label = _audio_on ? L"声音:开" : L"声音:关";
                InvalidateRect(_btn_audio, nullptr, TRUE);
                enqueue_cmd(WorkerCmd{CmdType::SetAudioEnabled, "", L"", _audio_on});
                break;
            case ID_BTN_PC_KBD:
                set_pc_kbd_enabled(!_pc_kbd_on);
                break;
        }
        SetFocus(_hwnd);
    }

    void set_pc_kbd_enabled(bool on) {
        _pc_kbd_on = on;
        ImmAssociateContext(_hwnd, on ? nullptr : _saved_himc);
        _btn_meta[ID_BTN_PC_KBD].label = on ? L"键盘:开" : L"键盘:关";
        _btn_meta[ID_BTN_PC_KBD].bg = on ? COL_KEY_HOT : COL_KEY;
        InvalidateRect(_btn_pc_kbd, nullptr, TRUE);
        if (!on && _pc_pressed_kbd_idx != -1) {
            _pc_pressed_kbd_idx = -1;
            InvalidateRect(_hwnd_kbd, nullptr, FALSE);
        }
        _flash_text = on
            ? L"电脑键盘直通已开启 (1-0/-/=对应候选项1-0/Ⅰ/Ⅱ, `或Ctrl+Space切输入法, Ctrl+V粘贴)"
            : L"电脑键盘直通已关闭";
        _flash_until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        _status_is_err = false;
        _status_is_flash = true;
        SetWindowTextW(_lbl_status2, _flash_text.c_str());
    }

    HINSTANCE _hInst = nullptr;
    HWND _hwnd = nullptr;
    static std::wstring pick_firmware_folder_dialog(HWND owner) {
        std::wstring result;
        BROWSEINFOW bi{};
        bi.hwndOwner = owner;
        bi.lpszTitle = L"选择包含好易通固件文件的文件夹（任意目录名，支持单文件整片镜像或三段 ROM/DAT/tail）";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
        if (pidl) {
            wchar_t path[MAX_PATH]{};
            if (SHGetPathFromIDListW(pidl, path)) {
                result = path;
            }
            CoTaskMemFree(pidl);
        }
        return result;
    }

    static std::wstring first_available_profile_key() {
        for (const auto& p : get_all_profiles()) {
            if (profile_files_exist(p)) return utf8_to_wide(p.key);
        }
        return L"";
    }

    HWND _hwnd_lcd = nullptr;
    HWND _hwnd_bezel_l = nullptr, _hwnd_bezel_r = nullptr, _hwnd_kbd = nullptr;
    HWND _lbl_fw = nullptr, _lbl_speed = nullptr, _lbl_brand = nullptr, _lbl_sd = nullptr;
    HWND _lbl_status1 = nullptr, _lbl_status2 = nullptr;
    HWND _combo_profile = nullptr, _combo_speed = nullptr;
    HWND _btn_quick = nullptr, _btn_reset = nullptr, _btn_pause = nullptr, _btn_fw_dir = nullptr, _btn_scale = nullptr;
    HWND _btn_save_q = nullptr, _btn_load_q = nullptr, _btn_save_as = nullptr, _btn_load_from = nullptr;
    HWND _btn_mount_sd = nullptr, _btn_reset_c = nullptr, _btn_shot = nullptr, _btn_audio = nullptr, _btn_pc_kbd = nullptr;

    HBRUSH _br_shell = nullptr, _br_panel = nullptr, _br_lcd_frame = nullptr;
    HFONT _font_ui = nullptr, _font_key = nullptr, _font_mono = nullptr;
    HardwareFonts _hw_fonts;

    RECT _glass_rc{};
    RECT _chin_rc{};
    int _lcd_x = 0;
    int _lcd_w = 0;
    int _pc_pressed_kbd_idx = -1;
    PanelState _panel_bezel_l{};
    PanelState _panel_bezel_r{};
    PanelState _panel_kbd{};
    std::vector<HardwareKey> _bezel_l_keys;
    std::vector<HardwareKey> _bezel_r_keys;
    std::vector<HardwareKey> _kbd_keys;
    std::unordered_map<int, ButtonMeta> _btn_meta;

    int _scale = 2;
    int _last_pen_x = 0;
    int _last_pen_y = 0;
    bool _audio_on = true;
    bool _pc_kbd_on = true;
    HIMC _saved_himc = nullptr;
    bool _status_is_err = false;
    bool _status_is_flash = false;
    std::wstring _sd_text;
    std::wstring _flash_text;
    std::chrono::steady_clock::time_point _flash_until{};

    std::unique_ptr<BestaMachine> _machine;
    std::vector<uint32_t> _frame_bgra;
    std::vector<uint32_t> _worker_bgra;
    uint64_t _drawn_seq = 0;
    uint64_t _worker_published_seq = 0;
    std::string _ui_profile_key;
    bool _ui_gpb10_high = false;

    std::mutex _snap_mu;
    UiSnapshot _published_snap;

    std::atomic<bool> _closing{false};
    std::atomic<bool> _paused{false};
    std::atomic<bool> _cancel_quick{false};

    std::mutex _cmd_mu;
    std::deque<WorkerCmd> _cmd_q;
    std::mutex _ui_mu;
    std::deque<UiNotice> _ui_q;
    std::thread _worker;

    uint64_t _last_insns = 0;
    uint64_t _fps_frames = 0;
    std::chrono::steady_clock::time_point _last_mips_time{};
    double _mips = 0.0;
    double _fps = 0.0;
};

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    timeBeginPeriod(1);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    std::string profile = "ba707_512m";
    bool profile_explicit = false;
    int scale = 2;
    SpeedMode speed = SpeedMode::Speed_Max;
    std::wstring sd_dir;
    std::wstring fw_dir;
    bool auto_setup = false;
    bool audio_on = true;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--profile" && i + 1 < argc) {
            profile = wide_to_utf8(argv[++i]);
            profile_explicit = true;
        } else if (a == L"--scale" && i + 1 < argc) {
            scale = _wtoi(argv[++i]);
        } else if (a == L"--speed" && i + 1 < argc) {
            std::wstring s = argv[++i];
            if (s == L"0.5x") speed = SpeedMode::Speed_0_5x;
            else if (s == L"1x") speed = SpeedMode::Speed_1x;
            else if (s == L"2x") speed = SpeedMode::Speed_2x;
            else if (s == L"4x") speed = SpeedMode::Speed_4x;
            else speed = SpeedMode::Speed_Max;
        } else if (a == L"--sd-dir" && i + 1 < argc) {
            sd_dir = argv[++i];
        } else if (a == L"--firmware-dir" && i + 1 < argc) {
            fw_dir = argv[++i];
        } else if (a == L"--auto-setup") {
            auto_setup = true;
        } else if (a == L"--no-audio") {
            audio_on = false;
        }
    }
    if (argv) LocalFree(argv);

    if (!fw_dir.empty()) {
        set_firmware_root(fw_dir);
    }

    const FirmwareProfile* chosen = find_profile(profile);
    if (!chosen) {
        std::wstring msg = L"未知固件配置: " + utf8_to_wide(profile) +
                           L"\n可选值: ba707_512m, ba709_512m, ba709_1024m";
        MessageBoxW(nullptr, msg.c_str(), L"Besta 模拟器参数错误", MB_ICONERROR);
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    if (!profile_files_exist(*chosen) && !profile_explicit) {
        for (const auto& p : get_all_profiles()) {
            if (profile_files_exist(p)) {
                chosen = &p;
                profile = p.key;
                break;
            }
        }
    }

    if (!profile_files_exist(*chosen)) {
        std::wstring prompt =
            L"未在默认目录找到可用的真机固件文件：\n" + get_firmware_root() + L"\n\n"
            L"是否现在手动选择固件文件夹？\n"
            L"（支持任意目录名和文件名，兼容单文件整片镜像或三段 ROM/DAT/tail）";
        if (MessageBoxW(nullptr, prompt.c_str(), L"选择固件文件夹", MB_YESNO | MB_ICONINFORMATION) == IDYES) {
            BROWSEINFOW bi{};
            bi.hwndOwner = nullptr;
            bi.lpszTitle = L"选择包含好易通固件文件的文件夹（任意目录名，支持单文件整片镜像或三段 ROM/DAT/tail）";
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
            if (pidl) {
                wchar_t path[MAX_PATH]{};
                if (SHGetPathFromIDListW(pidl, path)) {
                    set_firmware_root(path);
                    save_firmware_root_setting(path);
                    chosen = find_profile(profile);
                    if (!chosen || !profile_files_exist(*chosen)) {
                        for (const auto& p : get_all_profiles()) {
                            if (profile_files_exist(p)) {
                                chosen = &p;
                                profile = p.key;
                                break;
                            }
                        }
                    }
                }
                CoTaskMemFree(pidl);
            }
        }
    }

    if (!chosen || !profile_files_exist(*chosen)) {
        std::wstring msg =
            L"未找到可用的真机固件文件。\n\n"
            L"当前目录:\n" + get_firmware_root() + L"\n\n"
            L"请放入：\n"
            L"• 单文件整片镜像（>= 256 MB，任意文件名），或\n"
            L"• 三段式镜像（ROM + DAT + tail，任意文件名/子目录）。\n\n"
            L"也可以通过启动参数 --firmware-dir <路径> 或环境变量 BESTA_FIRMWARE_DIR 指定。";
        MessageBoxW(nullptr, msg.c_str(), L"缺少固件文件", MB_ICONWARNING);
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    try {
        EmulatorWindow win;
        if (!win.init(hInst, profile, scale, speed, sd_dir, auto_setup, audio_on)) {
            MessageBoxW(nullptr, L"创建模拟器窗口失败", L"Besta 模拟器错误", MB_ICONERROR);
            CoUninitialize();
            timeEndPeriod(1);
            return 1;
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (win.pre_translate_message(msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    } catch (const std::exception& ex) {
        std::wstring werr = utf8_to_wide(ex.what());
        MessageBoxW(nullptr, werr.c_str(), L"Besta 模拟器初始化失败", MB_ICONERROR);
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    CoUninitialize();
    timeEndPeriod(1);
    return 0;
}
