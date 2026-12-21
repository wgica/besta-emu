#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>

#include "input.h"
#include "lcd.h"
#include "machine.h"
#include "profiles.h"
#include "sdcard.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

static std::string file_sha256_hex(const std::wstring& path) {
    FILE* fp = _wfopen(path.c_str(), L"rb");
    if (!fp) return "";
    HCRYPTPROV hProv = 0;
    HCRYPTHASH hHash = 0;
    if (!CryptAcquireContextW(&hProv, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) ||
        !CryptCreateHash(hProv, CALG_SHA_256, 0, 0, &hHash)) {
        fclose(fp);
        return "";
    }
    std::vector<uint8_t> buf(1 << 20);
    while (true) {
        size_t n = fread(buf.data(), 1, buf.size(), fp);
        if (n == 0) break;
        CryptHashData(hHash, buf.data(), static_cast<DWORD>(n), 0);
    }
    fclose(fp);

    DWORD hash_len = 32;
    uint8_t hash[32]{};
    CryptGetHashParam(hHash, HP_HASHVAL, hash, &hash_len, 0);
    CryptDestroyHash(hHash);
    CryptReleaseContext(hProv, 0);

    static const char kHex[] = "0123456789abcdef";
    std::string out(64, '\0');
    for (int i = 0; i < 32; ++i) {
        out[i * 2] = kHex[hash[i] >> 4];
        out[i * 2 + 1] = kHex[hash[i] & 0xF];
    }
    return out;
}

