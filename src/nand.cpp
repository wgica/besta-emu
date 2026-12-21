#include "nand.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <istream>
#include <ostream>
#include <stdexcept>

namespace fs = std::filesystem;

static constexpr char OVERLAY_MAGIC[4] = {'B', 'S', 'T', 'O'};
static constexpr uint32_t OVERLAY_VERSION_V1 = 1;
static constexpr uint32_t OVERLAY_VERSION_V2 = 2;

static uint64_t get_file_size_u64(const std::wstring& path) {
    std::error_code ec;
    auto sz = fs::file_size(fs::path(path), ec);
    return ec ? 0 : static_cast<uint64_t>(sz);
}

static bool is_all_ff(const std::vector<uint8_t>& buf) {
    for (uint8_t b : buf) {
        if (b != 0xFF) return false;
    }
    return true;
}

NandFlashDevice::NandFlashDevice(const FirmwareProfile& profile, bool enable_overlay_persistence)
    : _profile(profile),
      _enable_overlay_persistence(enable_overlay_persistence),
      _page_size(profile.page_size),
      _block_size(profile.block_size),
      _pages_per_block(profile.block_size / profile.page_size),
      _oob_size(profile.oob_size),
      _full_page_size(profile.page_size + profile.oob_size),
      _total_pages(std::max<uint32_t>(profile.block_size / profile.page_size,
                                      profile.total_blocks * (profile.block_size / profile.page_size))),
      _reserved_bytes(std::max<uint64_t>(0x40000, profile.block_size)) {
    bool single_file = profile.dat_path.empty() && profile.tail_path.empty();
    if (single_file) {
        FILE* rom_fp = _wfopen(profile.rom_path.c_str(), L"rb");
        if (!rom_fp) {
            throw std::runtime_error("Failed to open firmware image read-only");
        }
        uint64_t full_sz = get_file_size_u64(profile.rom_path);
        uint64_t rom_len = std::min<uint64_t>(0x400000ULL, full_sz);
        _rom_bytes.resize(static_cast<size_t>(rom_len));
        if (rom_len > 0) {
            size_t got = fread(_rom_bytes.data(), 1, static_cast<size_t>(rom_len), rom_fp);
            _rom_bytes.resize(got);
            rom_len = got;
        }
        fclose(rom_fp);

        _dat_fp = _wfopen(profile.rom_path.c_str(), L"rb");
        if (!_dat_fp) {
            close();
            throw std::runtime_error("Failed to reopen firmware image read-only");
        }
        _dat_base_off = rom_len;
        _dat_size = (full_sz > rom_len) ? (full_sz - rom_len) : 0;
        _tail_fp = nullptr;
        _tail_size = 0;
    } else {
        FILE* rom_fp = _wfopen(profile.rom_path.c_str(), L"rb");
        if (!rom_fp) {
            throw std::runtime_error("Failed to open DFU ROM read-only");
        }
        uint64_t rom_sz = get_file_size_u64(profile.rom_path);
        _rom_bytes.resize(static_cast<size_t>(rom_sz));
        if (rom_sz > 0) {
            size_t got = fread(_rom_bytes.data(), 1, static_cast<size_t>(rom_sz), rom_fp);
            _rom_bytes.resize(got);
        }
        fclose(rom_fp);

        _dat_fp = _wfopen(profile.dat_path.c_str(), L"rb");
        _tail_fp = _wfopen(profile.tail_path.c_str(), L"rb");
        if (!_dat_fp || !_tail_fp) {
            close();
            throw std::runtime_error("Failed to open DFU DAT/tail read-only");
        }
        _dat_base_off = 0;
        _dat_size = get_file_size_u64(profile.dat_path);
        _tail_size = get_file_size_u64(profile.tail_path);
    }

    build_bfx_table();

    if (_enable_overlay_persistence && fs::exists(fs::path(profile.overlay_path))) {
        load_overlay(profile.overlay_path);
    }
}

NandFlashDevice::~NandFlashDevice() {
    close();
}

