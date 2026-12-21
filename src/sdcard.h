#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class VirtualSDCard {
public:
    static constexpr uint32_t SECTOR_SIZE = 512;

    struct FileExtent {
        uint32_t start_lba = 0;
        uint32_t end_lba = 0;  // exclusive
        std::wstring host_path;
        uint64_t file_size = 0;
    };

    static std::unique_ptr<VirtualSDCard> from_directory(const std::wstring& host_dir, uint32_t min_size_mb = 18);

    void read_sectors(uint32_t lba, uint32_t count, uint8_t* out);
    void write_sectors(uint32_t lba, const uint8_t* data, uint32_t count);
    bool read_root_file(const std::string& dos_name_83, std::vector<uint8_t>& out);

    const std::wstring& host_dir() const { return _host_dir; }
    const std::vector<std::wstring>& files() const { return _files; }
    uint32_t total_sectors() const { return _total_sectors; }
    uint64_t size_bytes() const { return uint64_t(_total_sectors) * SECTOR_SIZE; }
    uint64_t read_sectors_count() const { return _read_sectors_count; }
    uint64_t write_sectors_count() const { return _write_sectors_count; }
    const std::vector<FileExtent>& extents() const { return _extents; }

private:
    void read_single_sector(uint32_t lba, uint8_t* out);

    std::vector<uint8_t> _header_img;
    uint32_t _header_sectors = 0;
    std::unordered_map<uint32_t, std::vector<uint8_t>> _dir_sectors;
    std::vector<FileExtent> _extents;
    std::unordered_map<uint32_t, std::vector<uint8_t>> _dirty_sectors;

    std::wstring _host_dir;
    std::vector<std::wstring> _files;
    uint32_t _total_sectors = 0;
    uint64_t _read_sectors_count = 0;
    uint64_t _write_sectors_count = 0;
};
