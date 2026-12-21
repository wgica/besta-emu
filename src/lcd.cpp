#include "lcd.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <istream>
#include <mutex>
#include <ostream>
#include <unordered_set>
#include <vector>

std::array<uint32_t, 65536> ILI9320Display::s_bgr565_bgra{};
std::array<uint32_t, 65536> ILI9320Display::s_rgb565_bgra{};

void ILI9320Display::init_luts() {
    static std::once_flag once;
    std::call_once(once, []() {
        for (uint32_t c = 0; c < 65536; ++c) {
            uint32_t c0 = c & 0x1F;
            uint32_t c1 = (c >> 5) & 0x3F;
            uint32_t c2 = (c >> 11) & 0x1F;
            uint32_t e0 = (c0 << 3) | (c0 >> 2);
            uint32_t e1 = (c1 << 2) | (c1 >> 4);
            uint32_t e2 = (c2 << 3) | (c2 >> 2);
            // BGR565: bits[15:11]=B (e2), [10:5]=G (e1), [4:0]=R (e0) -> Win32 BGRA: 0xFF RR GG BB
            s_bgr565_bgra[c] = 0xFF000000u | (e0 << 16) | (e1 << 8) | e2;
            // RGB565: bits[15:11]=R (e2), [10:5]=G (e1), [4:0]=B (e0) -> Win32 BGRA: 0xFF RR GG BB
            s_rgb565_bgra[c] = 0xFF000000u | (e2 << 16) | (e1 << 8) | e0;
        }
    });
}

ILI9320Display::ILI9320Display() {
    init_luts();
    reset();
}

void ILI9320Display::sync_mode_cache() {
    uint16_t entry = _regs[0x03];
    _am = (entry >> 3) & 1;
    _dh = ((entry >> 4) & 1) ? 1 : -1;
    _dv = ((entry >> 5) & 1) ? 1 : -1;
    _bgr = (entry & 0x1000) == 0;

    _hsa = std::clamp<int>(_regs[0x50], 0, BESTA_LCD_HEIGHT - 1);
    _hea = std::clamp<int>(_regs[0x51], _hsa, BESTA_LCD_HEIGHT - 1);
    _vsa = std::clamp<int>(_regs[0x52], 0, BESTA_LCD_WIDTH - 1);
    _vea = std::clamp<int>(_regs[0x53], _vsa, BESTA_LCD_WIDTH - 1);
}

void ILI9320Display::reset() {
    _fb.fill(0xFFFF);
    std::memset(_regs, 0, sizeof(_regs));
    _reg_index = 0;
    _regs[0x00] = 0x9320;
    _regs[0x03] = 0x0038;
    _regs[0x50] = 0;
    _regs[0x51] = BESTA_LCD_HEIGHT - 1;
    _regs[0x52] = 0;
    _regs[0x53] = BESTA_LCD_WIDTH - 1;
    _h_pos = 0;
    _v_pos = 0;
    sync_mode_cache();
    _gram_writes = 0;
    _frame_seq.fetch_add(1, std::memory_order_relaxed);
}

void ILI9320Display::write_cmd(uint16_t val) {
    _reg_index = val;
}

void ILI9320Display::advance_cursor() {
    if (_am) {
        int v = _v_pos + _dv;
        if (v > _vea) {
            _v_pos = _vsa;
            int h = _h_pos + _dh;
            _h_pos = (h > _hea) ? _hsa : ((h < _hsa) ? _hea : h);
        } else if (v < _vsa) {
            _v_pos = _vea;
            int h = _h_pos + _dh;
            _h_pos = (h > _hea) ? _hsa : ((h < _hsa) ? _hea : h);
        } else {
            _v_pos = v;
        }
    } else {
        int h = _h_pos + _dh;
        if (h > _hea) {
            _h_pos = _hsa;
            int v = _v_pos + _dv;
            _v_pos = (v > _vea) ? _vsa : ((v < _vsa) ? _vea : v);
        } else if (h < _hsa) {
            _h_pos = _hea;
            int v = _v_pos + _dv;
            _v_pos = (v > _vea) ? _vsa : ((v < _vsa) ? _vea : v);
        } else {
            _h_pos = h;
        }
    }
}