void NandFlashDevice::close() {
    if (_enable_overlay_persistence && _dirty_overlay) {
        save_overlay(_profile.overlay_path);
    }
    if (_dat_fp) {
        fclose(_dat_fp);
        _dat_fp = nullptr;
    }
    if (_tail_fp) {
        fclose(_tail_fp);
        _tail_fp = nullptr;
    }
}

void NandFlashDevice::build_bfx_table() {
    _bfx_table.assign(0x1200, 0xFF);
    std::memcpy(_bfx_table.data() + 8, "BFX\0", 4);
    uint16_t tb = static_cast<uint16_t>(_profile.total_blocks);
    uint16_t vals[6] = {0x1200, tb, 0x1000, 0, tb, static_cast<uint16_t>(tb - 1)};
    std::memcpy(_bfx_table.data() + 0x0C, vals, sizeof(vals));
    uint16_t tail[2] = {0, 0xFFFF};
    std::memcpy(_bfx_table.data() + 0x200, tail, sizeof(tail));
}

void NandFlashDevice::read_backing_page(uint32_t page_idx, uint8_t* out_main) const {
    uint64_t phys_off = uint64_t(page_idx) * _page_size;
    std::memset(out_main, 0xFF, _page_size);

    if (phys_off < _reserved_bytes) {
        if (phys_off >= 0x4000 && phys_off < 0x5200) {
            size_t s = static_cast<size_t>(phys_off - 0x4000);
            size_t n = std::min<size_t>(_page_size, _bfx_table.size() - s);
            std::memcpy(out_main, _bfx_table.data() + s, n);
        }
        return;
    }

    uint64_t log_off = phys_off - _reserved_bytes;
    uint64_t rom_len = _rom_bytes.size();
    if (log_off < rom_len) {
        size_t n = static_cast<size_t>(std::min<uint64_t>(_page_size, rom_len - log_off));
        std::memcpy(out_main, _rom_bytes.data() + log_off, n);
        return;
    }

    uint64_t dat_off = log_off - rom_len;
    if (dat_off < _dat_size && _dat_fp) {
        _fseeki64(_dat_fp, static_cast<long long>(_dat_base_off + dat_off), SEEK_SET);
        size_t n = static_cast<size_t>(std::min<uint64_t>(_page_size, _dat_size - dat_off));
        fread(out_main, 1, n, _dat_fp);
        return;
    }

    uint64_t tail_off = dat_off - _dat_size;
    if (tail_off < _tail_size && _tail_fp) {
        _fseeki64(_tail_fp, static_cast<long long>(tail_off), SEEK_SET);
        size_t n = static_cast<size_t>(std::min<uint64_t>(_page_size, _tail_size - tail_off));
        fread(out_main, 1, n, _tail_fp);
        return;
    }
}

void NandFlashDevice::read_page_full(uint32_t page_idx, uint8_t* out_full) const {
    auto it = _overlay_pages.find(page_idx);
    if (it != _overlay_pages.end()) {
        std::memcpy(out_full, it->second.data(), _full_page_size);
        return;
    }
    if (_erased_pages.find(page_idx) != _erased_pages.end()) {
        std::memset(out_full, 0xFF, _full_page_size);
        return;
    }
    read_backing_page(page_idx, out_full);
    std::memset(out_full + _page_size, 0xFF, _oob_size);
}