#define CHECK(cond, msg)                                                                 \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__);                    \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::wstring fw_dir;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--firmware-dir" && i + 1 < argc) {
            int n = MultiByteToWideChar(CP_UTF8, 0, argv[++i], -1, nullptr, 0);
            if (n > 1) {
                fw_dir.resize(static_cast<size_t>(n - 1));
                MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, fw_dir.data(), n);
            }
        }
    }
    if (!fw_dir.empty()) {
        set_firmware_root(fw_dir);
    }

    std::wstring st = get_state_dir();

    // 0a. Check PC keyboard direct mapping (1-0, -/=, `/Ctrl+Space, punctuation)
    CHECK(InputController::map_pc_key('A', false, false) == 'A', "map_pc_key A");
    CHECK(InputController::map_pc_key('1', false, false) == '1', "map_pc_key 1");
    CHECK(InputController::map_pc_key(VK_OEM_MINUS, false, false) == bkey::KEY_MENU, "map_pc_key - -> KEY_MENU (cand I)");
    CHECK(InputController::map_pc_key(VK_OEM_MINUS, true, false) == '-', "map_pc_key Shift+- -> '-'");
    CHECK(InputController::map_pc_key(VK_OEM_PLUS, false, false) == bkey::KEY_FONT, "map_pc_key = -> KEY_FONT (cand II)");
    CHECK(InputController::map_pc_key(VK_OEM_3, false, false) == bkey::KEY_IME, "map_pc_key ` -> KEY_IME");
    CHECK(InputController::map_pc_key(VK_SPACE, false, true) == bkey::KEY_IME, "map_pc_key Ctrl+Space -> KEY_IME");
    CHECK(InputController::map_pc_key(VK_OEM_2, true, false) == '?', "map_pc_key Shift+/ -> ?");
    CHECK(InputController::map_pc_key(VK_BACK, false, false) == bkey::KEY_DEL, "map_pc_key Backspace -> KEY_DEL");
    CHECK(InputController::map_pc_key(VK_RETURN, false, false) == bkey::KEY_ENTER, "map_pc_key Enter -> KEY_ENTER");
    printf("[PASS] Direct PC keyboard mapping checks passed\n");

    // 0b. Firmware-independent VirtualSDCard FAT16 smoke test
    {
        fs::path sd_dir = fs::path(st) / L"_test_sd";
        std::error_code tec;
        fs::remove_all(sd_dir, tec);
        fs::create_directories(sd_dir, tec);
        FILE* fp = _wfopen((sd_dir / L"HELLO.TXT").c_str(), L"wb");
        CHECK(fp != nullptr, "create sample SD file");
        const char msg[] = "hello besta-emu";
        fwrite(msg, 1, sizeof(msg) - 1, fp);
        fclose(fp);
        auto sd = VirtualSDCard::from_directory(sd_dir.wstring());
        uint8_t bpb[512]{};
        sd->read_sectors(0, 1, bpb);
        CHECK(bpb[510] == 0x55 && bpb[511] == 0xAA, "FAT16 BPB magic");
        fs::remove_all(sd_dir, tec);
        printf("[PASS] VirtualSDCard FAT16 smoke test passed\n");
    }

    // 0c. Check firmware availability before running full-system integration tests
    const auto* p707 = find_profile("ba707_512m");
    const auto* p709 = find_profile("ba709_1024m");
    CHECK(p707 && p709, "profiles present");
    if (!profile_files_exist(*p707) || !profile_files_exist(*p709)) {
        printf("[SKIP] Firmware files not found in %ls; skipping full-system integration tests.\n",
               get_firmware_root().c_str());
        printf("[PASS] ALL FIRMWARE-INDEPENDENT UNIT TESTS PASSED!\n");
        return 0;
    }

    std::string h707 = file_sha256_hex(p707->rom_path);
    std::string h709 = file_sha256_hex(p709->rom_path);
    CHECK(!h707.empty(), "ba707 ROM readable");
    CHECK(!h709.empty(), "ba709 ROM readable");
    printf("[PASS] Firmware ROM SHA-256 recorded for read-only verification\n");

    // 1. 400-slice benchmark (compare vs Python 5.35s / 1.94s)
    {
        BestaMachine m("ba707_512m", false, false);
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 400; ++i) {
            CHECK(m.step_slice(), m.halted_error().c_str());
        }
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double slice_mips = (static_cast<double>(m.total_insns()) / (ms / 1000.0)) / 1e6;
        printf("[BENCH] C++ Turbo JIT 400 boot slices: %.1f ms (%.3f s, %.1f MIPS) | gram_writes=%llu | wfi=%d\n",
               ms, ms / 1000.0, slice_mips, static_cast<unsigned long long>(m.lcd().gram_writes()),
               m.last_slice_wfi() ? 1 : 0);
        CHECK(m.unmapped_fault_count() == 0, "0 unmapped faults in 400 slices");
        CHECK(ms < 250.0, "Turbo JIT 400 boot slices < 250 ms");

        // Complete setup to desktop + launch ECDICT + lookup HELLO
        std::atomic<bool> cancel{false};
        auto tb0 = std::chrono::steady_clock::now();
        m.run_quick_setup(cancel);
        auto tb1 = std::chrono::steady_clock::now();
        double boot_s = std::chrono::duration<double>(tb1 - tb0).count();
        CHECK(m.halted_error().empty(), m.halted_error().c_str());
        uint32_t model_flag = m.read_ram_u32(0x303EAC00u) >> 16;
        double boot_mips = (static_cast<double>(m.total_insns()) / boot_s) / 1e6;
        printf("[PASS] BA707 (CD-700+) full cold-boot+format->desktop in %.2f s (%.1f MIPS) | model_flag=%u | SWI=%llu\n",
               boot_s, boot_mips, model_flag, static_cast<unsigned long long>(m.swi_count()));
        CHECK(boot_s < 6.0, "Turbo JIT BA707 cold boot < 6.0 s");
        CHECK(model_flag == 0, "BA707 model_flag == 0 (CD-700+)");
        CHECK(m.unmapped_fault_count() == 0, "BA707 0 unmapped faults");
        CHECK(m.paced_insns() > m.total_insns(), "LCD/NAND bus wait-state cycles tracked in paced_insns");
        CHECK(m.step_slice(20000, false), m.halted_error().c_str());  // drain any pending IRQ/ISR
        uint64_t irq_before = m.irq_count();
        uint32_t tick_before = m.get_tick_count();
        CHECK(m.step_slice(20000, false), m.halted_error().c_str());
        CHECK(m.irq_count() == irq_before && m.get_tick_count() == tick_before, "step_slice(20000, false) decouples Timer0 IRQ");
        m.lcd().save_png((fs::path(st) / L"cpp_v037_desktop.png").wstring());

        // Real-hardware W55PA71 calibration & binary RTC verification
        CHECK(m.periph().read_reg(0xFFF00000u) == 0x01550071u, "W55PA71 PDID == 0x01550071");
        m.periph().write_reg(0xFFF00000u, 4, 0u);
        CHECK(m.periph().read_reg(0xFFF00000u) == 0x01550071u, "W55PA71 PDID read-only after write");
        CHECK(m.periph().read_reg(0xFFF0000Cu) == 0x00004F42u, "W55PA71 USB PLLCON == 0x4F42");
        CHECK((m.periph().read_reg(0xFFF81000u) & 0x02000000u) != 0u, "Timer0 CACT bit set");
        CHECK(m.periph().read_reg(0xFFF87000u) == 0x00010002u, "RTC control == 0x00010002");

        uint32_t base_days = m.read_ram_u32(0x303EABF8u);
        CHECK(base_days > 730000u && base_days < 750000u, "Cold-boot RTC synced to host year (not 2088)");
        uint32_t rtc_s0 = m.periph().read_reg(0xFFF8700Cu);
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        uint32_t rtc_s1 = m.periph().read_reg(0xFFF8700Cu);
        CHECK(rtc_s1 >= rtc_s0 + 1u, "Live binary RTC seconds counter advances");
        printf("[PASS] W55PA71 hw regs + host RTC sync (base_days=%u, rtc %u->%u s) verified\n",
               base_days, rtc_s0, rtc_s1);

        // Save-state / load-state test at desktop!
        std::wstring snap = (fs::path(st) / L"test_v037_desktop.bst").wstring();
        std::wstring ov_tmp = (fs::path(st) / L"test_v037_overlay.bin").wstring();
        m.nand().save_overlay(ov_tmp);
        uint64_t ov_sz = fs::file_size(fs::path(ov_tmp));
        CHECK(ov_sz < 6 * 1024 * 1024, "Compact BSTO v2 overlay < 6 MiB");

        std::string serr;
        auto ts0 = std::chrono::steady_clock::now();
        CHECK(m.save_state(snap, serr), serr.c_str());
        auto ts1 = std::chrono::steady_clock::now();
        uint64_t snap_sz = fs::file_size(fs::path(snap));
        CHECK(snap_sz < 25 * 1024 * 1024, "Compact snapshot < 25 MiB");

        m.reset("ba709_1024m");  // reset to DIFFERENT profile first, then load snapshot back!
        auto tl0 = std::chrono::steady_clock::now();
        CHECK(m.load_state(snap, serr), serr.c_str());
        auto tl1 = std::chrono::steady_clock::now();
        printf("[PASS] Compact overlay=%.1f KB | Save-State %.1f MB (%.1f ms) / Load-State cross-profile (%.1f ms)\n",
               ov_sz / 1024.0, snap_sz / (1024.0 * 1024.0),
               std::chrono::duration<double, std::milli>(ts1 - ts0).count(),
               std::chrono::duration<double, std::milli>(tl1 - tl0).count());
        fs::remove(fs::path(ov_tmp));

        // After load_state, launch ECDICT + search HELLO!
        m.input().tap(195, 75);
        for (int i = 0; i < 2000; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        for (char c : std::string("HELLO")) {
            m.input().key_press(static_cast<uint32_t>(c));
            for (int i = 0; i < 80; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        }
        m.input().key_press(bkey::KEY_ENTER);
        for (int i = 0; i < 1500; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        bool found_ecdict = false;
        for (const auto& a : m.launched_apps()) {
            if (a.find("ECDICT") != std::string::npos) found_ecdict = true;
        }
        if (!found_ecdict) {
            printf("  apps after load_state (%zu): pc=%#010x swi=%llu irq=%llu\n",
                   m.launched_apps().size(), m.pc(),
                   static_cast<unsigned long long>(m.swi_count()),
                   static_cast<unsigned long long>(m.irq_count()));
            for (const auto& a : m.launched_apps()) printf("    app: %s\n", a.c_str());
        }
        CHECK(found_ecdict, "ECDICT launched after load_state");
        CHECK(m.unmapped_fault_count() == 0, "0 unmapped faults after load_state + ECDICT");
        m.lcd().save_png((fs::path(st) / L"cpp_v037_hello.png").wstring());
        fs::remove(fs::path(snap));
    }

    // 2. Test BA709 1024MB (GPB10 = 1 -> real CD-800+!)
    {
        BestaMachine m("ba709_1024m", false, false);
        for (int i = 0; i < 800; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        m.lcd().save_png((fs::path(st) / L"cpp_cd800_splash.png").wstring());

        std::atomic<bool> cancel{false};
        auto t0 = std::chrono::steady_clock::now();
        m.run_quick_setup(cancel);
        auto t1 = std::chrono::steady_clock::now();
        uint32_t model_flag = m.read_ram_u32(0x303EAC00u) >> 16;
        size_t uniq = 0, nonw = 0;
        m.lcd().pixel_stats(uniq, nonw);
        printf("[PASS] BA709 1024MB (CD-800+ GPB10=1) booted in %.2f s | model_flag=%u | uniq=%zu non_white=%zu\n",
               std::chrono::duration<double>(t1 - t0).count(), model_flag, uniq, nonw);
        m.lcd().save_png((fs::path(st) / L"cpp_cd800_desktop.png").wstring());
        if (!(uniq > 20 && nonw > 10000)) {
            printf("  [DIAG] BA709 1024MB pc=%#010x swi=%llu irq=%llu last_app=%s\n",
                   m.pc(), static_cast<unsigned long long>(m.swi_count()),
                   static_cast<unsigned long long>(m.irq_count()), m.last_app().c_str());
        }
        CHECK(model_flag == 1, "BA709 model_flag == 1 (CD-800+)");
        CHECK(uniq > 20 && nonw > 10000, "CD-800+ desktop rendered");
        CHECK(m.unmapped_fault_count() == 0, "CD-800+ 0 unmapped faults");
    }

    // 2b. Test BA709 512MB (V0.37 GPB10 = 1) + Auto-Power-Off non-freeze test
    {
        BestaMachine m("ba709_512m", false, false);
        CHECK(m.syscalls().power_off == 0x30003F68u, "BA709_512M PowerOff SWI 0x10032 resolved");
        std::atomic<bool> cancel{false};
        m.run_quick_setup(cancel);
        uint32_t model_flag = m.read_ram_u32(0x303EAC00u) >> 16;
        CHECK(model_flag == 1, "BA709_512M model_flag == 1 (CD-800+)");
        m.lcd().save_png((fs::path(st) / L"cpp_ba709_512m_desktop.png").wstring());
        printf("[INFO] BA709_512M after quick_setup: apps=%zu last=%s\n",
               m.launched_apps().size(), m.last_app().c_str());

        // Verify right-bezel touch hotkey (0xF2 -> 牛津) launches OXDICT.ROM, and 跳出 (0x01) exits cleanly
        m.input().key_press(bkey::KEY_APP_DICT_EN_OXFORD);
        for (int i = 0; i < 2500; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        bool found_oxford = false;
        for (const auto& a : m.launched_apps()) {
            if (a.find("OXDICT") != std::string::npos) found_oxford = true;
        }
        if (!found_oxford) {
            printf("  [DIAG] apps (%zu) pc=%#010x swi=%llu irq=%llu:\n",
                   m.launched_apps().size(), m.pc(),
                   static_cast<unsigned long long>(m.swi_count()),
                   static_cast<unsigned long long>(m.irq_count()));
            for (const auto& a : m.launched_apps()) printf("    app: %s\n", a.c_str());
        }
        CHECK(found_oxford, "Right-bezel Oxford touch key (0xF2) launched OXDICT.ROM");
        m.input().key_press(bkey::KEY_ESC);
        for (int i = 0; i < 400; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        CHECK(m.unmapped_fault_count() == 0, "0 unmapped faults after bezel hotkeys");
        printf("[PASS] Touch bezel hotkey 0xF2 (OXDICT.ROM) + 0x01 (ESC) verified on BA709_512M\n");

        // Verify hardware touch ADC + handwriting IME on BA709_512M (CD-800+)
        {
            CHECK(m.read_ram_u32(m.input().pen_struct_va() + 0x18u) != 0u, "CD-800+ TpTask active");
            m.input().key_press(bkey::KEY_APP_TRANSLATOR_ZH_EN);
            for (int i = 0; i < 2500; ++i) CHECK(m.step_slice(), m.halted_error().c_str());

            // Tap the bottom-right handwriting stylus button via hardware Touch ADC + IRQ 9
            m.input().tap(306, 228);
            for (int i = 0; i < 1000; ++i) CHECK(m.step_slice(), m.halted_error().c_str());

            uint32_t ime_flag = (m.read_ram_u32(0x3038A838u + 4u) >> 16) & 0xFFFFu;
            printf("[INFO] BA709_512M handwriting IME state [0x3038A838+6]=%u last_app=%s\n",
                   ime_flag, m.last_app().c_str());
            if (ime_flag != 1u) {
                m.lcd().save_png((fs::path(st) / L"cpp_cd800_handwriting_diag.png").wstring());
            }
            CHECK(ime_flag == 1u, "Handwriting IME active on CD-800+");

            std::vector<uint32_t> before_px(BESTA_LCD_PIXELS);
            m.lcd().snapshot_bgra(before_px.data());

            // Draw a horizontal stroke ("一") inside handwriting Box 1 (x=123..219, y=113..239)
            m.input().pen_down(135, 175);
            for (int i = 0; i < 40; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
            for (int x = 150; x <= 210; x += 15) {
                m.input().pen_move(x, 175);
                for (int i = 0; i < 30; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
            }
            m.lcd().save_png((fs::path(st) / L"cpp_cd800_handwriting_ink.png").wstring());
            m.input().pen_up(210, 175);
            for (int i = 0; i < 2500; ++i) CHECK(m.step_slice(), m.halted_error().c_str());

            std::vector<uint32_t> after_px(BESTA_LCD_PIXELS);
            m.lcd().snapshot_bgra(after_px.data());
            size_t changed_px = 0;
            for (size_t i = 0; i < BESTA_LCD_PIXELS; ++i) {
                if (before_px[i] != after_px[i]) ++changed_px;
            }
            m.lcd().save_png((fs::path(st) / L"cpp_cd800_handwriting.png").wstring());
            printf("[PASS] BA709_512M handwriting stroke: changed_px=%zu | sample_reads=%u | irq=%llu\n",
                   changed_px, m.periph().touch_sample_reads, static_cast<unsigned long long>(m.irq_count()));
            CHECK(changed_px > 50, "Handwriting stroke / recognition rendered on LCD");
            CHECK(!m.periph().touch_pen_down, "Touch pen cleanly released after stroke");
            CHECK(m.unmapped_fault_count() == 0, "0 unmapped faults during handwriting");

            m.input().key_press(bkey::KEY_ESC);
            for (int i = 0; i < 400; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
            m.input().key_press(bkey::KEY_ESC);
            for (int i = 0; i < 400; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        }

        // Advance WFI ticks past Auto-Power-Off threshold (0x303eaf2c + 0x58: auto_off_sec / idle_sec)
        uint32_t cfg58 = m.read_ram_u32(0x303EAF2Cu + 0x58u);
        uint16_t auto_off_sec = static_cast<uint16_t>(cfg58 & 0xFFFFu);
        uint16_t max_idle = 0;
        bool rolled_over = false;
        for (int i = 0; i < 400000; ++i) {
            CHECK(m.step_slice(), m.halted_error().c_str());
            if ((i & 0xFF) == 0) {
                uint16_t cur_idle = static_cast<uint16_t>(m.read_ram_u32(0x303EAF2Cu + 0x58u) >> 16);
                if (cur_idle > max_idle) max_idle = cur_idle;
                if (max_idle >= auto_off_sec && cur_idle < 5) {
                    rolled_over = true;
                    break;
                }
            }
        }
        // Verify CPU is NOT trapped in DelayMs(1) EnterStandby busy loop (0x3006606c..0x30066098)
        for (int i = 0; i < 200; ++i) CHECK(m.step_slice(), m.halted_error().c_str());
        bool in_standby_delay = (m.pc() >= 0x3006606Cu && m.pc() <= 0x30066098u) && !m.last_slice_wfi();
        printf("[PASS] BA709_512M Auto-Power-Off guard: auto_off=%us max_idle=%us rolled_over=%d pc=%#010x wfi=%d\n",
               auto_off_sec, max_idle, rolled_over ? 1 : 0, m.pc(), m.last_slice_wfi() ? 1 : 0);
        CHECK(rolled_over, "Auto-Power-Off idle_seconds reached threshold and reset cleanly via PowerOff hook");
        CHECK(!in_standby_delay, "Not stuck in EnterStandby DelayMs loop");
        CHECK(m.unmapped_fault_count() == 0, "BA709_512M 0 unmapped faults after auto-off test");
    }

    // 3b. Negative & reliability regression tests
    {
        // 3b.1 Transactional load_state + corrupt/short-page snapshot resilience + reset() bad profile
        BestaMachine m("ba707_512m", false, false);
        std::atomic<bool> cancel{false};
        m.run_quick_setup(cancel);
        CHECK(m.halted_error().empty(), "3b setup clean");
        CHECK(m.nand().overlay_page_count() > 0, "3b quick_setup produced overlay pages");

        // Invalid reset profile must throw and preserve live CPU/NAND
        uint32_t pc_before = m.pc();
        size_t ov_before = m.nand().overlay_page_count();
        bool threw_bad_reset = false;
        try {
            m.reset("no_such_profile_xyz");
        } catch (const std::exception&) {
            threw_bad_reset = true;
        }
        CHECK(threw_bad_reset, "reset() throws on unknown profile");
        CHECK(m.profile().key == "ba707_512m", "profile unchanged after failed reset");
        CHECK(m.nand().overlay_page_count() == ov_before, "overlay unchanged after failed reset");
        CHECK(m.step_slice(1000, false), "CPU still runnable after failed reset");

        std::wstring good_snap = (fs::path(st) / L"test_neg_good.bst").wstring();
        std::wstring bad_snap = (fs::path(st) / L"test_neg_bad.bst").wstring();
        std::string serr;
        CHECK(m.save_state(good_snap, serr), serr.c_str());
        CHECK(!fs::exists(fs::path(good_snap + L".tmp")), "no leftover .tmp after save_state");

        std::vector<uint8_t> raw;
        {
            std::ifstream ifs(good_snap, std::ios::binary);
            CHECK(bool(ifs), "open good_snap");
            ifs.seekg(0, std::ios::end);
            raw.resize(static_cast<size_t>(ifs.tellg()));
            ifs.seekg(0, std::ios::beg);
            ifs.read(reinterpret_cast<char*>(raw.data()), raw.size());
        }

        pc_before = m.pc();
        ov_before = m.nand().overlay_page_count();

        // Case A: Truncated snapshot
        {
            std::ofstream ofs(bad_snap, std::ios::binary | std::ios::trunc);
            ofs.write(reinterpret_cast<const char*>(raw.data()), raw.size() / 2);
        }
        CHECK(!m.load_state(bad_snap, serr), "load_state rejects truncated snapshot");
        CHECK(m.pc() == pc_before && m.nand().overlay_page_count() == ov_before, "live state preserved after truncated snapshot");
        CHECK(m.halted_error().empty() && m.step_slice(1000, false), "CPU intact after truncated snapshot");

        // Case B: Unknown profile key in snapshot header
        {
            std::vector<uint8_t> mod = raw;
            // klen=10 at offset 8, "ba707_512m" at offset 12..21
            std::memcpy(mod.data() + 12, "xxxxxxxxxx", 10);
            std::ofstream ofs(bad_snap, std::ios::binary | std::ios::trunc);
            ofs.write(reinterpret_cast<const char*>(mod.data()), mod.size());
        }
        CHECK(!m.load_state(bad_snap, serr), "load_state rejects unknown profile key");
        CHECK(m.profile().key == "ba707_512m" && m.pc() == pc_before, "live state preserved after unknown profile");
        CHECK(m.step_slice(1000, false), "CPU intact after unknown profile");

        // Case C: Corrupted short overlay page length (must reject without OOB read)
        {
            std::vector<uint8_t> mod = raw;
            uint32_t klen = 0;
            std::memcpy(&klen, mod.data() + 8, 4);
            size_t off = 12 + klen + 152 + 25 +
                         BestaMachine::SRAM_SIZE + BESTA_SDRAM_SIZE + BestaMachine::AUDIO_SRAM_SIZE +
                         (BESTA_LCD_PIXELS * 2 + 2 + 512 + 4 + 4 + 8);
            uint32_t reg_cnt = 0;
            std::memcpy(&reg_cnt, mod.data() + off + 19, 4);
            size_t nand_off = off + 23 + size_t(reg_cnt) * 8;
            // nand_off: [ov_cnt:4][first_page_idx:4][first_page_len:4]
            uint32_t bad_len = 16;
            std::memcpy(mod.data() + nand_off + 8, &bad_len, 4);
            std::ofstream ofs(bad_snap, std::ios::binary | std::ios::trunc);
            ofs.write(reinterpret_cast<const char*>(mod.data()), mod.size());
        }
        CHECK(!m.load_state(bad_snap, serr), "load_state rejects short overlay page");
        CHECK(m.pc() == pc_before && m.nand().overlay_page_count() == ov_before, "live state preserved after short overlay page");
        CHECK(m.step_slice(1000, false), "CPU intact after short overlay page");

        // Also verify parse_snapshot directly rejects out-of-range page index
        {
            std::string blob;
            auto append_u32 = [&](uint32_t v) { blob.append(reinterpret_cast<const char*>(&v), 4); };
            append_u32(1);                     // ov_cnt = 1
            append_u32(m.nand().total_pages()); // OOB page index
            append_u32(2112);
            blob.append(2112, '\xFF');
            std::istringstream iss(blob, std::ios::binary);
            NandFlashDevice::NandSnapshotData tmp_nand;
            CHECK(!NandFlashDevice::parse_snapshot(iss, 2048, 2112, m.nand().total_pages(), tmp_nand),
                  "parse_snapshot rejects out-of-range overlay page");
        }

        // 3b.2 Atomic overlay save + load + reset
        std::wstring ov_atomic = (fs::path(st) / L"test_neg_atomic_ov.bin").wstring();
        size_t saved_pages = m.nand().save_overlay(ov_atomic);
        CHECK(saved_pages == ov_before && m.nand().last_save_ok() && !m.nand().dirty_overlay(), "atomic save_overlay ok");
        CHECK(!fs::exists(fs::path(ov_atomic + L".tmp")), "no leftover overlay .tmp");
        CHECK(m.nand().load_overlay(ov_atomic) == saved_pages, "reloaded overlay matches saved count");
        std::error_code ec;
        fs::remove(fs::path(good_snap), ec);
        fs::remove(fs::path(bad_snap), ec);
        fs::remove(fs::path(ov_atomic), ec);

        // 3b.3 Audio muted-start -> dynamic enable preserves desired format
        {
            AudioOutput aud(false);
            aud.start_stream(22050, 2);
            CHECK(aud.is_stream_active() && !aud.is_enabled(), "muted start marks stream active");
            CHECK(aud.desired_rate() == 22050 && aud.desired_channels() == 2, "desired audio format preserved");
            aud.set_enabled(true);
            CHECK(aud.is_enabled() && aud.is_stream_active(), "dynamic audio enable keeps active stream");
            aud.stop_stream();
            CHECK(!aud.is_stream_active(), "stop_stream clears active flag");
        }

        // 3b.4 FAT16 root directory overflow guard (LFN entries must fail instead of truncating)
        {
            fs::path ovf_dir = fs::path(st) / L"test_sd_root_overflow";
            std::error_code tec;
            fs::remove_all(ovf_dir, tec);
            fs::create_directories(ovf_dir, tec);
            for (int i = 0; i < 260; ++i) {
                wchar_t fn[64];
                swprintf(fn, 64, L"long_filename_overflow_test_%03d.txt", i);
                FILE* fp = _wfopen((ovf_dir / fn).c_str(), L"wb");
                if (fp) fclose(fp);
            }
            bool threw_ovf = false;
            try {
                auto sd_bad = VirtualSDCard::from_directory(ovf_dir.wstring());
            } catch (const std::exception&) {
                threw_ovf = true;
            }
            fs::remove_all(ovf_dir, tec);
            CHECK(threw_ovf, "VirtualSDCard::from_directory throws on root directory > 512 entries");
        }

        printf("[PASS] Negative & reliability regression tests passed\n");
    }

    // 4. Verify firmware ROM hashes still unchanged
    CHECK(file_sha256_hex(p707->rom_path) == h707, "ba707 ROM unchanged after tests");
    CHECK(file_sha256_hex(p709->rom_path) == h709, "ba709 ROM unchanged after tests");
    printf("[PASS] ALL C++20 EMULATOR TESTS PASSED!\n");
    return 0;
}
