#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <unordered_map>

class W55PA71Peripherals {
public:
    static constexpr uint32_t IRQ_AUDIO = 7;
    static constexpr uint32_t IRQ_ADC = 9;
    static constexpr uint32_t IRQ_TIMER0 = 11;

    void reset(bool gpb10_high);

    void raise_irq(uint32_t irq) { aic_pending |= (1u << (irq & 31)); }
    void clear_irq(uint32_t irq) { aic_pending &= ~(1u << (irq & 31)); }
    bool has_pending_irq() const { return (aic_pending & aic_mask) != 0; }
    int highest_pending_irq() const;

    void set_touch_hw(bool down, uint16_t raw_x, uint16_t raw_y);
    void maybe_raise_touch_irq();

    uint32_t read_reg(uint32_t address);
    void write_reg(uint32_t address, int size, uint32_t value);

    uint32_t current_audio_sample_rate() const;
    uint16_t current_audio_channels() const;
    uint32_t current_rtc_seconds() const;

    bool gpb10_high = false;
    uint32_t aic_mask = 0;
    uint32_t aic_pending = 0;
    bool timer0_enabled = false;
    uint32_t audio_dma_half = 0;
    uint32_t audio_irq_status = 0;
    bool audio_running = false;
    bool wfi_hit = false;

    // Transient W55PA71 Touch / ADC hardware state (not serialized in BST1 v2)
    bool touch_pen_down = false;
    uint16_t touch_raw_x = 0x200u;
    uint16_t touch_raw_y = 0x200u;
    uint32_t touch_sample_reads = 0;
    bool adc_battery_ready = false;
    bool adc_touch_mode = false;
    bool touch_irq_pending = false;

    std::unordered_map<uint32_t, uint32_t> regs;

    std::function<void()> on_wfi;
    std::function<void(uint32_t sample_rate, uint16_t channels)> on_audio_start;
    std::function<void()> on_audio_stop;

    void serialize(std::ostream& os) const;
    bool deserialize(std::istream& is);
    void copy_state_from(const W55PA71Peripherals& other);

private:
    uint32_t read_rtc(uint32_t aligned);

    uint32_t _rtc_base_sec = 0;
    std::chrono::steady_clock::time_point _rtc_epoch{};
};