void NandFlashDevice::write_cle(uint8_t cmd) {
    if (cmd == 0x30 && _cmd == 0x00 && _addr_bytes.size() >= 5) {
        uint32_t col = _addr_bytes[0] | (uint32_t(_addr_bytes[1]) << 8);
        uint32_t page = _addr_bytes[2] | (uint32_t(_addr_bytes[3]) << 8) | (uint32_t(_addr_bytes[4]) << 16);
        if (page >= _total_pages) {
            size_t avail = (col < _full_page_size) ? (_full_page_size - col) : _oob_size;
            _read_buf.assign(avail, 0xFF);
            _read_idx = 0;
            return;
        }
        std::vector<uint8_t> page_full(_full_page_size);
        read_page_full(page, page_full.data());
        if (col < _full_page_size) {
            _read_buf.assign(page_full.begin() + col, page_full.end());
        } else {
            _read_buf.assign(_oob_size, 0xFF);
        }
        if (col < _page_size) ++_read_count;
        _read_idx = 0;
        return;
    }

    if (cmd == 0x10 && _cmd == 0x80) {
        if (_prog_page < _total_pages && _prog_col < _full_page_size && !_prog_buf.empty()) {
            std::vector<uint8_t> existing(_full_page_size);
            read_page_full(_prog_page, existing.data());
            size_t end = std::min<size_t>(_full_page_size, _prog_col + _prog_buf.size());
            size_t count = end - _prog_col;
            for (size_t i = 0; i < count; ++i) {
                existing[_prog_col + i] &= _prog_buf[i];
            }
            _erased_pages.erase(_prog_page);
            _overlay_pages[_prog_page] = std::move(existing);
            _dirty_overlay = true;
            ++_write_count;
        }
        _cmd = 0x10;
        return;
    }

    if (cmd == 0xD0 && _cmd == 0x60 && _addr_bytes.size() >= 3) {
        uint32_t page = _addr_bytes[0] | (uint32_t(_addr_bytes[1]) << 8) | (uint32_t(_addr_bytes[2]) << 16);
        uint32_t blk_start = (page / _pages_per_block) * _pages_per_block;
        if (blk_start > 0 && blk_start + _pages_per_block <= _total_pages) {
            for (uint32_t p = blk_start; p < blk_start + _pages_per_block; ++p) {
                _overlay_pages.erase(p);
                _erased_pages.insert(p);
            }
            _dirty_overlay = true;
            ++_erase_count;
        }
        _cmd = 0xD0;
        return;
    }

    _cmd = cmd;
    _addr_bytes.clear();
    _id_idx = 0;
    if (cmd == 0x80) {
        _prog_buf.clear();
    }
}

void NandFlashDevice::write_ale(uint8_t val) {
    _addr_bytes.push_back(val);
    if (_cmd == 0x80 && _addr_bytes.size() == 5) {
        _prog_col = _addr_bytes[0] | (uint32_t(_addr_bytes[1]) << 8);
        _prog_page = _addr_bytes[2] | (uint32_t(_addr_bytes[3]) << 8) | (uint32_t(_addr_bytes[4]) << 16);
    }
}

void NandFlashDevice::write_data(uint8_t val) {
    if (_cmd == 0x80) {
        _prog_buf.push_back(val);
    }
}

uint8_t NandFlashDevice::read_data() {
    if (_cmd == 0x90) {
        uint8_t b = _profile.nand_id[_id_idx % _profile.nand_id.size()];
        ++_id_idx;
        return b;
    }
    if (_cmd == 0x70) {
        return 0xC0;
    }
    if (_cmd == 0x00) {
        if (_read_idx < _read_buf.size()) {
            return _read_buf[_read_idx++];
        }
        return 0xFF;
    }
    return 0xFF;
}

void NandFlashDevice::read_bulk(uint8_t* dst, size_t count) {
    if (_cmd == 0x00) {
        size_t avail = (_read_idx < _read_buf.size()) ? (_read_buf.size() - _read_idx) : 0;
        size_t copy_n = std::min(count, avail);
        if (copy_n > 0) {
            std::memcpy(dst, _read_buf.data() + _read_idx, copy_n);
            _read_idx += copy_n;
        }
        if (copy_n < count) {
            std::memset(dst + copy_n, 0xFF, count - copy_n);
        }
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        dst[i] = read_data();
    }
}

void NandFlashDevice::write_bulk(const uint8_t* src, size_t count) {
    if (_cmd == 0x80 && count > 0) {
        _prog_buf.insert(_prog_buf.end(), src, src + count);
    }
}

