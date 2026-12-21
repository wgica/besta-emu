#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

inline constexpr uint32_t BESTA_SDRAM_BASE = 0x30000000u;
inline constexpr uint32_t BESTA_SDRAM_SIZE = 0x01000000u;  // 16 MiB

struct FirmwareProfile {
    std::string key;
    std::wstring label;
    bool gpb10_high = false;  // false -> CD-700+ (BA707), true -> CD-800+ (BA709)
    std::wstring rom_path;
    std::wstring dat_path;
    std::wstring tail_path;
    std::wstring overlay_path;
    std::array<uint8_t, 5> nand_id{};
    uint32_t total_blocks = 2048;
    uint32_t block_size = 0x40000;
    uint32_t page_size = 0x800;
    uint32_t oob_size = 64;
    uint32_t swi_table1_off = 0x271464;
    uint32_t swi_table1_count = 824;
};

struct ResolvedSyscalls {
    uint32_t get_pen_event = 0;     // SWI 0x1003b
    uint32_t run_application_a = 0; // SWI 0x10114
    uint32_t key_beep = 0;          // SWI 0x1002d
    uint32_t power_off = 0;         // SWI 0x10032
};

std::wstring find_app_root();
void set_firmware_root(const std::wstring& dir);
std::wstring get_firmware_root();
void save_firmware_root_setting(const std::wstring& dir);
std::wstring load_firmware_root_setting();
std::wstring get_state_dir();
bool profile_files_exist(const FirmwareProfile& prof);
const std::vector<FirmwareProfile>& get_all_profiles();
const FirmwareProfile* find_profile(const std::string& key);
ResolvedSyscalls resolve_syscalls(const std::vector<uint8_t>& rom, const FirmwareProfile& prof);
