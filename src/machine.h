#pragma once

#include "audio.h"
#include "input.h"
#include "lcd.h"
#include "nand.h"
#include "peripherals.h"
#include "profiles.h"
#include "sdcard.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct uc_struct;
typedef struct uc_struct uc_engine;

enum class SpeedMode : int {
    Speed_0_5x = 0,
    Speed_1x = 1,
    Speed_2x = 2,
    Speed_4x = 3,
    Speed_Max = 4,
};

class BestaMachine {
public:
    static constexpr uint32_t SRAM_BASE = 0x00000000u;
    static constexpr uint32_t SRAM_SIZE = 0x10000u;
    static constexpr uint32_t LCD_BASE = 0x88000000u;
    static constexpr uint32_t LCD_SIZE = 0x800000u;
    static constexpr uint32_t NAND_BASE = 0xC0000000u;
    static constexpr uint32_t NAND_SIZE = 0x10000u;
    static constexpr uint32_t AUDIO_SRAM_BASE = 0xFFE00000u;
    static constexpr uint32_t AUDIO_SRAM_SIZE = 0x100000u;
    static constexpr uint32_t MMIO_BASE = 0xFFF00000u;
    static constexpr uint32_t MMIO_SIZE = 0x100000u;

    BestaMachine(const std::string& profile_key = "ba707_512m",
                 bool enable_overlay_persistence = true,
                 bool enable_audio = false,
                 uint32_t slice_insns = 100000);
    ~BestaMachine();

    BestaMachine(const BestaMachine&) = delete;
    BestaMachine& operator=(const BestaMachine&) = delete;

    void reset(const std::string& profile_key = "");
    void close();

    bool step_slice(uint32_t count = 0, bool tick_irq = true);

    void set_audio_enabled(bool enabled) { _audio.set_enabled(enabled); }
    bool is_audio_enabled() const { return _audio.is_enabled(); }
    bool is_audio_streaming() const { return _audio.is_stream_active(); }

    void set_speed_mode(SpeedMode mode) { _speed_mode.store(static_cast<int>(mode), std::memory_order_relaxed); }
    SpeedMode speed_mode() const { return static_cast<SpeedMode>(_speed_mode.load(std::memory_order_relaxed)); }

    VirtualSDCard* mount_sd_dir(const std::wstring& host_dir);
    void unmount_sd();
    VirtualSDCard* sd_card() const { return _sd_card.get(); }

    bool save_state(const std::wstring& path, std::string& err_out);
    bool load_state(const std::wstring& path, std::string& err_out);

    void run_quick_setup(const std::atomic<bool>& cancel_flag,
                         const std::function<void()>& on_tick = nullptr);

    uint32_t read_ram_u32(uint32_t va) const;
    bool debug_write_ram(uint32_t va, const uint8_t* data, size_t len);
    uint32_t get_tick_count() const;

    ILI9320Display& lcd() { return _lcd; }
    const ILI9320Display& lcd() const { return _lcd; }
    W55PA71Peripherals& periph() { return _periph; }
    NandFlashDevice& nand() { return *_nand; }
    InputController& input() { return _input; }
    AudioOutput& audio() { return _audio; }

    const FirmwareProfile& profile() const { return _profile; }
    const ResolvedSyscalls& syscalls() const { return _syscalls; }
    uint32_t pc() const { return _pc; }
    uint64_t total_insns() const { return _total_insns; }
    uint64_t paced_insns() const { return _total_insns + _accel_insns; }
    uint64_t swi_count() const { return _swi_count; }
    uint64_t irq_count() const { return _irq_count; }
    bool last_slice_wfi() const { return _last_slice_wfi; }
    bool has_pending_activity() const { return _input.has_pending() || _periph.has_pending_irq(); }
    const std::string& halted_error() const { return _halted_error; }
    size_t unmapped_fault_count() const { return _unmapped_faults; }
    const std::vector<std::string>& launched_apps() const { return _launched_apps; }
    std::string last_app() const { return _launched_apps.empty() ? "-" : _launched_apps.back(); }
    void set_next_app_override(const std::string& path) { _next_app_override = path; }

private:
    void init_uc(bool write_rom_to_sdram);
    void destroy_uc();
    void attach_sd_hooks();
    void attach_accel_hooks();
    void maybe_deliver_irq();
    void service_audio_dma();
    void lcd_to_touch_raw(int lcd_x, int lcd_y, uint16_t& raw_x, uint16_t& raw_y) const;
    void service_touch_hw();

    uint8_t* guest_ptr(uint32_t va, size_t len);
    const uint8_t* guest_ptr_const(uint32_t va, size_t len) const;

    FirmwareProfile _profile;
    bool _enable_overlay_persistence = true;
    uint32_t _slice_insns = 100000;

    std::vector<uint8_t> _sram;
    std::vector<uint8_t> _sdram;
    std::vector<uint8_t> _audio_sram;

    ILI9320Display _lcd;
    W55PA71Peripherals _periph;
    std::unique_ptr<NandFlashDevice> _nand;
    ResolvedSyscalls _syscalls{};
    InputController _input;
    AudioOutput _audio;
    std::unique_ptr<VirtualSDCard> _sd_card;

    uc_engine* _uc = nullptr;
    uint32_t _pc = BESTA_SDRAM_BASE + 0x14;
    uint64_t _total_insns = 0;
    uint64_t _accel_insns = 0;
    uint64_t _swi_count = 0;
    uint64_t _irq_count = 0;
    bool _last_slice_wfi = false;
    size_t _unmapped_faults = 0;
    std::string _halted_error;
    std::vector<std::string> _launched_apps;
    std::atomic<int> _speed_mode{static_cast<int>(SpeedMode::Speed_Max)};

    std::chrono::steady_clock::time_point _audio_last_submit{};
    uint32_t _audio_rate = 16000;
    uint16_t _audio_channels = 1;

    uint32_t _slice_insns_exec = 0;
    uint32_t _slice_insns_limit = 100000;
    bool _hw_touch_wait_up = false;
    std::string _next_app_override;
};