size_t NandFlashDevice::save_overlay(const std::wstring& path) {
    std::wstring target = path.empty() ? _profile.overlay_path : path;
    std::error_code ec;
    fs::create_directories(fs::path(target).parent_path(), ec);
    std::wstring tmp = target + L".tmp";
    FILE* fp = _wfopen(tmp.c_str(), L"wb");
    if (!fp) {
        _last_save_ok = false;
        return 0;
    }

    bool ok = true;
    auto write_all = [&](const void* buf, size_t elem_sz, size_t count) -> bool {
        if (count == 0) return true;
        return fwrite(buf, elem_sz, count, fp) == count;
    };

    uint32_t ver = OVERLAY_VERSION_V2;
    uint32_t prog_cnt = static_cast<uint32_t>(_overlay_pages.size());
    uint32_t erased_cnt = static_cast<uint32_t>(_erased_pages.size());
    ok = ok && write_all(OVERLAY_MAGIC, 1, 4);
    ok = ok && write_all(&ver, sizeof(ver), 1);
    ok = ok && write_all(&prog_cnt, sizeof(prog_cnt), 1);
    ok = ok && write_all(&erased_cnt, sizeof(erased_cnt), 1);

    std::vector<uint32_t> keys;
    keys.reserve(prog_cnt);
    for (const auto& kv : _overlay_pages) keys.push_back(kv.first);
    std::sort(keys.begin(), keys.end());
    for (uint32_t k : keys) {
        if (!ok) break;
        const auto& page = _overlay_pages.at(k);
        uint32_t len = static_cast<uint32_t>(page.size());
        ok = ok && write_all(&k, sizeof(k), 1);
        ok = ok && write_all(&len, sizeof(len), 1);
        ok = ok && write_all(page.data(), 1, len);
    }

    std::vector<uint32_t> ekeys(_erased_pages.begin(), _erased_pages.end());
    std::sort(ekeys.begin(), ekeys.end());
    if (ok && !ekeys.empty()) {
        ok = ok && write_all(ekeys.data(), sizeof(uint32_t), ekeys.size());
    }

    if (ok) ok = (fflush(fp) == 0);
    if (ok) ok = (_commit(_fileno(fp)) == 0);
    if (fclose(fp) != 0) ok = false;

    if (!ok) {
        fs::remove(fs::path(tmp), ec);
        _last_save_ok = false;
        return 0;
    }

    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(fs::path(tmp), ec);
        _last_save_ok = false;
        return 0;
    }

    _dirty_overlay = false;
    _last_save_ok = true;
    return prog_cnt;
}

size_t NandFlashDevice::load_overlay(const std::wstring& path) {
    std::wstring target = path.empty() ? _profile.overlay_path : path;
    FILE* fp = _wfopen(target.c_str(), L"rb");
    if (!fp) return 0;

    char magic[4]{};
    uint32_t ver = 0, cnt = 0;
    if (fread(magic, 1, 4, fp) != 4 || std::memcmp(magic, OVERLAY_MAGIC, 4) != 0 ||
        fread(&ver, sizeof(ver), 1, fp) != 1 || fread(&cnt, sizeof(cnt), 1, fp) != 1) {
        fclose(fp);
        return 0;
    }

    std::unordered_map<uint32_t, std::vector<uint8_t>> loaded;
    std::unordered_set<uint32_t> erased;
    bool migrated_v1 = false;

    if (ver == OVERLAY_VERSION_V1) {
        loaded.reserve(1024);
        for (uint32_t i = 0; i < cnt; ++i) {
            uint32_t p_idx = 0, len = 0;
            if (fread(&p_idx, sizeof(p_idx), 1, fp) != 1 || fread(&len, sizeof(len), 1, fp) != 1) break;
            if (len > 8192) break;
            std::vector<uint8_t> buf(len);
            if (fread(buf.data(), 1, len, fp) != len) break;
            if (is_all_ff(buf)) {
                erased.insert(p_idx);
                migrated_v1 = true;
            } else if (len == _page_size) {
                buf.resize(_full_page_size, 0xFF);
                loaded[p_idx] = std::move(buf);
            } else if (len == _full_page_size) {
                loaded[p_idx] = std::move(buf);
            }
        }
    } else if (ver == OVERLAY_VERSION_V2) {
        uint32_t erased_cnt = 0;
        if (fread(&erased_cnt, sizeof(erased_cnt), 1, fp) != 1) {
            fclose(fp);
            return 0;
        }
        loaded.reserve(cnt);
        for (uint32_t i = 0; i < cnt; ++i) {
            uint32_t p_idx = 0, len = 0;
            if (fread(&p_idx, sizeof(p_idx), 1, fp) != 1 || fread(&len, sizeof(len), 1, fp) != 1) break;
            if (len > 8192) break;
            std::vector<uint8_t> buf(len);
            if (fread(buf.data(), 1, len, fp) != len) break;
            if (len == _page_size) {
                buf.resize(_full_page_size, 0xFF);
                loaded[p_idx] = std::move(buf);
            } else if (len == _full_page_size) {
                loaded[p_idx] = std::move(buf);
            }
        }
        if (erased_cnt > 0 && erased_cnt < 2000000) {
            std::vector<uint32_t> ekeys(erased_cnt);
            size_t got = fread(ekeys.data(), sizeof(uint32_t), erased_cnt, fp);
            erased.reserve(got);
            for (size_t i = 0; i < got; ++i) erased.insert(ekeys[i]);
        }
    } else {
        fclose(fp);
        return 0;
    }

    fclose(fp);
    _overlay_pages = std::move(loaded);
    _erased_pages = std::move(erased);
    _dirty_overlay = migrated_v1;
    return _overlay_pages.size();
}

