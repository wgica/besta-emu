#include "unicorn_loader.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

static std::wstring get_exe_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH * 4);
    if (len == 0) return L".";
    return fs::path(buf).parent_path().wstring();
}

bool UnicornApi::load(std::string& err_out) {
    if (module_handle) return true;

    std::vector<fs::path> candidates;
    fs::path exe_dir = get_exe_dir();
    candidates.push_back(exe_dir / L"unicorn.dll");

    // Check UNICORN_ROOT environment variable if set
    wchar_t env_buf[MAX_PATH * 4]{};
    DWORD env_len = GetEnvironmentVariableW(L"UNICORN_ROOT", env_buf, MAX_PATH * 4);
    if (env_len > 0 && env_len < MAX_PATH * 4) {
        fs::path uc_root(env_buf);
        candidates.push_back(uc_root / L"lib" / L"unicorn.dll");
        candidates.push_back(uc_root / L"unicorn.dll");
    }

    // Walk up looking for third_party/unicorn/lib/unicorn.dll from exe_dir and cwd
    for (const fs::path& start : {exe_dir, fs::current_path()}) {
        fs::path cur = start;
        for (int i = 0; i < 6; ++i) {
            candidates.push_back(cur / L"third_party" / L"unicorn" / L"lib" / L"unicorn.dll");
            if (!cur.has_parent_path() || cur.parent_path() == cur) break;
            cur = cur.parent_path();
        }
    }

    HMODULE mod = nullptr;
    for (const auto& p : candidates) {
        std::error_code ec;
        if (fs::exists(p, ec)) {
            mod = LoadLibraryW(p.c_str());
            if (mod) {
                loaded_path = p.wstring();
                break;
            }
        }
    }
    if (!mod) {
        mod = LoadLibraryW(L"unicorn.dll");
        if (mod) loaded_path = L"unicorn.dll";
    }
    if (!mod) {
        err_out = "Failed to locate or load unicorn.dll (error " + std::to_string(GetLastError()) + ")";
        return false;
    }

    auto resolve = [&](auto& dst, const char* name) -> bool {
        FARPROC proc = GetProcAddress(mod, name);
        if (!proc) {
            err_out = std::string("unicorn.dll missing required symbol: ") + name;
            return false;
        }
        dst = reinterpret_cast<std::decay_t<decltype(dst)>>(proc);
        return true;
    };

    bool ok = true;
    ok = ok && resolve(version, "uc_version");
    ok = ok && resolve(strerror, "uc_strerror");
    ok = ok && resolve(open, "uc_open");
    ok = ok && resolve(close, "uc_close");
    ok = ok && resolve(emu_start, "uc_emu_start");
    ok = ok && resolve(emu_stop, "uc_emu_stop");
    ok = ok && resolve(mem_map, "uc_mem_map");
    ok = ok && resolve(mem_map_ptr, "uc_mem_map_ptr");
    ok = ok && resolve(mmio_map, "uc_mmio_map");
    ok = ok && resolve(mem_read, "uc_mem_read");
    ok = ok && resolve(mem_write, "uc_mem_write");
    ok = ok && resolve(reg_read, "uc_reg_read");
    ok = ok && resolve(reg_write, "uc_reg_write");
    ok = ok && resolve(hook_add, "uc_hook_add");

    if (!ok) {
        FreeLibrary(mod);
        return false;
    }

    unsigned major = 0, minor = 0;
    version(&major, &minor);
    if (major < 2) {
        err_out = "Unsupported unicorn.dll version " + std::to_string(major) + "." + std::to_string(minor) +
                  " (requires >= 2.0)";
        FreeLibrary(mod);
        return false;
    }

    module_handle = mod;
    return true;
}

UnicornApi& get_unicorn_api() {
    static UnicornApi api;
    return api;
}
