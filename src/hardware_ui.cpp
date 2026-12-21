#include "hardware_ui.h"
#include "input.h"

#include <algorithm>
#include <cmath>

namespace {

static HFONT make_font(int height, int weight, const wchar_t* face, bool italic = false) {
    return CreateFontW(-height, 0, 0, 0, weight, italic ? TRUE : FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

static void draw_round_rect_filled(HDC hdc, const RECT& r, int radius, COLORREF fill, COLORREF border, int pen_w = 1) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, pen_w, border);
    HGDIOBJ ob = SelectObject(hdc, br);
    HGDIOBJ op = SelectObject(hdc, pen);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

static void fill_solid(HDC hdc, const RECT& r, COLORREF col) {
    HBRUSH br = CreateSolidBrush(col);
    FillRect(hdc, &r, br);
    DeleteObject(br);
}

static void draw_line(HDC hdc, int x1, int y1, int x2, int y2, COLORREF col, int w = 1) {
    HPEN pen = CreatePen(PS_SOLID, w, col);
    HGDIOBJ op = SelectObject(hdc, pen);
    MoveToEx(hdc, x1, y1, nullptr);
    LineTo(hdc, x2, y2);
    SelectObject(hdc, op);
    DeleteObject(pen);
}

static void draw_bezel_glyph(HDC hdc, BezelGlyph g, int cx, int cy, int rad, COLORREF fg, COLORREF bg) {
    if (g == BezelGlyph::None) return;

    // Circular translucent badge for most bezel icons
    if (g != BezelGlyph::ArrowUp && g != BezelGlyph::ArrowDown &&
        g != BezelGlyph::PageUp && g != BezelGlyph::PageDown && g != BezelGlyph::Enter) {
        HBRUSH br = CreateSolidBrush(bg);
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(115, 122, 134));
        HGDIOBJ ob = SelectObject(hdc, br);
        HGDIOBJ op = SelectObject(hdc, pen);
        Ellipse(hdc, cx - rad, cy - rad, cx + rad, cy + rad);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(br);
        DeleteObject(pen);
    }

    HPEN pen = CreatePen(PS_SOLID, 2, fg);
    HBRUSH br_fg = CreateSolidBrush(fg);
    HBRUSH br_null = static_cast<HBRUSH>(GetStockObject(NULL_BRUSH));
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, br_null);