bool NandFlashDevice::reset_overlay() {
    std::error_code ec;
    fs::path p(_profile.overlay_path);
    bool exists = fs::exists(p, ec);
    if (ec) {
        _dirty_overlay = true;
        return false;
    }
    if (exists) {
        fs::remove(p, ec);
        if (ec || fs::exists(p, ec)) {
            _dirty_overlay = true;
            return false;
        }
    }
    _overlay_pages.clear();
    _erased_pages.clear();
    _dirty_overlay = false;
    return true;
}

static void write_vec(std::ostream& os, const std::vector<uint8_t>& v) {
    uint32_t n = static_cast<uint32_t>(v.size());
    os.write(reinterpret_cast<const char*>(&n), sizeof(n));
    if (n) os.write(reinterpret_cast<const char*>(v.data()), n);
}

static bool read_vec(std::istream& is, std::vector<uint8_t>& v, uint32_t max_len = 65536) {
    uint32_t n = 0;
    is.read(reinterpret_cast<char*>(&n), sizeof(n));
    if (!is || n > max_len) return false;
    v.resize(n);
    if (n) is.read(reinterpret_cast<char*>(v.data()), n);
    return bool(is);
}

void NandFlashDevice::serialize(std::ostream& os) const {
    uint32_t ov_cnt = static_cast<uint32_t>(_overlay_pages.size());
    os.write(reinterpret_cast<const char*>(&ov_cnt), sizeof(ov_cnt));
    for (const auto& kv : _overlay_pages) {
        os.write(reinterpret_cast<const char*>(&kv.first), sizeof(kv.first));
        write_vec(os, kv.second);
    }
    uint32_t er_cnt = static_cast<uint32_t>(_erased_pages.size());
    os.write(reinterpret_cast<const char*>(&er_cnt), sizeof(er_cnt));
    for (uint32_t p : _erased_pages) {
        os.write(reinterpret_cast<const char*>(&p), sizeof(p));
    }
    os.write(reinterpret_cast<const char*>(&_cmd), sizeof(_cmd));
    write_vec(os, _addr_bytes);
    os.write(reinterpret_cast<const char*>(&_id_idx), sizeof(_id_idx));
    write_vec(os, _read_buf);
    uint32_t ridx = static_cast<uint32_t>(_read_idx);
    os.write(reinterpret_cast<const char*>(&ridx), sizeof(ridx));
    os.write(reinterpret_cast<const char*>(&_prog_page), sizeof(_prog_page));
    os.write(reinterpret_cast<const char*>(&_prog_col), sizeof(_prog_col));
    write_vec(os, _prog_buf);
    os.write(reinterpret_cast<const char*>(&_read_count), sizeof(_read_count));
    os.write(reinterpret_cast<const char*>(&_write_count), sizeof(_write_count));
    os.write(reinterpret_cast<const char*>(&_erase_count), sizeof(_erase_count));
}

