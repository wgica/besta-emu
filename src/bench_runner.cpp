#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <shellapi.h>

#include "input.h"
#include "lcd.h"
#include "machine.h"
#include "profiles.h"
#include "sdcard.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// Run step_slice using the exact same wall-clock master scheduler as main_gui.cpp
bool step_until(BestaMachine& m, SpeedMode mode,
                const std::function<bool()>& stop_cond,
                double max_wall_sec,
                double& elapsed_ms_out) {
    using clock = std::chrono::steady_clock;
    auto start_time = clock::now();
    auto master_epoch = start_time;
    uint64_t master_ticks = 0;
    uint64_t master_paced = 0;

    auto reset_master = [&]() {
        master_epoch = clock::now();
        master_ticks = 0;
        master_paced = 0;
    };

    while (true) {
        if (stop_cond()) {
            elapsed_ms_out = std::chrono::duration<double, std::milli>(clock::now() - start_time).count();
            return true;
        }
        double total_s = std::chrono::duration<double>(clock::now() - start_time).count();
        if (total_s >= max_wall_sec) {
            elapsed_ms_out = total_s * 1000.0;
            return false;
        }
        if (!m.halted_error().empty()) {
            elapsed_ms_out = total_s * 1000.0;
            return false;
        }

        if (mode == SpeedMode::Speed_Max) {
            if (m.last_slice_wfi() && !m.has_pending_activity()) {
                for (int b = 0; b < 40 && !m.has_pending_activity(); ++b) {
                    if (!m.step_slice()) break;
                    if (stop_cond()) break;
                    if (!m.last_slice_wfi()) break;
                }
            } else {
                for (int b = 0; b < 32; ++b) {
                    if (!m.step_slice(250000u, true)) break;
                    if (stop_cond()) break;
                    if (m.last_slice_wfi() && !m.has_pending_activity()) break;
                }
            }
            continue;
        }

        static constexpr uint64_t kTickNum[4] = {16384ULL, 32768ULL, 65536ULL, 131072ULL};
        static constexpr uint64_t kIpsTable[4] = {33750000ULL, 67500000ULL, 135000000ULL, 270000000ULL};
        int mi = static_cast<int>(mode);
        uint64_t max_credit = kIpsTable[mi] / 100ULL;

        auto batch_end = clock::now() + std::chrono::milliseconds(8);
        bool caught_up = false;
        while (!stop_cond()) {
            auto elapsed_us_raw = std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - master_epoch).count();
            uint64_t elapsed_us = static_cast<uint64_t>(elapsed_us_raw > 0 ? elapsed_us_raw : 0);
            uint64_t target_ticks = (elapsed_us * kTickNum[mi]) / 34000000ULL;
            if (target_ticks > master_ticks + 250ULL) {
                reset_master();
                elapsed_us = 0;
                target_ticks = 0;
            }
            uint64_t target_paced = (elapsed_us * kIpsTable[mi]) / 1000000ULL;
            if (target_paced > master_paced + max_credit) {
                master_paced = target_paced - max_credit;
            }

            bool tick_due = (master_ticks < target_ticks);
            bool in_wfi = m.last_slice_wfi() && !m.has_pending_activity();

            if (in_wfi) {
                if (!tick_due) {
                    caught_up = true;
                    break;
                }
                uint64_t before = m.paced_insns();
                if (!m.step_slice(35000u, true)) break;
                master_paced += (m.paced_insns() - before);
                ++master_ticks;
            } else {
                if (master_paced >= target_paced && !tick_due) {
                    caught_up = true;
                    break;
                }
                uint32_t slice_n = (target_paced > master_paced)
                    ? static_cast<uint32_t>(std::clamp<uint64_t>(target_paced - master_paced, 8000ULL, 35000ULL))
                    : 600u;
                uint64_t before = m.paced_insns();
                if (!m.step_slice(slice_n, tick_due)) break;
                master_paced += (m.paced_insns() - before);
                if (tick_due) ++master_ticks;
            }

            if (clock::now() >= batch_end) break;
        }
        if (caught_up) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}

}  // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    timeBeginPeriod(1);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    std::string profile_key = "ba709_512m";
    std::string speed_str = "1x";
    SpeedMode speed = SpeedMode::Speed_1x;
    std::wstring exe_path = (fs::path(find_app_root()) / L"SYSBENCH.EXE").wstring();
    std::wstring fw_dir;
    std::wstring out_path;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--profile" && i + 1 < argc) {
            profile_key = wide_to_utf8(argv[++i]);
        } else if (a == L"--speed" && i + 1 < argc) {
            speed_str = wide_to_utf8(argv[++i]);
            if (speed_str == "0.5x") speed = SpeedMode::Speed_0_5x;
            else if (speed_str == "1x") speed = SpeedMode::Speed_1x;
            else if (speed_str == "2x") speed = SpeedMode::Speed_2x;
            else if (speed_str == "4x") speed = SpeedMode::Speed_4x;
            else {
                speed = SpeedMode::Speed_Max;
                speed_str = "max";
            }
        } else if (a == L"--exe" && i + 1 < argc) {
            exe_path = argv[++i];
        } else if (a == L"--firmware-dir" && i + 1 < argc) {
            fw_dir = argv[++i];
        } else if (a == L"--out" && i + 1 < argc) {
            out_path = argv[++i];
        }
    }
    if (argv) LocalFree(argv);

    if (!fw_dir.empty()) {
        set_firmware_root(fw_dir);
    }

    const FirmwareProfile* prof = find_profile(profile_key);
    if (!prof) {
        fprintf(stderr, "ERROR: Unknown profile '%s'\n", profile_key.c_str());
        timeEndPeriod(1);
        return 1;
    }
    if (!profile_files_exist(*prof)) {
        fprintf(stderr, "ERROR: Firmware files missing in %ls for profile '%s'\n",
                get_firmware_root().c_str(), profile_key.c_str());
        timeEndPeriod(1);
        return 1;
    }
    if (!fs::is_regular_file(fs::path(exe_path))) {
        fprintf(stderr, "ERROR: SYSBENCH.EXE not found at %ls (pass --exe <path>)\n", exe_path.c_str());
        timeEndPeriod(1);
        return 1;
    }

    std::wstring state_dir = get_state_dir();
    if (out_path.empty()) {
        out_path = (fs::path(state_dir) / utf8_to_wide("sysbench_" + profile_key + "_" + speed_str + ".txt")).wstring();
    }
    fs::path shot_path = fs::path(out_path);
    shot_path.replace_extension(L".png");

    printf("[BENCH] Profile=%s Speed=%s EXE=%ls\n", profile_key.c_str(), speed_str.c_str(), exe_path.c_str());

    // 0. Stage temporary Virtual SD directory with SYSBENCH.EXE + SYSBENCH.AUTO before boot
    // (matching main_gui.cpp so the OS probes SD_CHECK_EXIST and mounts A: during boot)
    fs::path stage_dir = fs::path(state_dir) / L"_bench_sd";
    std::error_code ec;
    fs::remove_all(stage_dir, ec);
    fs::create_directories(stage_dir, ec);
    fs::copy_file(fs::path(exe_path), stage_dir / L"SYSBENCH.EXE", fs::copy_options::overwrite_existing, ec);
    {
        std::ofstream auto_f(stage_dir / L"SYSBENCH.AUT", std::ios::binary | std::ios::trunc);
        auto_f << "AUTO\n";
    }

    // 1. Phase A Stage 1: Cold Boot -> Splash & First UI Screen under selected speed mode
    BestaMachine m(profile_key, false, false);
    m.mount_sd_dir(stage_dir.wstring());
    m.set_speed_mode(speed);

    auto stage1_start = std::chrono::steady_clock::now();
    uint64_t nand_a1_0 = m.nand().read_count();
    uint64_t insns_a1_0 = m.total_insns();
    uint64_t last_gram1 = m.lcd().gram_writes();
    double last_draw1_ms = 0.0;
    double logo_ms = -1.0;
    double stage1_wall_ms = 0.0;

    bool ok_a1 = step_until(m, speed, [&]() -> bool {
        double now_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - stage1_start)
                            .count();
        uint64_t gw = m.lcd().gram_writes();
        if (gw != last_gram1) {
            last_gram1 = gw;
            last_draw1_ms = now_ms;
        }
        if (logo_ms < 0.0 && last_gram1 > 80000ULL) {
            size_t uniq = 0, nonw = 0;
            m.lcd().pixel_stats(uniq, nonw);
            if (uniq > 16 && nonw > 10000) {
                logo_ms = now_ms;
            }
        }
        return m.irq_count() >= 1200ULL && m.last_slice_wfi();
    }, 30.0, stage1_wall_ms);

    if (!ok_a1) {
        m.lcd().save_png(shot_path.wstring());
        fprintf(stderr,
                "ERROR: Timed out waiting for Stage A1 in Phase A (wall=%.1f ms pc=%#010x swi=%llu irq=%llu "
                "gram_writes=%llu nand_rds=%llu last_app=%s err=%s)\n",
                stage1_wall_ms, m.pc(),
                static_cast<unsigned long long>(m.swi_count()),
                static_cast<unsigned long long>(m.irq_count()),
                static_cast<unsigned long long>(m.lcd().gram_writes()),
                static_cast<unsigned long long>(m.nand().read_count() - nand_a1_0),
                m.last_app().c_str(), m.halted_error().c_str());
        fs::remove_all(stage_dir, ec);
        timeEndPeriod(1);
        return 1;
    }

    double boot_init_ms = (last_draw1_ms > 0.0) ? last_draw1_ms : stage1_wall_ms;
    uint64_t a1_insns = m.total_insns() - insns_a1_0;
    uint64_t a1_nand_rds = m.nand().read_count() - nand_a1_0;

    // 2. Drive setup wizard taps at Speed_Max (matching BestaMachine::run_quick_setup)
    m.set_speed_mode(SpeedMode::Speed_Max);
    auto run_max_slices = [&](int n) -> bool {
        for (int i = 0; i < n; ++i) {
            if (!m.step_slice()) return false;
        }
        return true;
    };

    m.input().tap(112, 134);  // [x] 清除用户资料(C)
    bool ok_wiz = run_max_slices(200);
    if (ok_wiz) {
        m.input().tap(100, 178);  // 是(Y)
        ok_wiz = run_max_slices(300);
    }
    if (ok_wiz) {
        m.input().tap(100, 178);  // 确认清除 是(Y)
        ok_wiz = run_max_slices(3500);
    }
    if (!ok_wiz || !m.halted_error().empty()) {
        fprintf(stderr, "ERROR during wizard taps: %s\n", m.halted_error().c_str());
        fs::remove_all(stage_dir, ec);
        timeEndPeriod(1);
        return 1;
    }

    // 3. Phase A Stage 2: "完成" -> Desktop Ready under selected speed mode
    m.set_speed_mode(speed);
    uint64_t g0 = m.lcd().gram_writes();
    uint64_t n0 = m.nand().read_count();
    uint64_t i0 = m.total_insns();
    uint64_t last_irq2 = m.irq_count();
    uint64_t last_gram2 = g0;
    uint64_t g_bw = 0;
    bool seen_bestawin = false;
    double last_draw2_ms = 0.0;
    int settle_irqs = 0;
    auto stage2_start = std::chrono::steady_clock::now();
    m.input().tap(295, 14);  // 完成 日期/时间设定

    double stage2_wall_ms = 0.0;
    bool ok_a2 = step_until(m, speed, [&]() -> bool {
        double now_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - stage2_start)
                            .count();
        uint64_t gw = m.lcd().gram_writes();
        uint64_t iq = m.irq_count();
        if (!seen_bestawin) {
            for (const auto& a : m.launched_apps()) {
                if (a.find("BESTAWIN") != std::string::npos) {
                    seen_bestawin = true;
                    g_bw = gw;
                    last_gram2 = gw;
                    last_draw2_ms = now_ms;
                    settle_irqs = 0;
                    break;
                }
            }
            if (!seen_bestawin) {
                last_irq2 = iq;
                return false;
            }
        }
        if (gw != last_gram2) {
            last_gram2 = gw;
            last_draw2_ms = now_ms;
            settle_irqs = 0;
        }
        if (last_gram2 < g_bw + 76800ULL) {
            last_irq2 = iq;
            return false;
        }
        if (iq != last_irq2) {
            last_irq2 = iq;
            if (m.last_slice_wfi()) {
                size_t uniq = 0, nonw = 0;
                m.lcd().pixel_stats(uniq, nonw);
                if (uniq > 20 && nonw > 10000) {
                    ++settle_irqs;
                } else {
                    settle_irqs = 0;
                }
            } else {
                settle_irqs = 0;
            }
        }
        return settle_irqs >= 80;
    }, 45.0, stage2_wall_ms);

    if (!ok_a2) {
        m.lcd().save_png(shot_path.wstring());
        fprintf(stderr,
                "ERROR: Timed out waiting for Stage A2 desktop in Phase A (wall=%.1f ms seen_bw=%d pc=%#010x swi=%llu "
                "irq=%llu gram_delta=%llu nand_delta=%llu settle_irqs=%d last_app=%s err=%s)\n",
                stage2_wall_ms, seen_bestawin ? 1 : 0, m.pc(),
                static_cast<unsigned long long>(m.swi_count()),
                static_cast<unsigned long long>(m.irq_count()),
                static_cast<unsigned long long>(m.lcd().gram_writes() - g0),
                static_cast<unsigned long long>(m.nand().read_count() - n0),
                settle_irqs, m.last_app().c_str(), m.halted_error().c_str());
        fs::remove_all(stage_dir, ec);
        timeEndPeriod(1);
        return 1;
    }

    double desktop_load_ms = (last_draw2_ms > 0.0) ? last_draw2_ms : stage2_wall_ms;
    double boot_total_ms = boot_init_ms + desktop_load_ms;
    uint64_t boot_insns = a1_insns + (m.total_insns() - i0);
    uint64_t boot_nand_rds = a1_nand_rds + (m.nand().read_count() - n0);
    uint64_t boot_sd_rds = m.sd_card() ? m.sd_card()->read_sectors_count() : 0ULL;
    printf("[PHASE A] Boot: logo=%.1f ms init=%.1f ms desktop=%.1f ms total=%.1f ms insns=%llu nand_rds=%llu sd_rds=%llu\n",
           logo_ms, boot_init_ms, desktop_load_ms, boot_total_ms,
           static_cast<unsigned long long>(boot_insns),
           static_cast<unsigned long long>(boot_nand_rds),
           static_cast<unsigned long long>(boot_sd_rds));

    // 4. Phase B: Launch A:\SYSBENCH.EXE via RunApplicationA hook and measure wall-clock execution
    m.set_next_app_override("A:\\SYSBENCH.EXE");
    m.input().key_press(bkey::KEY_APP_DICT_EN_OXFORD);

    double sysbench_wall_ms = 0.0;
    std::vector<uint8_t> txt_bytes;
    uint64_t last_irq_b = m.irq_count();
    uint64_t b_start_irq = last_irq_b;
    bool tried_tap_fallback = false;
    int post_done_irqs = 0;
    bool launched_sb = false;
    bool got_report = false;

    size_t last_app_cnt = m.launched_apps().size();
    bool ok_sb = step_until(m, speed, [&]() -> bool {
        if (m.launched_apps().size() != last_app_cnt) {
            for (size_t idx = last_app_cnt; idx < m.launched_apps().size(); ++idx) {
                printf("  [APP] %s (swi=%llu sd_rd=%llu sd_wr=%llu)\n",
                       m.launched_apps()[idx].c_str(),
                       static_cast<unsigned long long>(m.swi_count()),
                       static_cast<unsigned long long>(m.sd_card() ? m.sd_card()->read_sectors_count() : 0ULL),
                       static_cast<unsigned long long>(m.sd_card() ? m.sd_card()->write_sectors_count() : 0ULL));
            }
            last_app_cnt = m.launched_apps().size();
        }
        if (!launched_sb) {
            for (const auto& a : m.launched_apps()) {
                if (a.find("SYSBENCH.EXE") != std::string::npos) {
                    launched_sb = true;
                    break;
                }
            }
        }
        uint64_t iq = m.irq_count();
        if (iq != last_irq_b) {
            last_irq_b = iq;
            if (!launched_sb && !tried_tap_fallback && (iq - b_start_irq) >= 400ULL) {
                tried_tap_fallback = true;
                m.input().tap(195, 75);
            }
            if (!got_report && (iq & 0x1Fu) == 0ULL) {
                std::vector<uint8_t> cand;
                if (m.sd_card() && m.sd_card()->read_root_file("SYSBENCH.TXT", cand)) {
                    std::string s(cand.begin(), cand.end());
                    if (s.find("SYSBENCH_END=1") != std::string::npos) {
                        txt_bytes = std::move(cand);
                        got_report = true;
                    }
                }
            }
            if (got_report) {
                ++post_done_irqs;
            }
        }
        return got_report && post_done_irqs >= 40;
    }, 120.0, sysbench_wall_ms);

    m.lcd().save_png(shot_path.wstring());

    if (!ok_sb || !got_report || !m.halted_error().empty() || m.unmapped_fault_count() != 0) {
        fprintf(stderr,
                "ERROR: SYSBENCH run failed (ok=%d launched=%d got_report=%d faults=%zu "
                "pc=%#010x swi=%llu irq=%llu sd_rd=%llu sd_wr=%llu last_app=%s err=%s)\n",
                ok_sb ? 1 : 0, launched_sb ? 1 : 0, got_report ? 1 : 0,
                m.unmapped_fault_count(), m.pc(),
                static_cast<unsigned long long>(m.swi_count()),
                static_cast<unsigned long long>(m.irq_count()),
                static_cast<unsigned long long>(m.sd_card() ? m.sd_card()->read_sectors_count() : 0ULL),
                static_cast<unsigned long long>(m.sd_card() ? m.sd_card()->write_sectors_count() : 0ULL),
                m.last_app().c_str(), m.halted_error().c_str());
        for (const auto& a : m.launched_apps()) {
            fprintf(stderr, "  launched_app: %s\n", a.c_str());
        }
        fs::remove_all(stage_dir, ec);
        timeEndPeriod(1);
        return 1;
    }

    // 6. Write combined report file (SYSBENCH.TXT + Emulator Boot/Wall metadata)
    {
        std::ofstream ofs(fs::path(out_path), std::ios::binary | std::ios::trunc);
        ofs.write(reinterpret_cast<const char*>(txt_bytes.data()), static_cast<std::streamsize>(txt_bytes.size()));
        char extra[512];
        int n = snprintf(extra, sizeof(extra),
                         "EMU_PROFILE=%s\r\n"
                         "EMU_SPEED_MODE=%s\r\n"
                         "EMU_BOOT_LOGO_MS=%.2f\r\n"
                         "EMU_BOOT_INIT_MS=%.2f\r\n"
                         "EMU_BOOT_DESKTOP_LOAD_MS=%.2f\r\n"
                         "EMU_BOOT_TOTAL_MS=%.2f\r\n"
                         "EMU_BOOT_DESKTOP_INSNS=%llu\r\n"
                         "EMU_BOOT_DESKTOP_NAND_RDS=%llu\r\n"
                         "EMU_SYSBENCH_WALL_MS=%.2f\r\n",
                         profile_key.c_str(),
                         speed_str.c_str(),
                         logo_ms,
                         boot_init_ms,
                         desktop_load_ms,
                         boot_total_ms,
                         static_cast<unsigned long long>(boot_insns),
                         static_cast<unsigned long long>(boot_nand_rds),
                         sysbench_wall_ms);
        if (n > 0) ofs.write(extra, n);
    }

    fs::remove_all(stage_dir, ec);

    printf("[PHASE B] SYSBENCH completed in %.1f ms | 0 faults | saved %ls\n",
           sysbench_wall_ms, out_path.c_str());
    printf("[SHOT] Saved %ls\n", shot_path.c_str());

    timeEndPeriod(1);
    return 0;
}