    int s = std::max(5, (rad * 6) / 10);
    switch (g) {
        case BezelGlyph::Music: {
            // Beamed eighth note
            SelectObject(hdc, br_fg);
            Ellipse(hdc, cx - s, cy + s / 4, cx - s / 4, cy + s - 1);
            Ellipse(hdc, cx + s / 6, cy + 1, cx + s, cy + s - 2);
            MoveToEx(hdc, cx - s / 3, cy + s / 2, nullptr);
            LineTo(hdc, cx - s / 3, cy - s + 1);
            LineTo(hdc, cx + s - 1, cy - s - 1);
            LineTo(hdc, cx + s - 1, cy + s / 3);
            break;
        }
        case BezelGlyph::Video: {
            // Clapperboard / film frame
            Rectangle(hdc, cx - s, cy - s + 2, cx + s, cy + s - 1);
            draw_line(hdc, cx - s, cy - s / 3, cx + s, cy - s / 3, fg, 1);
            draw_line(hdc, cx - s / 2, cy - s + 2, cx - s / 4, cy - s / 3, fg, 1);
            draw_line(hdc, cx + s / 4, cy - s + 2, cx + s / 2, cy - s / 3, fg, 1);
            break;
        }
        case BezelGlyph::Mic: {
            // Handheld microphone angled
            Ellipse(hdc, cx - s / 2, cy - s + 1, cx + s / 2, cy + 1);
            MoveToEx(hdc, cx, cy + 1, nullptr);
            LineTo(hdc, cx + s / 2, cy + s);
            MoveToEx(hdc, cx - s / 2, cy - s / 3, nullptr);
            LineTo(hdc, cx + s / 2, cy - s / 3);
            break;
        }
        case BezelGlyph::Search: {
            // Magnifying glass
            int mr = std::max(3, s - 2);
            Ellipse(hdc, cx - s, cy - s, cx - s + mr * 2, cy - s + mr * 2);
            MoveToEx(hdc, cx - s + mr * 2 - 2, cy - s + mr * 2 - 2, nullptr);
            LineTo(hdc, cx + s, cy + s);
            break;
        }
        case BezelGlyph::Edit: {
            // Notepad + pencil
            Rectangle(hdc, cx - s, cy - s + 1, cx + s / 2, cy + s);
            draw_line(hdc, cx - s + 3, cy - s / 3, cx + s / 4, cy - s / 3, fg, 1);
            draw_line(hdc, cx - s + 3, cy + 1, cx + s / 4, cy + 1, fg, 1);
            draw_line(hdc, cx + s, cy - s / 2, cx, cy + s / 2, fg, 2);
            break;
        }
        case BezelGlyph::Volume: {
            // Speaker + sound arcs
            POINT poly[4] = {{cx - s, cy - 2}, {cx - 2, cy - 2}, {cx + 3, cy - s + 1}, {cx + 3, cy + s - 1}};
            POINT poly2[6] = {{cx - s, cy - 3}, {cx - 3, cy - 3}, {cx + 2, cy - s + 1},
                              {cx + 2, cy + s - 1}, {cx - 3, cy + 3}, {cx - s, cy + 3}};
            (void)poly;
            SelectObject(hdc, br_fg);
            Polygon(hdc, poly2, 6);
            SelectObject(hdc, br_null);
            Arc(hdc, cx + 1, cy - s / 2 - 1, cx + s + 1, cy + s / 2 + 1,
                cx + 4, cy + s / 2 + 1, cx + 4, cy - s / 2 - 1);
            break;
        }
        case BezelGlyph::Contrast: {
            // Half-filled contrast circle + +/-
            Ellipse(hdc, cx - s, cy - s + 2, cx + s - 4, cy + s - 2);
            SelectObject(hdc, br_fg);
            Pie(hdc, cx - s, cy - s + 2, cx + s - 4, cy + s - 2,
                cx - 2, cy - s + 2, cx - 2, cy + s - 2);
            draw_line(hdc, cx + 2, cy - 2, cx + s + 2, cy - 2, fg, 1);
            draw_line(hdc, cx + s / 2 + 2, cy - 4, cx + s / 2 + 2, cy + 1, fg, 1);
            draw_line(hdc, cx + 2, cy + 4, cx + s + 2, cy + 4, fg, 1);
            break;
        }
        case BezelGlyph::Battery: {
            // Angled battery outline + level bars
            Rectangle(hdc, cx - s, cy - s / 2 - 1, cx + s - 2, cy + s / 2 + 1);
            fill_solid(hdc, RECT{cx + s - 2, cy - 2, cx + s + 1, cy + 3}, fg);
            fill_solid(hdc, RECT{cx - s + 2, cy - s / 2 + 1, cx - 2, cy + s / 2}, fg);
            fill_solid(hdc, RECT{cx, cy - s / 2 + 1, cx + s - 4, cy + s / 2}, fg);
            break;
        }
        case BezelGlyph::DictEC:
        case BezelGlyph::DictCE:
        case BezelGlyph::DictOxford:
        case BezelGlyph::DictBestEC: {
            // Slanted book icon + tiny tag
            POINT bk[4] = {{cx - s, cy + 1}, {cx, cy - s + 2}, {cx + s, cy - 1}, {cx, cy + s - 1}};
            Polygon(hdc, bk, 4);
            draw_line(hdc, cx - s + 2, cy + 4, cx, cy + s + 2, fg, 1);
            draw_line(hdc, cx, cy + s + 2, cx + s - 1, cy + 2, fg, 1);
            break;
        }
        case BezelGlyph::Escape: {
            // Return/Exit U-turn arrow
            Arc(hdc, cx - 2, cy - s / 2, cx + s, cy + s / 2 + 1,
                cx + 4, cy + s / 2 + 1, cx + 4, cy - s / 2);
            MoveToEx(hdc, cx + 4, cy - s / 2, nullptr);
            LineTo(hdc, cx - s, cy - s / 2);
            LineTo(hdc, cx - s + 4, cy - s / 2 - 3);
            MoveToEx(hdc, cx - s, cy - s / 2, nullptr);
            LineTo(hdc, cx - s + 4, cy - s / 2 + 3);
            break;
        }
        case BezelGlyph::ArrowUp: {
            POINT tri[3] = {{cx, cy - 5}, {cx - 5, cy + 4}, {cx + 5, cy + 4}};
            SelectObject(hdc, br_fg);
            Polygon(hdc, tri, 3);
            break;
        }
        case BezelGlyph::ArrowDown: {
            POINT tri[3] = {{cx, cy + 5}, {cx - 5, cy - 4}, {cx + 5, cy - 4}};
            SelectObject(hdc, br_fg);
            Polygon(hdc, tri, 3);
            break;
        }
        case BezelGlyph::PageUp: {
            MoveToEx(hdc, cx - 5, cy, nullptr);
            LineTo(hdc, cx, cy - 5);
            LineTo(hdc, cx + 5, cy);
            MoveToEx(hdc, cx - 5, cy + 5, nullptr);
            LineTo(hdc, cx, cy);
            LineTo(hdc, cx + 5, cy + 5);
            break;
        }
        case BezelGlyph::PageDown: {
            MoveToEx(hdc, cx - 5, cy - 5, nullptr);
            LineTo(hdc, cx, cy);
            LineTo(hdc, cx + 5, cy - 5);
            MoveToEx(hdc, cx - 5, cy, nullptr);
            LineTo(hdc, cx, cy + 5);
            LineTo(hdc, cx + 5, cy);
            break;
        }
        case BezelGlyph::Enter: {
            // Bent return arrow
            MoveToEx(hdc, cx + 7, cy - 5, nullptr);
            LineTo(hdc, cx + 7, cy + 3);
            LineTo(hdc, cx - 7, cy + 3);
            LineTo(hdc, cx - 3, cy - 1);
            MoveToEx(hdc, cx - 7, cy + 3, nullptr);
            LineTo(hdc, cx - 3, cy + 7);
            break;
        }
        case BezelGlyph::None:
            break;
    }

    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(pen);
    DeleteObject(br_fg);
}

}  // namespace

void HardwareFonts::create(int scale) {
    destroy();
    int s = std::clamp(scale, 1, 3);
    int bz = (s == 1) ? 11 : (s == 2 ? 14 : 16);
    bezel_lbl   = make_font(bz, FW_SEMIBOLD, L"Microsoft YaHei UI");
    bezel_small = make_font(std::max(10, bz - 2), FW_NORMAL, L"Microsoft YaHei UI");
    key_main    = make_font((s == 1) ? 15 : 17, FW_BOLD, L"Microsoft YaHei UI");
    key_med     = make_font((s == 1) ? 11 : 13, FW_BOLD, L"Microsoft YaHei UI");
    key_sub     = make_font(10, FW_NORMAL, L"Microsoft YaHei UI");
    key_legend  = make_font(11, FW_SEMIBOLD, L"Microsoft YaHei UI");
    brand_big   = make_font(17, FW_BOLD, L"Microsoft YaHei UI", true);
    brand_small = make_font(10, FW_BOLD, L"Arial");
    chin_lbl    = make_font((s == 1) ? 12 : 14, FW_BOLD, L"Microsoft YaHei UI");
}

void HardwareFonts::destroy() {
    auto del = [](HFONT& f) {
        if (f) {
            DeleteObject(f);
            f = nullptr;
        }
    };
    del(bezel_lbl);
    del(bezel_small);
    del(key_main);
    del(key_med);
    del(key_sub);
    del(key_legend);
    del(brand_big);
    del(brand_small);
    del(chin_lbl);
}