bool NandFlashDevice::parse_snapshot(std::istream& is,
                                     uint32_t page_size,
                                     uint32_t full_page_size,
                                     uint32_t total_pages,
                                     NandSnapshotData& out) {
    uint32_t ov_cnt = 0;
    is.read(reinterpret_cast<char*>(&ov_cnt), sizeof(ov_cnt));
    if (!is || ov_cnt > 200000) return false;
    out.overlay_pages.clear();
    out.overlay_pages.reserve(ov_cnt);
    for (uint32_t i = 0; i < ov_cnt; ++i) {
        uint32_t k = 0;
        is.read(reinterpret_cast<char*>(&k), sizeof(k));
        if (!is || k >= total_pages) return false;
        std::vector<uint8_t> page;
        if (!read_vec(is, page, full_page_size)) return false;
        if (page.size() == page_size) {
            page.resize(full_page_size, 0xFF);
        } else if (page.size() != full_page_size) {
            return false;
        }
        out.overlay_pages[k] = std::move(page);
    }

    uint32_t er_cnt = 0;
    is.read(reinterpret_cast<char*>(&er_cnt), sizeof(er_cnt));
    if (!is || er_cnt > 2000000) return false;
    out.erased_pages.clear();
    out.erased_pages.reserve(er_cnt);
    for (uint32_t i = 0; i < er_cnt; ++i) {
        uint32_t p = 0;
        is.read(reinterpret_cast<char*>(&p), sizeof(p));
        if (!is || p >= total_pages) return false;
        out.erased_pages.insert(p);
    }

    is.read(reinterpret_cast<char*>(&out.cmd), sizeof(out.cmd));
    if (!read_vec(is, out.addr_bytes, 64)) return false;
    is.read(reinterpret_cast<char*>(&out.id_idx), sizeof(out.id_idx));
    if (!read_vec(is, out.read_buf, 8192)) return false;
    uint32_t ridx = 0;
    is.read(reinterpret_cast<char*>(&ridx), sizeof(ridx));
    if (!is || ridx > out.read_buf.size()) return false;
    out.read_idx = ridx;
    is.read(reinterpret_cast<char*>(&out.prog_page), sizeof(out.prog_page));
    is.read(reinterpret_cast<char*>(&out.prog_col), sizeof(out.prog_col));
    if (!read_vec(is, out.prog_buf, 8192)) return false;
    is.read(reinterpret_cast<char*>(&out.read_count), sizeof(out.read_count));
    is.read(reinterpret_cast<char*>(&out.write_count), sizeof(out.write_count));
    is.read(reinterpret_cast<char*>(&out.erase_count), sizeof(out.erase_count));
    return bool(is);
}

void NandFlashDevice::apply_snapshot(NandSnapshotData&& data) {
    _overlay_pages = std::move(data.overlay_pages);
    _erased_pages = std::move(data.erased_pages);
    _dirty_overlay = !_overlay_pages.empty() || !_erased_pages.empty();
    _cmd = data.cmd;
    _addr_bytes = std::move(data.addr_bytes);
    _id_idx = data.id_idx;
    _read_buf = std::move(data.read_buf);
    _read_idx = data.read_idx;
    _prog_page = data.prog_page;
    _prog_col = data.prog_col;
    _prog_buf = std::move(data.prog_buf);
    _read_count = data.read_count;
    _write_count = data.write_count;
    _erase_count = data.erase_count;
}

bool NandFlashDevice::deserialize(std::istream& is) {
    NandSnapshotData tmp;
    if (!parse_snapshot(is, _page_size, _full_page_size, _total_pages, tmp)) {
        return false;
    }
    apply_snapshot(std::move(tmp));
    return true;
}
