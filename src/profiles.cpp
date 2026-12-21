#include "profiles.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace {

std::wstring g_firmware_root_override;
std::vector<FirmwareProfile> g_profiles_cache;

std::wstring get_exe_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH * 4);
    if (len == 0) return fs::current_path().wstring();
    return fs::path(buf).parent_path().wstring();
}

bool is_app_root(const fs::path& dir) {
    std::error_code ec;
    if (fs::is_regular_file(dir / L"CMakeLists.txt", ec)) return true;
    if (fs::is_regular_file(dir / L"firmware" / L"README.md", ec)) return true;
    if (fs::is_directory(dir / L"firmware", ec)) return true;
    return false;
}

std::wstring get_env_wide(const wchar_t* name) {
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return L"";
    std::wstring buf(needed, L'\0');
    DWORD got = GetEnvironmentVariableW(name, buf.data(), needed);
    if (got == 0 || got >= needed) return L"";
    buf.resize(got);
    return buf;
}

}  // namespace

std::wstring find_app_root() {
    static std::wstring cached;
    if (!cached.empty()) return cached;

    fs::path exe_dir = get_exe_dir();
    for (const fs::path& start : {fs::current_path(), exe_dir}) {
        fs::path cur = start;
        for (int i = 0; i < 6; ++i) {
            if (is_app_root(cur)) {
                cached = cur.wstring();
                return cached;
            }
            if (!cur.has_parent_path() || cur.parent_path() == cur) break;
            cur = cur.parent_path();
        }
    }
    cached = exe_dir.wstring();
    return cached;
}

void set_firmware_root(const std::wstring& dir) {
    g_firmware_root_override = dir;
    g_profiles_cache.clear();
}

std::wstring get_firmware_root() {
    if (!g_firmware_root_override.empty()) {
        return g_firmware_root_override;
    }
    std::wstring env_dir = get_env_wide(L"BESTA_FIRMWARE_DIR");
    if (!env_dir.empty()) {
        return env_dir;
    }
    return (fs::path(find_app_root()) / L"firmware").wstring();
}

std::wstring get_state_dir() {
    fs::path p = fs::path(find_app_root()) / L"state";
    std::error_code ec;
    fs::create_directories(p, ec);
    return p.wstring();
}

bool profile_files_exist(const FirmwareProfile& prof) {
    std::error_code ec;
    return fs::is_regular_file(prof.rom_path, ec) &&
           fs::is_regular_file(prof.dat_path, ec) &&
           fs::is_regular_file(prof.tail_path, ec);
}

const std::vector<FirmwareProfile>& get_all_profiles() {
    if (!g_profiles_cache.empty()) return g_profiles_cache;

    fs::path fw = fs::path(get_firmware_root());
    fs::path st = get_state_dir();

    g_profiles_cache.push_back(FirmwareProfile{
        "ba707_512m",
        L"BA707 512MB — CD-700+ (V0.37)",
        false,
        (fw / L"ba707_512m" / L"BA707_9XXX.ROM.bin").wstring(),
        (fw / L"ba707_512m" / L"BA707_9XXX.DAT.bin").wstring(),
        (fw / L"ba707_512m" / L"tail_0x15400000_end.bin").wstring(),
        (st / L"ba707_512m_overlay.bin").wstring(),
        {0xEC, 0xDC, 0x14, 0x25, 0x54},
        2048,
        0x40000,
        0x800,
        64,
        0x271464,
        824,
    });

    g_profiles_cache.push_back(FirmwareProfile{
        "ba709_512m",
        L"BA709 512MB — CD-800+ (V0.37)",
        true,
        (fw / L"ba707_512m" / L"BA707_9XXX.ROM.bin").wstring(),
        (fw / L"ba707_512m" / L"BA707_9XXX.DAT.bin").wstring(),
        (fw / L"ba707_512m" / L"tail_0x15400000_end.bin").wstring(),
        (st / L"ba709_512m_overlay.bin").wstring(),
        {0xEC, 0xDC, 0x14, 0x25, 0x54},
        2048,
        0x40000,
        0x800,
        64,
        0x271464,
        824,
    });

    g_profiles_cache.push_back(FirmwareProfile{
        "ba709_1024m",
        L"BA709 1024MB — CD-800+ (V0.02)",
        true,
        (fw / L"ba709_1024m" / L"BA707_9XXX.ROM.bin").wstring(),
        (fw / L"ba709_1024m" / L"BA707_9XXX.DAT.bin").wstring(),
        (fw / L"ba709_1024m" / L"tail_0x30200000_end.bin").wstring(),
        (st / L"ba709_1024m_overlay.bin").wstring(),
        {0xEC, 0xD3, 0x14, 0x25, 0x64},
        8192,
        0x20000,
        0x800,
        64,
        0x271644,
        824,
    });

    return g_profiles_cache;
}

const FirmwareProfile* find_profile(const std::string& key) {
    for (const auto& p : get_all_profiles()) {
        if (p.key == key) return &p;
    }
    return nullptr;
}

static uint32_t read_u32_le(const std::vector<uint8_t>& buf, size_t off) {
    if (off + 4 > buf.size()) return 0;
    uint32_t v = 0;
    std::memcpy(&v, buf.data() + off, 4);
    return v;
}

ResolvedSyscalls resolve_syscalls(const std::vector<uint8_t>& rom, const FirmwareProfile& prof) {
    ResolvedSyscalls out;
    auto fetch = [&](uint32_t idx) -> uint32_t {
        if (idx >= prof.swi_table1_count) return 0;
        uint32_t va = read_u32_le(rom, size_t(prof.swi_table1_off) + size_t(idx) * 4);
        if (va >= BESTA_SDRAM_BASE && va < BESTA_SDRAM_BASE + rom.size()) return va;
        return 0;
    };
    out.get_pen_event = fetch(0x3B);     // 0x1003b
    out.run_application_a = fetch(0x114); // 0x10114
    out.key_beep = fetch(0x2D);          // 0x1002d
    out.power_off = fetch(0x32);         // 0x10032
    return out;
}