std::vector<HardwareKey> build_left_bezel_keys(int w, int h) {
    struct Spec {
        const wchar_t* lbl;
        uint32_t code;
        BezelGlyph glyph;
    };
    static const Spec kLeft[8] = {
        {L"MP3",      bkey::KEY_APP_MP3_PLAYER,   BezelGlyph::Music},
        {L"影音",     bkey::KEY_APP_VIDEO_PLAYER, BezelGlyph::Video},
        {L"录音",     bkey::KEY_APP_REC,          BezelGlyph::Mic},
        {L"检索",     bkey::KEY_SEARCH,           BezelGlyph::Search},
        {L"编辑",     bkey::KEY_EDIT,             BezelGlyph::Edit},
        {L"声音",     bkey::KEY_VOL,              BezelGlyph::Volume},
        {L"明暗\n对比", bkey::KEY_CONTRAST,       BezelGlyph::Contrast},
        {L"电池",     bkey::KEY_BATTERY,          BezelGlyph::Battery},
    };

    std::vector<HardwareKey> out;
    out.reserve(8);
    for (int i = 0; i < 8; ++i) {
        int y0 = (i * h) / 8;
        int y1 = ((i + 1) * h) / 8;
        HardwareKey k;
        k.rect = RECT{0, y0, w, y1};
        k.label = kLeft[i].lbl;
        k.keycode = kLeft[i].code;
        k.style = KeyVisualStyle::BezelIcon;
        k.shape = KeyShape::BezelCell;
        k.glyph = kLeft[i].glyph;
        out.push_back(std::move(k));
    }
    return out;
}

std::vector<HardwareKey> build_right_bezel_keys(int w, int h) {
    std::vector<HardwareKey> out;
    out.reserve(10);

    struct RowSpec {
        const wchar_t* lbl;
        uint32_t code;
        BezelGlyph glyph;
    };
    static const RowSpec kTop5[5] = {
        {L"英翻中", bkey::KEY_APP_TRANSLATOR_EN_ZH, BezelGlyph::DictEC},
        {L"中翻英", bkey::KEY_APP_TRANSLATOR_ZH_EN, BezelGlyph::DictCE},
        {L"牛津",   bkey::KEY_APP_DICT_EN_OXFORD,   BezelGlyph::DictOxford},
        {L"英汉",   bkey::KEY_APP_DICT_EN_ZH_BESTA, BezelGlyph::DictBestEC},
        {L"跳出",   bkey::KEY_ESC,                  BezelGlyph::Escape},
    };

    for (int i = 0; i < 5; ++i) {
        int y0 = (i * h) / 8;
        int y1 = ((i + 1) * h) / 8;
        HardwareKey k;
        k.rect = RECT{0, y0, w, y1};
        k.label = kTop5[i].lbl;
        k.keycode = kTop5[i].code;
        k.style = KeyVisualStyle::BezelIcon;
        k.shape = KeyShape::BezelCell;
        k.glyph = kTop5[i].glyph;
        out.push_back(std::move(k));
    }

    int mid_x = w / 2;
    // Row 5: Up / Down
    {
        int y0 = (5 * h) / 8;
        int y1 = (6 * h) / 8;
        HardwareKey up;
        up.rect = RECT{0, y0, mid_x, y1};
        up.keycode = bkey::KEY_UP;
        up.style = KeyVisualStyle::BezelIcon;
        up.shape = KeyShape::BezelCell;
        up.glyph = BezelGlyph::ArrowUp;
        out.push_back(std::move(up));

        HardwareKey dn;
        dn.rect = RECT{mid_x, y0, w, y1};
        dn.keycode = bkey::KEY_DOWN;
        dn.style = KeyVisualStyle::BezelIcon;
        dn.shape = KeyShape::BezelCell;
        dn.glyph = BezelGlyph::ArrowDown;
        out.push_back(std::move(dn));
    }

    // Row 6: PgUp / PgDn (right-click sends Shift+PgUp/PgDn Home/End!)
    {
        int y0 = (6 * h) / 8;
        int y1 = (7 * h) / 8;
        HardwareKey pu;
        pu.rect = RECT{0, y0, mid_x, y1};
        pu.label = L"上页";
        pu.keycode = bkey::KEY_PGUP;
        pu.shift_keycode = bkey::KEY_SHIFT_PGUP;
        pu.style = KeyVisualStyle::BezelIcon;
        pu.shape = KeyShape::BezelCell;
        pu.glyph = BezelGlyph::PageUp;
        out.push_back(std::move(pu));

        HardwareKey pd;
        pd.rect = RECT{mid_x, y0, w, y1};
        pd.label = L"下页";
        pd.keycode = bkey::KEY_PGDN;
        pd.shift_keycode = bkey::KEY_SHIFT_PGDN;
        pd.style = KeyVisualStyle::BezelIcon;
        pd.shape = KeyShape::BezelCell;
        pd.glyph = BezelGlyph::PageDown;
        out.push_back(std::move(pd));
    }

    // Row 7: Enter
    {
        int y0 = (7 * h) / 8;
        HardwareKey ent;
        ent.rect = RECT{0, y0, w, h};
        ent.label = L"输入";
        ent.keycode = bkey::KEY_ENTER;
        ent.style = KeyVisualStyle::BezelIcon;
        ent.shape = KeyShape::BezelCell;
        ent.glyph = BezelGlyph::Enter;
        out.push_back(std::move(ent));
    }

    return out;
}