void ILI9320Display::write_data(uint16_t val) {
    uint16_t idx = _reg_index;
    if (idx == 0x22) {
        int x = _v_pos;
        int y = _h_pos;
        if (static_cast<unsigned>(x) < BESTA_LCD_WIDTH && static_cast<unsigned>(y) < BESTA_LCD_HEIGHT) {
            _fb[y * BESTA_LCD_WIDTH + x] = val;
        }
        if (_am == 1 && _dh == 1 && _dv == 1) {
            int nx = x + 1;
            if (nx <= _vea) {
                _v_pos = nx;
            } else {
                _v_pos = _vsa;
                int ny = y + 1;
                _h_pos = (ny <= _hea) ? ny : _hsa;
            }
        } else {
            advance_cursor();
        }
        ++_gram_writes;
        _frame_seq.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    if (idx < 256) {
        _regs[idx] = val;
    }
    if (idx == 0x20) {
        _h_pos = val % BESTA_LCD_HEIGHT;
    } else if (idx == 0x21) {
        _v_pos = val % BESTA_LCD_WIDTH;
    } else if (idx == 0x03 || (idx >= 0x50 && idx <= 0x53)) {
        sync_mode_cache();
    }
}

uint16_t ILI9320Display::read_data() const {
    uint16_t idx = _reg_index;
    if (idx == 0x22) {
        int x = _v_pos;
        int y = _h_pos;
        if (static_cast<unsigned>(x) < BESTA_LCD_WIDTH && static_cast<unsigned>(y) < BESTA_LCD_HEIGHT) {
            return _fb[y * BESTA_LCD_WIDTH + x];
        }
        return 0;
    }
    return (idx < 256) ? _regs[idx] : 0;
}

bool ILI9320Display::fill_hspan(int y, int x0, int x1, uint16_t val) {
    if (_am != 1 || _dh != 1 || _dv != 1 || y < 0 || y >= BESTA_LCD_HEIGHT) {
        return false;
    }
    if (x0 < 0) x0 = 0;
    if (x1 >= BESTA_LCD_WIDTH) x1 = BESTA_LCD_WIDTH - 1;
    if (x1 < x0) return false;

    int cnt = x1 - x0 + 1;
    std::fill_n(_fb.data() + y * BESTA_LCD_WIDTH + x0, cnt, val);

    if (x1 + 1 <= _vea) {
        _h_pos = y;
        _v_pos = x1 + 1;
    } else {
        _v_pos = _vsa;
        int ny = y + 1;
        _h_pos = (ny <= _hea) ? ny : _hsa;
    }
    _gram_writes += static_cast<uint64_t>(cnt);
    _frame_seq.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void ILI9320Display::fill_screen(uint16_t val) {
    _fb.fill(val);
    _h_pos = _hsa;
    _v_pos = _vsa;
    _gram_writes += BESTA_LCD_PIXELS;
    _frame_seq.fetch_add(1, std::memory_order_relaxed);
}

void ILI9320Display::snapshot_bgra(uint32_t* dst) const {
    const auto& lut = _bgr ? s_bgr565_bgra : s_rgb565_bgra;
    const uint16_t* src = _fb.data();
    for (int i = 0; i < BESTA_LCD_PIXELS; ++i) {
        dst[i] = lut[src[i]];
    }
}

void ILI9320Display::pixel_stats(size_t& unique_colors, size_t& non_white_pixels) const {
    std::unordered_set<uint16_t> seen;
    non_white_pixels = 0;
    for (uint16_t px : _fb) {
        if (px != 0xFFFF) ++non_white_pixels;
        if (seen.size() < 512) seen.insert(px);
    }
    unique_colors = seen.size();
}

static uint32_t crc32_ieee(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

static void write_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

bool ILI9320Display::save_png(const std::wstring& path) const {
    std::vector<uint32_t> bgra(BESTA_LCD_PIXELS);
    snapshot_bgra(bgra.data());

    const int w = BESTA_LCD_WIDTH;
    const int h = BESTA_LCD_HEIGHT;
    const size_t stride = size_t(w) * 3 + 1;
    std::vector<uint8_t> raw(stride * h);
    for (int y = 0; y < h; ++y) {
        uint8_t* row = raw.data() + size_t(y) * stride;
        row[0] = 0;  // Filter None
        for (int x = 0; x < w; ++x) {
            uint32_t c = bgra[size_t(y) * w + x];
            row[1 + x * 3 + 0] = static_cast<uint8_t>((c >> 16) & 0xFF);
            row[1 + x * 3 + 1] = static_cast<uint8_t>((c >> 8) & 0xFF);
            row[1 + x * 3 + 2] = static_cast<uint8_t>(c & 0xFF);
        }
    }

    // Wrap raw scanlines in valid uncompressed zlib stream (stored deflate blocks <= 65535 bytes)
    std::vector<uint8_t> z;
    z.reserve(raw.size() + 64);
    z.push_back(0x78);
    z.push_back(0x01);

    uint32_t s1 = 1, s2 = 0;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }

    size_t pos = 0;
    while (pos < raw.size()) {
        size_t chunk = std::min<size_t>(65535, raw.size() - pos);
        bool last = (pos + chunk == raw.size());
        z.push_back(last ? 0x01 : 0x00);
        uint16_t len16 = static_cast<uint16_t>(chunk);
        uint16_t nlen16 = static_cast<uint16_t>(~len16);
        z.push_back(static_cast<uint8_t>(len16 & 0xFF));
        z.push_back(static_cast<uint8_t>(len16 >> 8));
        z.push_back(static_cast<uint8_t>(nlen16 & 0xFF));
        z.push_back(static_cast<uint8_t>(nlen16 >> 8));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + chunk);
        pos += chunk;
    }
    write_be32(z, (s2 << 16) | s1);

    std::vector<uint8_t> png;
    static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);

    auto append_chunk = [&](const char tag[4], const uint8_t* payload, size_t plen) {
        write_be32(png, static_cast<uint32_t>(plen));
        size_t tag_pos = png.size();
        png.insert(png.end(), tag, tag + 4);
        if (plen) png.insert(png.end(), payload, payload + plen);
        uint32_t crc = crc32_ieee(png.data() + tag_pos, 4 + plen);
        write_be32(png, crc);
    };

    std::vector<uint8_t> ihdr;
    write_be32(ihdr, w);
    write_be32(ihdr, h);
    ihdr.push_back(8);  // bit depth
    ihdr.push_back(2);  // RGB
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    append_chunk("IHDR", ihdr.data(), ihdr.size());
    append_chunk("IDAT", z.data(), z.size());
    append_chunk("IEND", nullptr, 0);

    FILE* fp = _wfopen(path.c_str(), L"wb");
    if (!fp) return false;
    size_t wrote = fwrite(png.data(), 1, png.size(), fp);
    fclose(fp);
    return wrote == png.size();
}

