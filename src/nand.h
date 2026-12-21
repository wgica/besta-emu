#pragma once

#include "profiles.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <iosfwd>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class NandFlashDevice {
public:
    explicit NandFlashDevice(const FirmwareProfile& profile, bool enable_overlay_persistence = true);
    ~NandFlashDevice();

    NandFlashDevice(const NandFlashDevice&) = delete;
    NandFlashDevice& operator=(const NandFlashDevice&) = delete;

    void close();

    void write_cle(uint8_t val);
    void write_ale(uint8_t val);
    void write_data(uint8_t val);
    uint8_t read_data();

    void read_bulk(uint8_t* dst, size_t count);
    void write_bulk(const uint8_t* src, size_t count);

    void read_page_full(uint32_t page_idx, uint8_t* out_full) const;
    size_t save_overlay(const std::wstring& path = L"");
    size_t load_overlay(const std::wstring& path = L"");
    bool reset_overlay();

    const std::vector<uint8_t>& rom_bytes() const { return _rom_bytes; }
    const FirmwareProfile& profile() const { return _profile; }
    uint8_t current_cmd() const { return _cmd; }
    uint64_t read_count() const { return _read_count; }
    uint64_t write_count() const { return _write_count; }
    uint64_t erase_count() const { return _erase_count; }
    size_t overlay_page_count() const { return _overlay_pages.size(); }
    uint32_t total_pages() const { return _total_pages; }
    bool dirty_overlay() const { return _dirty_overlay; }
    bool last_save_ok() const { return _last_save_ok; }

    struct NandSnapshotData {
        std::unordered_map<uint32_t, std::vector<uint8_t>> overlay_pages;
        std::unordered_set<uint32_t> erased_pages;
        uint8_t cmd = 0xFF;
        std::vector<uint8_t> addr_bytes;
        uint32_t id_idx = 0;
        std::vector<uint8_t> read_buf;
        size_t read_idx = 0;
        uint32_t prog_page = 0;
        uint32_t prog_col = 0;
        std::vector<uint8_t> prog_buf;
        uint64_t read_count = 0;
        uint64_t write_count = 0;
        uint64_t erase_count = 0;
    };

    static bool parse_snapshot(std::istream& is,
                               uint32_t page_size,
                               uint32_t full_page_size,
                               uint32_t total_pages,
                               NandSnapshotData& out);
    void apply_snapshot(NandSnapshotData&& data);

    void serialize(std::ostream& os) const;
    bool deserialize(std::istream& is);

private:
    void build_bfx_table();
    void read_backing_page(uint32_t page_idx, uint8_t* out_main) const;

    FirmwareProfile _profile;
    bool _enable_overlay_persistence = true;

    uint32_t _page_size = 2048;
    uint32_t _block_size = 0x40000;
    uint32_t _pages_per_block = 128;
    uint32_t _oob_size = 64;
    uint32_t _full_page_size = 2112;
    uint32_t _total_pages = 0;
    uint64_t _reserved_bytes = 0x40000;

    std::vector<uint8_t> _rom_bytes;
    std::vector<uint8_t> _bfx_table;
    mutable FILE* _dat_fp = nullptr;
    mutable FILE* _tail_fp = nullptr;
    uint64_t _dat_base_off = 0;
    uint64_t _dat_size = 0;
    uint64_t _tail_size = 0;

    std::unordered_map<uint32_t, std::vector<uint8_t>> _overlay_pages;
    std::unordered_set<uint32_t> _erased_pages;
    bool _dirty_overlay = false;
    bool _last_save_ok = true;

    uint8_t _cmd = 0xFF;
    std::vector<uint8_t> _addr_bytes;
    uint32_t _id_idx = 0;
    std::vector<uint8_t> _read_buf;
    size_t _read_idx = 0;
    uint32_t _prog_page = 0;
    uint32_t _prog_col = 0;
    std::vector<uint8_t> _prog_buf;

    uint64_t _read_count = 0;
    uint64_t _write_count = 0;
    uint64_t _erase_count = 0;
};