std::vector<HardwareKey> build_keyboard_deck_keys(int w, int h) {
    std::vector<HardwareKey> out;
    out.reserve(68);

    const int pad_x = 16;
    const int pad_top = 8;
    const int pad_bot = 10;
    const int inner_w = w - 2 * pad_x;

    // Vertical band layout tuned to fit comfortably around ~260px height
    // Strip 0 (top): brand left + 4 pill hotkeys right
    // Row 1: ON/OFF + F1..F5
    // Row 2: 1..0, I功能, II字体 (12 cols)
    // Row 3: Q..P (10 cols)
    // Row 4: A..L, TAB (10 cols)
    // Row 5: Z..M (7 cols) + nav right
    // Row 6: ESC SAVE 检索 SHIFT SPACE ENTER (under 7 cols) + nav right
    const int strip_y = pad_top + 10;
    const int strip_h = 20;
    const int r1_y = strip_y + strip_h + 7;
    const int r1_h = 19;

    const int grid_top = r1_y + r1_h + 15;
    const int avail_h = h - pad_bot - grid_top;
    const int row_gap = 12;  // room for above-key shift/calc legends
    const int key_h = std::max(24, (avail_h - row_gap * 4) / 5);

    auto row_y = [&](int idx) { return grid_top + idx * (key_h + row_gap); };

    // Top-right 4 pill hotkeys (x spans right ~43% of inner_w)
    {
        struct TopPill {
            const wchar_t* lbl;
            const wchar_t* above;
            uint32_t code;
            uint32_t shift_code;
        };
        static const TopPill kPills[4] = {
            {L"目录", L"",     bkey::KEY_HOME,     0},
            {L"英文", L"中文", bkey::KEY_LANG_ENG, bkey::KEY_LANG_CHN},
            {L"跟读", L"复读", bkey::KEY_COMPARE,  bkey::KEY_REPEAT},
            {L"音节", L"声音", bkey::KEY_SYLLABLE, bkey::KEY_VOL},
        };
        int start_x = pad_x + (inner_w * 56) / 100;
        int span_w = pad_x + inner_w - start_x;
        int gap = 6;
        int pw = (span_w - gap * 3) / 4;
        for (int i = 0; i < 4; ++i) {
            int kx = start_x + i * (pw + gap);
            HardwareKey k;
            k.rect = RECT{kx, strip_y, kx + pw, strip_y + strip_h};
            k.label = kPills[i].lbl;
            k.shift_above = kPills[i].above;
            k.keycode = kPills[i].code;
            k.shift_keycode = kPills[i].shift_code;
            k.style = KeyVisualStyle::DarkCap;
            k.shape = KeyShape::Pill;
            out.push_back(std::move(k));
        }
    }

    // Row 1: ON/OFF + F1..F5 aligned across right ~68%
    {
        int start_x = pad_x + (inner_w * 31) / 100;
        int span_w = pad_x + inner_w - start_x;
        int gap = 8;
        int fw = (span_w - gap * 5) / 6;
        const wchar_t* flbl[5] = {L"F1", L"F2", L"F3", L"F4", L"F5"};
        uint32_t fcode[5] = {bkey::KEY_F1, bkey::KEY_F2, bkey::KEY_F3, bkey::KEY_F4, bkey::KEY_F5};

        HardwareKey pwr;
        pwr.rect = RECT{start_x, r1_y, start_x + fw, r1_y + r1_h};
        pwr.label = L"ON/OFF";
        pwr.is_power_btn = true;
        pwr.keycode = bkey::KEY_POWER;
        pwr.style = KeyVisualStyle::PowerCap;
        pwr.shape = KeyShape::Pill;
        out.push_back(std::move(pwr));

        for (int i = 0; i < 5; ++i) {
            int kx = start_x + (i + 1) * (fw + gap);
            HardwareKey f;
            f.rect = RECT{kx, r1_y, (i == 4) ? (pad_x + inner_w) : (kx + fw), r1_y + r1_h};
            f.label = flbl[i];
            f.keycode = fcode[i];
            f.style = KeyVisualStyle::LightCap;
            f.shape = KeyShape::RoundRect;
            out.push_back(std::move(f));
        }
    }

    // Row 2: 12 equal-width number + function keys
    {
        struct NumKey {
            const wchar_t* lbl;
            const wchar_t* sub;
            const wchar_t* above;
            uint32_t code;
            uint32_t scode;
        };
        static const NumKey kNums[12] = {
            {L"1", L"ˉ",  L"!", '1', '!'},
            {L"2", L"ˊ",  L"@", '2', '@'},
            {L"3", L"ˇ",  L"#", '3', '#'},
            {L"4", L"ˋ",  L"$", '4', '$'},
            {L"5", L"",   L"%", '5', '%'},
            {L"6", L"",   L"?", '6', '?'},
            {L"7", L"",   L",", '7', ','},
            {L"8", L"",   L"*", '8', '*'},
            {L"9", L"",   L"(", '9', '('},
            {L"0", L"",   L")", '0', ')'},
            {L"Ⅰ", L"功能", L"-", bkey::KEY_MENU, '-'},
            {L"Ⅱ", L"字体", L".", bkey::KEY_FONT, '.'},
        };
        int gap = 6;
        int kw = (inner_w - gap * 11) / 12;
        int y = row_y(0);
        for (int i = 0; i < 12; ++i) {
            int kx = pad_x + i * (kw + gap);
            int rx = (i == 11) ? (pad_x + inner_w) : (kx + kw);
            HardwareKey k;
            k.rect = RECT{kx, y, rx, y + key_h};
            k.label = kNums[i].lbl;
            k.sub_label = kNums[i].sub;
            k.shift_above = kNums[i].above;
            k.keycode = kNums[i].code;
            k.shift_keycode = kNums[i].scode;
            k.style = KeyVisualStyle::DarkCap;
            k.shape = KeyShape::RoundRect;
            out.push_back(std::move(k));
        }
    }

    // 10-column alpha grid helper
    const int alpha_gap = 7;
    const int col10_w = (inner_w - alpha_gap * 9) / 10;
    auto col10_x = [&](int c) { return pad_x + c * (col10_w + alpha_gap); };
    auto col10_r = [&](int c) { return (c == 9) ? (pad_x + inner_w) : (col10_x(c) + col10_w); };

    // Row 3: Q..P
    {
        struct AlphaSpec { const wchar_t* lbl; const wchar_t* sub; const wchar_t* above; uint32_t code; uint32_t scode; };
        static const AlphaSpec kRowQ[10] = {
            {L"Q", L"", L"1/X",   'Q', 0},
            {L"W", L"", L"eˣ",    'W', 0},
            {L"E", L"", L"X²",    'E', 0},
            {L"R", L"", L"Xʸ",    'R', 0},
            {L"T", L"", L"0!!!",  'T', 0},
            {L"Y", L"", L"÷ and", 'Y', 0},
            {L"U", L"", L"× or",  'U', 0},
            {L"I", L"", L"- not", 'I', 0},
            {L"O", L"", L"+ xor", 'O', 0},
            {L"P", L"", L"+/-",   'P', 0},
        };
        int y = row_y(1);
        for (int i = 0; i < 10; ++i) {
            HardwareKey k;
            k.rect = RECT{col10_x(i), y, col10_r(i), y + key_h};
            k.label = kRowQ[i].lbl;
            k.shift_above = kRowQ[i].above;
            k.keycode = kRowQ[i].code;
            k.style = KeyVisualStyle::DarkCap;
            k.shape = KeyShape::RoundRect;
            out.push_back(std::move(k));
        }
    }

    // Row 4: A..L + TAB
    {
        struct AlphaSpec { const wchar_t* lbl; const wchar_t* above; uint32_t code; uint32_t scode; };
        static const AlphaSpec kRowA[10] = {
            {L"A",   L"Log",  'A', 0},
            {L"S",   L"Ln",   'S', 0},
            {L"D",   L"√",    'D', 0},
            {L"F",   L"∛",    'F', 0},
            {L"G",   L"10ˣ",  'G', 0},
            {L"H",   L"MC",   'H', 0},
            {L"J",   L"MR",   'J', 0},
            {L"K",   L"M-",   'K', 0},
            {L"L",   L"M+",   'L', 0},
            {L"TAB", L"简/繁", bkey::KEY_TAB, bkey::KEY_TOGGLE_SC_TC},
        };
        int y = row_y(2);
        for (int i = 0; i < 10; ++i) {
            HardwareKey k;
            k.rect = RECT{col10_x(i), y, col10_r(i), y + key_h};
            k.label = kRowA[i].lbl;
            k.shift_above = kRowA[i].above;
            k.keycode = kRowA[i].code;
            k.shift_keycode = kRowA[i].scode;
            k.style = KeyVisualStyle::DarkCap;
            k.shape = KeyShape::RoundRect;
            out.push_back(std::move(k));
        }
    }

    // Row 5: Z..M (left 7 cols)
    {
        struct AlphaSpec { const wchar_t* lbl; const wchar_t* above; uint32_t code; };
        static const AlphaSpec kRowZ[7] = {
            {L"Z", L"Mode", 'Z'},
            {L"X", L"Δ",    'X'},
            {L"C", L"exp",  'C'},
            {L"V", L"π",    'V'},
            {L"B", L"X!",   'B'},
            {L"N", L"CE/C", 'N'},
            {L"M", L"AC",   'M'},
        };
        int y = row_y(3);
        for (int i = 0; i < 7; ++i) {
            HardwareKey k;
            k.rect = RECT{col10_x(i), y, col10_r(i), y + key_h};
            k.label = kRowZ[i].lbl;
            k.shift_above = kRowZ[i].above;
            k.keycode = kRowZ[i].code;
            k.style = KeyVisualStyle::DarkCap;
            k.shape = KeyShape::RoundRect;
            out.push_back(std::move(k));
        }
    }

    // Row 6: ESC SAVE 检索 SHIFT SPACE ENTER (under left 7 cols: pad_x .. col10_r(6))
    {
        int left_end = col10_r(6);
        int left_w = left_end - pad_x;
        int gap = 6;
        struct BotSpec {
            const wchar_t* lbl;
            const wchar_t* above;
            uint32_t code;
            uint32_t scode;
            int weight;
            bool red;
            KeyShape shape;
        };
        static const BotSpec kBot[6] = {
            {L"ESC",    L"",      bkey::KEY_ESC,    0,                10, true,  KeyShape::RoundRect},
            {L"SAVE",   L"HELP",  bkey::KEY_SAVE,   bkey::KEY_HELP,   11, false, KeyShape::RoundRect},
            {L"检索",   L"符号",  bkey::KEY_SEARCH, bkey::KEY_SYMBOL, 11, false, KeyShape::RoundRect},
            {L"SHIFT",  L"CAPS",  bkey::KEY_SHIFT,  bkey::KEY_CAPS,   12, false, KeyShape::RoundRect},
            {L"SPACE",  L"输入法", bkey::KEY_SPACE,  bkey::KEY_IME,    10, false, KeyShape::Pill},
            {L"ENTER ↵", L"",     bkey::KEY_ENTER,  0,                22, false, KeyShape::EnterChamfer},
        };
        int total_wt = 76;
        int net_w = left_w - gap * 5;
        int kx = pad_x;
        int y = row_y(4);
        for (int i = 0; i < 6; ++i) {
            int kw = (i == 5) ? (left_end - kx) : (net_w * kBot[i].weight) / total_wt;
            HardwareKey k;
            k.rect = RECT{kx, y, kx + kw, y + key_h};
            k.label = kBot[i].lbl;
            k.shift_above = kBot[i].above;
            k.keycode = kBot[i].code;
            k.shift_keycode = kBot[i].scode;
            k.red_text = kBot[i].red;
            k.style = KeyVisualStyle::LightCap;
            k.shape = kBot[i].shape;
            out.push_back(std::move(k));
            kx += kw + gap;
        }
    }

    // Right Navigation Cluster (cols 7..9 across Row 5 + Row 6 height)
    {
        int nav_x0 = col10_x(7) + 4;
        int nav_x1 = col10_r(9);
        int nav_y0 = row_y(3) - 2;
        int nav_y1 = row_y(4) + key_h + 2;
        int nav_h = nav_y1 - nav_y0;

        // Reserve rightmost column for vertical PgUp / PgDn pair
        int pg_w = std::max(34, col10_w - 14);
        int pg_x0 = nav_x1 - pg_w;
        int dpad_w = pg_x0 - nav_x0 - 12;
        int dpad_cx = nav_x0 + dpad_w / 2;
        int dpad_cy = nav_y0 + nav_h / 2;

        int btn_w = std::min(44, dpad_w / 3);
        int btn_h = std::min(24, (nav_h - 6) / 3);
        int spread_x = btn_w + 4;
        int spread_y = btn_h + 3;

        // Up
        HardwareKey up;
        up.rect = RECT{dpad_cx - btn_w / 2, dpad_cy - spread_y - btn_h / 2,
                       dpad_cx + btn_w / 2, dpad_cy - spread_y + btn_h / 2};
        up.label = L"▲";
        up.keycode = bkey::KEY_UP;
        up.style = KeyVisualStyle::LightCap;
        up.shape = KeyShape::DpadUp;
        out.push_back(std::move(up));

        // Down
        HardwareKey dn;
        dn.rect = RECT{dpad_cx - btn_w / 2, dpad_cy + spread_y - btn_h / 2,
                       dpad_cx + btn_w / 2, dpad_cy + spread_y + btn_h / 2};
        dn.label = L"▼";
        dn.keycode = bkey::KEY_DOWN;
        dn.style = KeyVisualStyle::LightCap;
        dn.shape = KeyShape::DpadDown;
        out.push_back(std::move(dn));

        // Left / DEL
        HardwareKey lf;
        lf.rect = RECT{dpad_cx - spread_x - btn_w / 2, dpad_cy - btn_h / 2 - 2,
                       dpad_cx - spread_x + btn_w / 2, dpad_cy + btn_h / 2 + 2};
        lf.label = L"◀";
        lf.sub_label = L"DEL";
        lf.keycode = bkey::KEY_LEFT;
        lf.shift_keycode = bkey::KEY_DEL;
        lf.style = KeyVisualStyle::LightCap;
        lf.shape = KeyShape::DpadLeft;
        out.push_back(std::move(lf));

        // Right / INS
        HardwareKey rt;
        rt.rect = RECT{dpad_cx + spread_x - btn_w / 2, dpad_cy - btn_h / 2 - 2,
                       dpad_cx + spread_x + btn_w / 2, dpad_cy + btn_h / 2 + 2};
        rt.label = L"▶";
        rt.sub_label = L"INS";
        rt.keycode = bkey::KEY_RIGHT;
        rt.shift_keycode = bkey::KEY_INS;
        rt.style = KeyVisualStyle::LightCap;
        rt.shape = KeyShape::DpadRight;
        out.push_back(std::move(rt));

        // Far-right PgUp / PgDn
        int pg_gap = 8;
        int pg_h = (nav_h - pg_gap - 6) / 2;
        HardwareKey pu;
        pu.rect = RECT{pg_x0, nav_y0 + 3, nav_x1, nav_y0 + 3 + pg_h};
        pu.label = L"▲";
        pu.keycode = bkey::KEY_PGUP;
        pu.shift_keycode = bkey::KEY_SHIFT_PGUP;
        pu.style = KeyVisualStyle::LightCap;
        pu.shape = KeyShape::RoundRect;
        out.push_back(std::move(pu));

        HardwareKey pd;
        pd.rect = RECT{pg_x0, nav_y1 - 3 - pg_h, nav_x1, nav_y1 - 3};
        pd.label = L"▼";
        pd.keycode = bkey::KEY_PGDN;
        pd.shift_keycode = bkey::KEY_SHIFT_PGDN;
        pd.style = KeyVisualStyle::LightCap;
        pd.shape = KeyShape::RoundRect;
        out.push_back(std::move(pd));
    }

    return out;
}