void ILI9320Display::serialize(std::ostream& os) const {
    os.write(reinterpret_cast<const char*>(_fb.data()), sizeof(_fb));
    os.write(reinterpret_cast<const char*>(&_reg_index), sizeof(_reg_index));
    os.write(reinterpret_cast<const char*>(_regs), sizeof(_regs));
    os.write(reinterpret_cast<const char*>(&_h_pos), sizeof(_h_pos));
    os.write(reinterpret_cast<const char*>(&_v_pos), sizeof(_v_pos));
    os.write(reinterpret_cast<const char*>(&_gram_writes), sizeof(_gram_writes));
}

bool ILI9320Display::deserialize(std::istream& is) {
    std::array<uint16_t, BESTA_LCD_PIXELS> fb{};
    uint16_t reg_index = 0;
    uint16_t regs[256]{};
    int h_pos = 0, v_pos = 0;
    uint64_t gram_writes = 0;

    is.read(reinterpret_cast<char*>(fb.data()), sizeof(fb));
    is.read(reinterpret_cast<char*>(&reg_index), sizeof(reg_index));
    is.read(reinterpret_cast<char*>(regs), sizeof(regs));
    is.read(reinterpret_cast<char*>(&h_pos), sizeof(h_pos));
    is.read(reinterpret_cast<char*>(&v_pos), sizeof(v_pos));
    is.read(reinterpret_cast<char*>(&gram_writes), sizeof(gram_writes));
    if (!is) return false;

    _fb = fb;
    _reg_index = reg_index;
    std::memcpy(_regs, regs, sizeof(_regs));
    _h_pos = h_pos;
    _v_pos = v_pos;
    _gram_writes = gram_writes;
    sync_mode_cache();
    _frame_seq.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void ILI9320Display::copy_state_from(const ILI9320Display& other) {
    _fb = other._fb;
    _reg_index = other._reg_index;
    std::memcpy(_regs, other._regs, sizeof(_regs));
    _h_pos = other._h_pos;
    _v_pos = other._v_pos;
    _gram_writes = other._gram_writes;
    sync_mode_cache();
    _frame_seq.fetch_add(1, std::memory_order_relaxed);
}
