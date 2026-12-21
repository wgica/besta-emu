#include "profiles.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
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

std::wstring to_lower_wide(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(towlower(ch));
    });
    return s;
}

bool ends_with_w(const std::wstring& s, const std::wstring& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string wide_to_utf8_local(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide_local(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool is_ignored_firmware_candidate(const std::wstring& lower_name) {
    if (ends_with_w(lower_name, L"_overlay.bin")) return true;
    static const wchar_t* kSkipExts[] = {
        L".bst", L".png", L".jpg", L".jpeg", L".exe", L".dll",
        L".txt", L".md", L".ini", L".json", L".log", L".cfg",
        L".py", L".cpp", L".h", L".zip", L".7z", L".i64",
    };
    for (const wchar_t* ext : kSkipExts) {
        if (ends_with_w(lower_name, ext)) return true;
    }
    return false;
}

struct FileCandidate {
    fs::path path;
    std::wstring lower_name;
    uint64_t size = 0;
};

struct DetectedFirmware {
    bool found = false;
    bool is_1024m = false;
    std::wstring rom_path;
    std::wstring dat_path;
    std::wstring tail_path;
};

DetectedFirmware detect_firmware_in_single_dir(const fs::path& dir, bool want_1024m) {
    DetectedFirmware out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;

    // 1. Exact legacy 3-part names
    const wchar_t* legacy_tail = want_1024m ? L"tail_0x30200000_end.bin" : L"tail_0x15400000_end.bin";
    fs::path l_rom = dir / L"BA707_9XXX.ROM.bin";
    fs::path l_dat = dir / L"BA707_9XXX.DAT.bin";
    fs::path l_tail = dir / legacy_tail;
    if (fs::is_regular_file(l_rom, ec) && fs::is_regular_file(l_dat, ec) && fs::is_regular_file(l_tail, ec)) {
        out.found = true;
        out.is_1024m = want_1024m;
        out.rom_path = l_rom.wstring();
        out.dat_path = l_dat.wstring();
        out.tail_path = l_tail.wstring();
        return out;
    }

    // 2. Scan files in dir for flexible 3-part or single full-NAND dumps
    std::vector<FileCandidate> files;
    for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        std::error_code fe;
        if (!entry.is_regular_file(fe)) continue;
        std::wstring lname = to_lower_wide(entry.path().filename().wstring());
        if (is_ignored_firmware_candidate(lname)) continue;
        uint64_t sz = entry.file_size(fe);
        if (fe) continue;
        files.push_back(FileCandidate{entry.path(), std::move(lname), sz});
    }
    if (files.empty()) return out;

    constexpr uint64_t kMiB = 1024ULL * 1024ULL;
    constexpr uint64_t kCapThreshold = 600ULL * kMiB;

    // 2a. 3-part heuristic: ROM (1..16 MiB), DAT (>=64 MiB), tail (>=16 MiB, distinct)
    const FileCandidate* rom_c = nullptr;
    for (const auto& f : files) {
        if (f.size >= 1ULL * kMiB && f.size <= 16ULL * kMiB) {
            bool has_rom = f.lower_name.find(L"rom") != std::wstring::npos;
            if (!rom_c) {
                rom_c = &f;
            } else {
                bool prev_rom = rom_c->lower_name.find(L"rom") != std::wstring::npos;
                if ((has_rom && !prev_rom) || (has_rom == prev_rom && f.size > rom_c->size)) {
                    rom_c = &f;
                }
            }
        }
    }

    const FileCandidate* dat_c = nullptr;
    for (const auto& f : files) {
        if (&f == rom_c || f.size < 64ULL * kMiB) continue;
        bool has_dat = f.lower_name.find(L"dat") != std::wstring::npos;
        if (!dat_c) {
            dat_c = &f;
        } else {
            bool prev_dat = dat_c->lower_name.find(L"dat") != std::wstring::npos;
            if ((has_dat && !prev_dat) || (has_dat == prev_dat && f.size > dat_c->size)) {
                dat_c = &f;
            }
        }
    }

    const FileCandidate* tail_c = nullptr;
    for (const auto& f : files) {
        if (&f == rom_c || &f == dat_c || f.size < 16ULL * kMiB) continue;
        bool has_tail = f.lower_name.find(L"tail") != std::wstring::npos;
        if (!tail_c) {
            tail_c = &f;
        } else {
            bool prev_tail = tail_c->lower_name.find(L"tail") != std::wstring::npos;
            if ((has_tail && !prev_tail) || (has_tail == prev_tail && f.size > tail_c->size)) {
                tail_c = &f;
            }
        }
    }

    if (rom_c && dat_c && tail_c) {
        uint64_t total = rom_c->size + dat_c->size + tail_c->size;
        bool is_1024m = (total > kCapThreshold);
        if (is_1024m == want_1024m) {
            out.found = true;
            out.is_1024m = is_1024m;
            out.rom_path = rom_c->path.wstring();
            out.dat_path = dat_c->path.wstring();
            out.tail_path = tail_c->path.wstring();
            return out;
        }
    }

    // 2b. Single full-NAND dump heuristic (>=256 MiB)
    const FileCandidate* full_c = nullptr;
    for (const auto& f : files) {
        if (f.size >= 256ULL * kMiB) {
            if (!full_c || f.size > full_c->size) {
                full_c = &f;
            }
        }
    }
    if (full_c) {
        bool is_1024m = (full_c->size > kCapThreshold);
        if (is_1024m == want_1024m) {
            out.found = true;
            out.is_1024m = is_1024m;
            out.rom_path = full_c->path.wstring();
            out.dat_path.clear();
            out.tail_path.clear();
            return out;
        }
    }

    return out;
}

DetectedFirmware discover_firmware_for_capacity(const fs::path& fw_root, bool want_1024m) {
    // 1. Preferred subfolder
    fs::path preferred = fw_root / (want_1024m ? L"ba709_1024m" : L"ba707_512m");
    DetectedFirmware hit = detect_firmware_in_single_dir(preferred, want_1024m);
    if (hit.found) return hit;

    // 2. fw_root itself (flat folder)
    hit = detect_firmware_in_single_dir(fw_root, want_1024m);
    if (hit.found) return hit;

    // 3. Any immediate subdirectory of fw_root
    std::error_code ec;
    if (fs::is_directory(fw_root, ec)) {
        for (const auto& entry : fs::directory_iterator(fw_root, fs::directory_options::skip_permission_denied, ec)) {
            std::error_code de;
            if (!entry.is_directory(de)) continue;
            if (entry.path() == preferred) continue;
            hit = detect_firmware_in_single_dir(entry.path(), want_1024m);
            if (hit.found) return hit;
        }
    }
    return DetectedFirmware{};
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

void save_firmware_root_setting(const std::wstring& dir) {
    fs::path cfg = fs::path(get_state_dir()) / L"firmware_dir.txt";
    FILE* fp = _wfopen(cfg.c_str(), L"wb");
    if (!fp) return;
    std::string utf8 = wide_to_utf8_local(dir);
    fwrite(utf8.data(), 1, utf8.size(), fp);
    fclose(fp);
}

std::wstring load_firmware_root_setting() {
    fs::path cfg = fs::path(get_state_dir()) / L"firmware_dir.txt";
    std::error_code ec;
    if (!fs::is_regular_file(cfg, ec)) return L"";
    FILE* fp = _wfopen(cfg.c_str(), L"rb");
    if (!fp) return L"";
    std::string buf;
    char tmp[512];
    size_t n = 0;
    while ((n = fread(tmp, 1, sizeof(tmp), fp)) > 0) {
        buf.append(tmp, n);
    }
    fclose(fp);
    while (!buf.empty() && (buf.back() == '\r' || buf.back() == '\n' || buf.back() == ' ' || buf.back() == '\t')) {
        buf.pop_back();
    }
    return utf8_to_wide_local(buf);
}

std::wstring get_firmware_root() {
    if (!g_firmware_root_override.empty()) {
        return g_firmware_root_override;
    }
    std::wstring env_dir = get_env_wide(L"BESTA_FIRMWARE_DIR");
    if (!env_dir.empty()) {
        return env_dir;
    }
    std::wstring saved = load_firmware_root_setting();
    std::error_code ec;
    if (!saved.empty() && fs::is_directory(saved, ec)) {
        return saved;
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
    if (prof.dat_path.empty() && prof.tail_path.empty()) {
        return !prof.rom_path.empty() && fs::is_regular_file(prof.rom_path, ec);
    }
    return fs::is_regular_file(prof.rom_path, ec) &&
           fs::is_regular_file(prof.dat_path, ec) &&
           fs::is_regular_file(prof.tail_path, ec);
}

const std::vector<FirmwareProfile>& get_all_profiles() {
    if (!g_profiles_cache.empty()) return g_profiles_cache;

    fs::path fw = fs::path(get_firmware_root());
    fs::path st = get_state_dir();

    DetectedFirmware d512 = discover_firmware_for_capacity(fw, false);
    DetectedFirmware d1024 = discover_firmware_for_capacity(fw, true);

    std::wstring rom512 = d512.found ? d512.rom_path : (fw / L"ba707_512m" / L"BA707_9XXX.ROM.bin").wstring();
    std::wstring dat512 = d512.found ? d512.dat_path : (fw / L"ba707_512m" / L"BA707_9XXX.DAT.bin").wstring();
    std::wstring tail512 = d512.found ? d512.tail_path : (fw / L"ba707_512m" / L"tail_0x15400000_end.bin").wstring();

    std::wstring rom1024 = d1024.found ? d1024.rom_path : (fw / L"ba709_1024m" / L"BA707_9XXX.ROM.bin").wstring();
    std::wstring dat1024 = d1024.found ? d1024.dat_path : (fw / L"ba709_1024m" / L"BA707_9XXX.DAT.bin").wstring();
    std::wstring tail1024 = d1024.found ? d1024.tail_path : (fw / L"ba709_1024m" / L"tail_0x30200000_end.bin").wstring();

    g_profiles_cache.push_back(FirmwareProfile{
        "ba707_512m",
        L"BA707 512MB — CD-700+ (V0.37)",
        false,
        rom512,
        dat512,
        tail512,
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
        rom512,
        dat512,
        tail512,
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
        rom1024,
        dat1024,
        tail1024,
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
    out.get_pen_event = fetch(0x3B);      // 0x1003b
    out.run_application_a = fetch(0x114); // 0x10114
    out.key_beep = fetch(0x2D);           // 0x1002d
    out.power_off = fetch(0x32);          // 0x10032
    return out;
}