int hit_test_keys(const std::vector<HardwareKey>& keys, int x, int y) {
    POINT pt{x, y};
    for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
        if (PtInRect(&keys[i].rect, pt)) return i;
    }
    return -1;
}

int find_key_by_keycode(const std::vector<HardwareKey>& keys, uint32_t keycode) {
    if (keycode == 0) return -1;
    for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
        if (keys[i].keycode == keycode || keys[i].shift_keycode == keycode) return i;
    }
    return -1;
}

void paint_bezel_panel(HDC hdc, int w, int h, const std::vector<HardwareKey>& keys,
                       int hover_idx, int pressed_idx, bool is_left, const HardwareFonts& fonts) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ obmp = SelectObject(mem, bmp);

    // Dark smoky glass frame
    fill_solid(mem, RECT{0, 0, w, h}, RGB(34, 38, 44));
    // Subtle outer vertical glass reflection
    int edge_x = is_left ? 0 : (w - 2);
    fill_solid(mem, RECT{edge_x, 0, edge_x + 2, h}, RGB(56, 61, 69));

    // Faint row divider lines matching real 8-row bezel
    for (int r = 1; r < 8; ++r) {
        int ry = (r * h) / 8;
        draw_line(mem, 4, ry, w - 4, ry, RGB(52, 57, 65), 1);
    }

    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ ofont = SelectObject(mem, fonts.bezel_lbl);

    for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
        const HardwareKey& k = keys[i];
        RECT cell = k.rect;
        InflateRect(&cell, -3, -2);

        if (i == pressed_idx) {
            draw_round_rect_filled(mem, cell, 6, RGB(70, 96, 128), RGB(125, 185, 245), 1);
        } else if (i == hover_idx) {
            draw_round_rect_filled(mem, cell, 6, RGB(50, 58, 69), RGB(95, 110, 130), 1);
        }

        int cw = cell.right - cell.left;
        int ch = cell.bottom - cell.top;
        int cy = (cell.top + cell.bottom) / 2;
        COLORREF fg = (i == pressed_idx || i == hover_idx) ? RGB(240, 245, 255) : RGB(205, 211, 219);
        COLORREF badge_bg = (i == pressed_idx) ? RGB(52, 74, 102) : RGB(45, 50, 58);

        int rad = std::clamp(ch / 3, 8, 13);

        if (is_left) {
            // Left bezel: text on left, icon badge on right
            int icon_cx = cell.right - rad - 4;
            draw_bezel_glyph(mem, k.glyph, icon_cx, cy, rad, fg, badge_bg);

            RECT trc{cell.left + 2, cell.top + 1, icon_cx - rad - 2, cell.bottom - 1};
            SetTextColor(mem, fg);
            bool two_lines = (k.label.find(L'\n') != std::wstring::npos);
            SelectObject(mem, two_lines ? fonts.bezel_small : fonts.bezel_lbl);
            if (two_lines) {
                DrawTextW(mem, k.label.c_str(), -1, &trc, DT_CENTER | DT_VCENTER);
            } else {
                DrawTextW(mem, k.label.c_str(), -1, &trc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
        } else {
            // Right bezel special split rows: Up/Down (glyph centered), PgUp/PgDn (glyph top + text bottom)
            if (k.glyph == BezelGlyph::ArrowUp || k.glyph == BezelGlyph::ArrowDown) {
                draw_bezel_glyph(mem, k.glyph, (cell.left + cell.right) / 2, cy, rad, fg, badge_bg);
            } else if (k.glyph == BezelGlyph::PageUp || k.glyph == BezelGlyph::PageDown) {
                int cx = (cell.left + cell.right) / 2;
                draw_bezel_glyph(mem, k.glyph, cx, cell.top + ch / 3, rad, fg, badge_bg);
                RECT trc{cell.left, cell.top + ch / 2, cell.right, cell.bottom - 1};
                SelectObject(mem, fonts.bezel_small);
                SetTextColor(mem, fg);
                DrawTextW(mem, k.label.c_str(), -1, &trc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            } else {
                // Standard right-bezel item: icon badge on left, label on right
                int icon_cx = cell.left + rad + 4;
                draw_bezel_glyph(mem, k.glyph, icon_cx, cy, rad, fg, badge_bg);
                RECT trc{icon_cx + rad + 3, cell.top + 1, cell.right - 2, cell.bottom - 1};
                SelectObject(mem, fonts.bezel_lbl);
                SetTextColor(mem, fg);
                DrawTextW(mem, k.label.c_str(), -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
            (void)cw;
        }
    }

    SelectObject(mem, ofont);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, obmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void paint_keyboard_deck(HDC hdc, int w, int h, const std::vector<HardwareKey>& keys,
                         int hover_idx, int pressed_idx, bool paused, const HardwareFonts& fonts) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ obmp = SelectObject(mem, bmp);

    // Outer dark chassis edge + brushed silver metallic deck
    fill_solid(mem, RECT{0, 0, w, h}, RGB(30, 35, 43));
    draw_round_rect_filled(mem, RECT{1, 1, w - 1, h - 1}, 14, RGB(212, 216, 222), RGB(140, 146, 155), 1);
    draw_round_rect_filled(mem, RECT{4, 4, w - 4, h - 4}, 11, RGB(208, 212, 218), RGB(230, 234, 238), 1);

    // Subtle horizontal step line under top strip (like real CD-800+ deck crease)
    draw_line(mem, 12, 62, w - 12, 62, RGB(178, 183, 190), 1);

    // Decorative speaker grille (top-left oval dot matrix)
    {
        int gx0 = 22;
        int gy0 = 12;
        int gw = std::max(140, (w * 20) / 100);
        int gh = 36;
        HBRUSH hole_br = CreateSolidBrush(RGB(82, 87, 94));
        HPEN hole_pen = CreatePen(PS_SOLID, 1, RGB(82, 87, 94));
        HGDIOBJ ob = SelectObject(mem, hole_br);
        HGDIOBJ op = SelectObject(mem, hole_pen);
        double rx = gw / 2.0;
        double ry = gh / 2.0;
        double gcx = gx0 + rx;
        double gcy = gy0 + ry;
        for (int py = gy0 + 4; py < gy0 + gh - 2; py += 6) {
            int stagger = ((py / 6) & 1) ? 3 : 0;
            for (int px = gx0 + 5 + stagger; px < gx0 + gw - 3; px += 7) {
                double dx = (px - gcx) / rx;
                double dy = (py - gcy) / ry;
                if (dx * dx + dy * dy <= 0.88) {
                    Ellipse(mem, px - 2, py - 2, px + 2, py + 2);
                }
            }
        }
        SelectObject(mem, ob);
        SelectObject(mem, op);
        DeleteObject(hole_br);
        DeleteObject(hole_pen);
    }

    // Center "牛津辞典王 / OXFORD" badge with red arc accent
    {
        int bx = (w * 35) / 100;
        HPEN arc_pen = CreatePen(PS_SOLID, 2, RGB(178, 46, 52));
        HBRUSH null_br = static_cast<HBRUSH>(GetStockObject(NULL_BRUSH));
        HGDIOBJ op = SelectObject(mem, arc_pen);
        HGDIOBJ ob = SelectObject(mem, null_br);
        Arc(mem, bx, 6, bx + 44, 34, bx + 20, 34, bx + 36, 7);
        SelectObject(mem, op);
        SelectObject(mem, ob);
        DeleteObject(arc_pen);

        SetBkMode(mem, TRANSPARENT);
        HGDIOBJ of = SelectObject(mem, fonts.brand_big);
        SetTextColor(mem, RGB(60, 64, 70));
        RECT br_rc{bx + 12, 8, bx + 132, 28};
        DrawTextW(mem, L"牛津辞典王", -1, &br_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(mem, fonts.brand_small);
        SetTextColor(mem, RGB(175, 42, 48));
        RECT ox_rc{bx + 28, 24, bx + 110, 36};
        DrawTextW(mem, L"OXFORD", -1, &ox_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(mem, of);
    }

    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ ofont = SelectObject(mem, fonts.key_main);

    for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
        const HardwareKey& k = keys[i];
        bool is_hov = (i == hover_idx);
        bool is_prs = (i == pressed_idx);

        // Draw above-key printed legend directly on silver deck
        if (!k.shift_above.empty()) {
            RECT lrc{k.rect.left - 4, k.rect.top - 13, k.rect.right + 4, k.rect.top};
            SelectObject(mem, fonts.key_sub);
            SetTextColor(mem, RGB(46, 50, 56));
            DrawTextW(mem, k.shift_above.c_str(), -1, &lrc, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
        }

        RECT r = k.rect;
        if (is_prs) OffsetRect(&r, 1, 1);

        // Determine cap colors
        COLORREF fill = RGB(45, 48, 54);
        COLORREF border = RGB(26, 28, 32);
        COLORREF txt_col = RGB(242, 244, 248);

        if (k.style == KeyVisualStyle::DarkCap) {
            fill = is_prs ? RGB(66, 98, 138) : (is_hov ? RGB(62, 67, 76) : RGB(43, 46, 52));
            border = is_prs ? RGB(130, 185, 250) : (is_hov ? RGB(105, 118, 138) : RGB(24, 26, 30));
            txt_col = RGB(244, 246, 249);
        } else if (k.style == KeyVisualStyle::LightCap) {
            fill = is_prs ? RGB(244, 198, 138) : (is_hov ? RGB(214, 218, 224) : RGB(194, 198, 204));
            border = is_prs ? RGB(210, 120, 30) : (is_hov ? RGB(110, 128, 152) : RGB(126, 132, 140));
            txt_col = k.red_text ? RGB(165, 45, 50) : RGB(36, 40, 46);
        } else if (k.style == KeyVisualStyle::PowerCap) {
            if (paused) {
                fill = RGB(224, 123, 36);
                border = RGB(145, 72, 14);
            } else {
                fill = is_prs ? RGB(165, 86, 92) : (is_hov ? RGB(146, 78, 84) : RGB(122, 66, 70));
                border = RGB(74, 38, 40);
            }
            txt_col = RGB(248, 242, 242);
        }

        // Keycap drop-shadow
        if (!is_prs) {
            RECT sh = r;
            OffsetRect(&sh, 1, 2);
            int srad = (k.shape == KeyShape::Pill) ? (sh.bottom - sh.top) : 7;
            draw_round_rect_filled(mem, sh, srad, RGB(155, 160, 168), RGB(155, 160, 168), 1);
        }

        // Draw cap shape
        if (k.shape == KeyShape::EnterChamfer) {
            int chm = 10;
            POINT poly[5] = {
                {r.left + 3, r.top},
                {r.right - 3, r.top},
                {r.right, r.bottom - chm},
                {r.right - chm, r.bottom},
                {r.left + 3, r.bottom},
            };
            HBRUSH br = CreateSolidBrush(fill);
            HPEN pen = CreatePen(PS_SOLID, 1, border);
            HGDIOBJ ob = SelectObject(mem, br);
            HGDIOBJ op = SelectObject(mem, pen);
            Polygon(mem, poly, 5);
            SelectObject(mem, ob);
            SelectObject(mem, op);
            DeleteObject(br);
            DeleteObject(pen);
        } else {
            int rad = (k.shape == KeyShape::Pill) ? (r.bottom - r.top) : 7;
            draw_round_rect_filled(mem, r, rad, fill, border, 1);
        }

        // Keycap text rendering
        SetTextColor(mem, txt_col);
        if (k.is_power_btn || k.shape == KeyShape::Pill || k.shape == KeyShape::EnterChamfer ||
            (k.style == KeyVisualStyle::LightCap && k.sub_label.empty())) {
            bool is_med = (k.label.size() >= 2);
            SelectObject(mem, is_med ? fonts.key_med : fonts.key_main);
            DrawTextW(mem, k.label.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (k.shape == KeyShape::DpadLeft || k.shape == KeyShape::DpadRight) {
            // Arrow on top half, DEL / INS below
            RECT top_r{r.left, r.top + 1, r.right, (r.top + r.bottom) / 2 + 1};
            RECT bot_r{r.left, (r.top + r.bottom) / 2 - 2, r.right, r.bottom - 1};
            SelectObject(mem, fonts.key_sub);
            DrawTextW(mem, k.label.c_str(), -1, &top_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            DrawTextW(mem, k.sub_label.c_str(), -1, &bot_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (!k.sub_label.empty()) {
            // Split left/right or tone mark (1..4, I功能, II字体)
            RECT left_r{r.left + 4, r.top + 1, r.left + ((r.right - r.left) * 52) / 100, r.bottom - 1};
            RECT right_r{left_r.right - 2, r.top + 1, r.right - 3, r.bottom - 1};
            SelectObject(mem, fonts.key_main);
            DrawTextW(mem, k.label.c_str(), -1, &left_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(mem, fonts.key_sub);
            DrawTextW(mem, k.sub_label.c_str(), -1, &right_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            bool is_word = (k.label.size() >= 2);
            SelectObject(mem, is_word ? fonts.key_med : fonts.key_main);
            DrawTextW(mem, k.label.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    SelectObject(mem, ofont);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, obmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void paint_chin_bar(HDC hdc, const RECT& rc, int lcd_left, int lcd_w, bool is_cd800, const HardwareFonts& fonts) {
    fill_solid(hdc, rc, RGB(214, 218, 224));
    draw_line(hdc, rc.left, rc.top, rc.right, rc.top, RGB(120, 126, 134), 1);
    draw_line(hdc, rc.left, rc.bottom - 1, rc.right, rc.bottom - 1, RGB(150, 156, 164), 1);

    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ of = SelectObject(hdc, fonts.chin_lbl);

    int left_end = std::max<int>(rc.left + 64, lcd_left - 4);
    RECT left_rc{rc.left + 10, rc.top, left_end, rc.bottom};
    SetTextColor(hdc, RGB(35, 38, 44));
    DrawTextW(hdc, L"好易通", -1, &left_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Pixel-aligned 1 2 3 4 5 6 7 8 9 0 I II markers under the 12 IME candidate slots:
    // On the 320px LCD, candidate slot i (0..11) sits at x_lcd = 112 + i * 17.
    static const wchar_t* kMarks[12] = {
        L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8", L"9", L"0", L"Ⅰ", L"Ⅱ"
    };
    SelectObject(hdc, fonts.key_legend);
    SetTextColor(hdc, RGB(52, 57, 64));
    for (int i = 0; i < 12; ++i) {
        int cx = lcd_left + ((112 + i * 17) * lcd_w + 160) / 320;
        RECT slot{cx - 14, rc.top, cx + 14, rc.bottom};
        DrawTextW(hdc, kMarks[i], -1, &slot, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    int right_start = std::min<int>(rc.right - 64, lcd_left + lcd_w + 4);
    RECT right_rc{right_start, rc.top, rc.right - 10, rc.bottom};
    SelectObject(hdc, fonts.chin_lbl);
    SetTextColor(hdc, RGB(180, 40, 46));
    DrawTextW(hdc, is_cd800 ? L"CD-800+" : L"CD-700+", -1, &right_rc,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, of);
}
