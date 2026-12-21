#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <unordered_map>

inline constexpr int BESTA_LCD_WIDTH = 320;
inline constexpr int BESTA_LCD_HEIGHT = 240;
inline constexpr int BESTA_LCD_PIXELS = BESTA_LCD_WIDTH * BESTA_LCD_HEIGHT;

class ILI9320Display {
public:
    ILI9320Display();

    void reset();
    void write_cmd(uint16_t val);
    uint16_t read_cmd() const { return 0x9320; }
    void write_data(uint16_t val);
    uint16_t read_data() const;

    bool fill_hspan(int y, int x0, int x1, uint16_t val);
    void fill_screen(uint16_t val);

    bool is_bgr() const { return _bgr; }
    uint16_t reg_index() const { return _reg_index; }
    uint64_t gram_writes() const { return _gram_writes; }
    uint64_t frame_seq() const { return _frame_seq.load(std::memory_order_relaxed); }

    void snapshot_bgra(uint32_t* dst) const;
    bool save_png(const std::wstring& path) const;
    void pixel_stats(size_t& unique_colors, size_t& non_white_pixels) const;

    void serialize(std::ostream& os) const;
    bool deserialize(std::istream& is);
    void copy_state_from(const ILI9320Display& other);

    const uint16_t* raw_fb() const { return _fb.data(); }

private:
    void sync_mode_cache();
    void advance_cursor();

    std::array<uint16_t, BESTA_LCD_PIXELS> _fb{};
    uint16_t _reg_index = 0;
    uint16_t _regs[256]{};
    int _h_pos = 0;  // y (0..239)
    int _v_pos = 0;  // x (0..319)

    int _hsa = 0;
    int _hea = BESTA_LCD_HEIGHT - 1;
    int _vsa = 0;
    int _vea = BESTA_LCD_WIDTH - 1;
    int _am = 1;
    int _dh = 1;
    int _dv = 1;
    bool _bgr = true;

    uint64_t _gram_writes = 0;
    std::atomic<uint64_t> _frame_seq{1};

    static std::array<uint32_t, 65536> s_bgr565_bgra;
    static std::array<uint32_t, 65536> s_rgb565_bgra;
    static void init_luts();
};
