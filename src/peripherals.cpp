#include "peripherals.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <istream>
#include <ostream>

void W55PA71Peripherals::reset(bool gpb10) {
    regs.clear();
    gpb10_high = gpb10;
    aic_mask = 0;
    aic_pending = 0;
    timer0_enabled = false;
    audio_dma_half = 0;
    audio_irq_status = 0;
    audio_running = false;
    wfi_hit = false;
    touch_pen_down = false;
    touch_raw_x = 0x200u;
    touch_raw_y = 0x200u;
    touch_sample_reads = 0;
    adc_battery_ready = false;
    adc_touch_mode = false;
    touch_irq_pending = false;

    // Verified W55PA71 real-hardware defaults (BA707/BA709 CPUBENCH.EXE)
    regs[0xFFF00000u] = 0x01550071u;  // Winbond W55PA71 Rev 1 PDID
    regs[0xFFF00004u] = 0x00000781u;
    regs[0xFFF0000Cu] = 0x00004F42u;  // 48 MHz USB PLL
    regs[0xFFF00010u] = gpb10 ? 0x00007408u : 0x00007808u;
    regs[0xFFF00014u] = 0x1C4517FFu;
    regs[0xFFF0001Cu] = 0x00310400u;
    regs[0xFFF00020u] = 0x00000003u;
    regs[0xFFF00024u] = 0x00000077u;

    regs[0xFFF87000u] = 0x00010002u;  // RTC running
    regs[0xFFF87004u] = 0x00000001u;
    regs[0xFFF8700Cu] = 0u;
    _rtc_base_sec = 0;
    _rtc_epoch = std::chrono::steady_clock::now();
}

int W55PA71Peripherals::highest_pending_irq() const {
    uint32_t active = aic_pending & aic_mask;
    if (!active) return -1;
    for (int i = 0; i < 32; ++i) {
        if (active & (1u << i)) return i;
    }
    return -1;
}

void W55PA71Peripherals::set_touch_hw(bool down, uint16_t raw_x, uint16_t raw_y) {
    touch_pen_down = down;
    touch_raw_x = raw_x & 0x3FFu;
    touch_raw_y = raw_y & 0x3FFu;
    touch_sample_reads = 0;
    if (down) {
        maybe_raise_touch_irq();
    }
}

void W55PA71Peripherals::maybe_raise_touch_irq() {
    auto it = regs.find(0xFFF85000u);
    uint32_t adc_con = (it != regs.end()) ? it->second : 0u;
    if (touch_pen_down && (adc_con & 0x00800000u) != 0u) {
        touch_irq_pending = true;
        raise_irq(IRQ_ADC);
    }
}

uint32_t W55PA71Peripherals::current_audio_sample_rate() const {
    auto it = regs.find(0xFFF00014u);
    if (it == regs.end()) return 16000;
    uint32_t div = (it->second & 0x3FFu) + 1u;
    if (div == 0) return 16000;
    uint32_t rate = 1875000u / div;
    return (rate >= 4000 && rate <= 48000) ? rate : 16000;
}

uint16_t W55PA71Peripherals::current_audio_channels() const {
    auto it = regs.find(0xFFF0A004u);
    if (it != regs.end() && it->second == 1u) return 1;
    return 2;
}

uint32_t W55PA71Peripherals::current_rtc_seconds() const {
    auto it = regs.find(0xFFF87000u);
    bool running = (it == regs.end()) || (it->second != 0u);
    if (!running) return _rtc_base_sec;
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - _rtc_epoch).count();
    return _rtc_base_sec + static_cast<uint32_t>(elapsed > 0 ? elapsed : 0);
}

uint32_t W55PA71Peripherals::read_rtc(uint32_t aligned) {
    if (aligned == 0xFFF87000u) {
        auto it = regs.find(aligned);
        return (it != regs.end()) ? it->second : 0x00010002u;
    }
    if (aligned == 0xFFF87004u) {
        auto it = regs.find(aligned);
        return (it != regs.end()) ? it->second : 0x00000001u;
    }
    if (aligned == 0xFFF87008u) {
        auto it = regs.find(0xFFF87000u);
        bool running = (it == regs.end()) || (it->second != 0u);
        if (!running) return 0u;
        auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - _rtc_epoch).count();
        if (elapsed_us < 0) elapsed_us = 0;
        return static_cast<uint32_t>(((elapsed_us % 1000000LL) * 32768LL) / 1000000LL) & 0x7FFFu;
    }
    if (aligned == 0xFFF8700Cu) {
        return current_rtc_seconds();
    }
    if (aligned == 0xFFF87010u) {
        auto it = regs.find(aligned);
        return (it != regs.end()) ? it->second : 0xFFFFFFFFu;
    }
    auto it = regs.find(aligned);
    return (it != regs.end()) ? it->second : 0u;
}

uint32_t W55PA71Peripherals::read_reg(uint32_t address) {
    uint32_t aligned = address & ~3u;

    if (aligned == 0xFFF00000u) return 0x01550071u;  // Read-only Winbond W55PA71 Rev 1 PDID
    if (aligned == 0xFFF00018u) return 0;

    if (aligned == 0xFFF81000u) {
        auto it = regs.find(aligned);
        uint32_t val = (it != regs.end()) ? it->second : 0u;
        return timer0_enabled ? (val | 0x02000000u) : val;  // CACT running bit
    }
    if (aligned == 0xFFF81008u || aligned == 0xFFF81010u) {
        auto it = regs.find(aligned);
        return (it != regs.end()) ? it->second : (timer0_enabled ? 1u : 0u);
    }

    if (aligned == 0xFFF01060u) {
        auto it = regs.find(aligned);
        uint32_t val = (it != regs.end()) ? it->second : 0x00000104u;
        return val & ~0x000000B8u;
    }

    if (aligned == 0xFFF83104u) return aic_pending;
    if (aligned == 0xFFF83108u) return aic_pending & aic_mask;
    if (aligned == 0xFFF8310Cu) {
        int irq = highest_pending_irq();
        return (irq >= 0) ? (static_cast<uint32_t>(irq) << 2) : 0u;
    }
    if (aligned == 0xFFF83114u) return aic_mask;

    if (aligned == 0xFFF8400Cu) {
        auto it = regs.find(aligned);
        return ((it != regs.end()) ? it->second : 0u) | 0x00000800u;  // NAND R/B# = Ready
    }
    if (aligned == 0xFFF8401Cu) {
        // GPB3 (bit 3): active-low Power key (1 = released)
        // GPB1 (bit 1): 0 allows WFI in 0x30004194
        // GPB10 (bit 10): hardware strapping (0 -> CD-700+ BA707, 1 -> CD-800+ BA709)
        auto it = regs.find(aligned);
        uint32_t base = (it != regs.end()) ? it->second : 0u;
        base = (base & ~0x00000402u) | 0x00000008u;
        return gpb10_high ? (base | 0x00000400u) : base;
    }

    if (aligned == 0xFFF86000u) {
        auto it = regs.find(aligned);
        return ((it != regs.end()) ? it->second : 0u) & ~1u;
    }
    if (aligned == 0xFFF86010u) {
        auto it = regs.find(aligned);
        return ((it != regs.end()) ? it->second : 0u) & 0xFFFFu;
    }
    if (aligned == 0xFFF0A00Cu) {
        if (audio_running && (aic_mask & (1u << IRQ_AUDIO))) {
            return audio_irq_status ? audio_irq_status : (1u << (audio_dma_half & 1u));
        }
        auto it = regs.find(aligned);
        return (it != regs.end()) ? it->second : 0u;
    }

    if (aligned == 0xFFF85000u) {
        auto it = regs.find(aligned);
        uint32_t val = ((it != regs.end()) ? it->second : 0u) & ~0x00142000u;
        val |= 0x1u;  // ADC/TSC idle & ready
        if (adc_battery_ready) val |= 0x00040000u;  // Battery ADC complete (transient)
        if (touch_irq_pending) val |= 0x00100000u;  // Touch sub-IRQ 0x22 pending
        return val;
    }
    if (aligned == 0xFFF85004u) {
        ++touch_sample_reads;
        return touch_pen_down ? 1u : 0u;
    }
    if (aligned == 0xFFF8500Cu) {
        if (adc_touch_mode) {
            return (0x400u - (touch_raw_y & 0x3FFu)) & 0x3FFu;
        }
        auto it = regs.find(aligned);
        return (it != regs.end()) ? it->second : 0x0380u;  // ~4.07V healthy battery
    }
    if (aligned == 0xFFF85010u) {
        if (adc_touch_mode) {
            return (0x400u - (touch_raw_x & 0x3FFu)) & 0x3FFu;
        }
        adc_battery_ready = false;
        auto it = regs.find(aligned);
        return (it != regs.end()) ? it->second : 0x0380u;
    }
    if (aligned == 0xFFF85018u) {
        auto it = regs.find(aligned);
        return ((it != regs.end()) ? it->second : 0u) & ~1u;
    }

    if (aligned == 0xFFF09300u) {
        auto it = regs.find(aligned);
        return ((it != regs.end()) ? it->second : 0u) & ~0xBFu;
    }
    if (aligned == 0xFFF0930Cu) {
        auto it = regs.find(aligned);
        return ((it != regs.end()) ? it->second : 0x80u) | 0x80u;
    }

    if (aligned >= 0xFFF87000u && aligned <= 0xFFF870FFu) {
        return read_rtc(aligned);
    }

    auto it = regs.find(aligned);
    return (it != regs.end()) ? it->second : 0u;
}

void W55PA71Peripherals::write_reg(uint32_t address, int size, uint32_t value) {
    uint32_t aligned = address & ~3u;
    uint32_t full = value;
    if (size < 4) {
        uint32_t shift = (address & 3u) * 8u;
        uint32_t mask = ((1u << (size * 8)) - 1u) << shift;
        uint32_t prev = 0;
        auto it = regs.find(aligned);
        if (it != regs.end()) prev = it->second;
        full = (prev & ~mask) | ((value << shift) & mask);
    }

    if (aligned == 0xFFF00000u) {
        return;  // PDID is read-only
    }

    if (aligned == 0xFFF00018u) {
        regs[aligned] = 0;
        return;
    }

    if (aligned == 0xFFF87000u) {
        auto it = regs.find(0xFFF87000u);
        bool was_running = (it == regs.end()) || (it->second != 0u);
        bool now_running = (full != 0u);
        if (was_running && !now_running) {
            _rtc_base_sec = current_rtc_seconds();
        } else if (!was_running && now_running) {
            _rtc_epoch = std::chrono::steady_clock::now();
        }
        regs[0xFFF87000u] = full;
        return;
    }
    if (aligned == 0xFFF8700Cu) {
        _rtc_base_sec = full;
        _rtc_epoch = std::chrono::steady_clock::now();
        regs[0xFFF8700Cu] = full;
        return;
    }

    if (aligned == 0xFFF0002Cu && (full & 1u)) {
        regs[aligned] = 0;
        wfi_hit = true;
        if (on_wfi) on_wfi();
        return;
    }

    if (aligned == 0xFFF01060u) {
        regs[aligned] = full & ~0xB8u;
        return;
    }

    if (aligned == 0xFFF81000u) {
        regs[aligned] = full;
        timer0_enabled = ((full & 0x40000000u) != 0);
        return;
    }
    if (aligned == 0xFFF81018u) {
        clear_irq(IRQ_TIMER0);
        regs[aligned] = 0;
        return;
    }

    if (aligned == 0xFFF83120u) { aic_mask |= full; return; }
    if (aligned == 0xFFF83124u) { aic_mask &= ~full; return; }
    if (aligned == 0xFFF8312Cu) { aic_pending &= ~full; return; }
    if (aligned == 0xFFF83130u) { return; }

    if (aligned == 0xFFF0A000u) {
        bool was = audio_running;
        regs[aligned] = full;
        audio_running = (full & 1u) != 0;
        if (!was && audio_running) {
            audio_dma_half = 0;
            audio_irq_status = 0;
            if (on_audio_start) {
                on_audio_start(current_audio_sample_rate(), current_audio_channels());
            }
        } else if (was && !audio_running) {
            audio_irq_status = 0;
            clear_irq(IRQ_AUDIO);
            if (on_audio_stop) on_audio_stop();
        }
        return;
    }

    if (aligned == 0xFFF0A00Cu) {
        if (full & 0x30000u) {
            regs[aligned] = 0;
            audio_irq_status = 0;
            clear_irq(IRQ_AUDIO);
        } else {
            regs[aligned] = full;
        }
        return;
    }

    if (aligned == 0xFFF85000u) {
        if ((full & 0x00100000u) == 0u) {
            touch_irq_pending = false;
        }
        if ((full & 0x00010000u) != 0u) {
            adc_battery_ready = false;
            adc_touch_mode = false;
        }
        if ((full & 0x00002000u) != 0u) {
            if ((full & 0x0000C000u) == 0x00008000u) {
                adc_touch_mode = true;
                adc_battery_ready = false;
            } else {
                adc_touch_mode = false;
                adc_battery_ready = true;
            }
        }
        regs[aligned] = full & ~0x00152000u;
        if ((full & 0x00800000u) != 0u && touch_pen_down) {
            maybe_raise_touch_irq();
        }
        return;
    }

    if (aligned == 0xFFF86000u) {
        regs[aligned] = full & ~1u;
        return;
    }

    regs[aligned] = full;
}

void W55PA71Peripherals::serialize(std::ostream& os) const {
    uint8_t g10 = gpb10_high ? 1 : 0;
    uint8_t t0 = timer0_enabled ? 1 : 0;
    uint8_t ar = audio_running ? 1 : 0;
    os.write(reinterpret_cast<const char*>(&g10), 1);
    os.write(reinterpret_cast<const char*>(&aic_mask), sizeof(aic_mask));
    os.write(reinterpret_cast<const char*>(&aic_pending), sizeof(aic_pending));
    os.write(reinterpret_cast<const char*>(&t0), 1);
    os.write(reinterpret_cast<const char*>(&audio_dma_half), sizeof(audio_dma_half));
    os.write(reinterpret_cast<const char*>(&audio_irq_status), sizeof(audio_irq_status));
    os.write(reinterpret_cast<const char*>(&ar), 1);
    uint32_t live_rtc_sec = current_rtc_seconds();
    uint32_t cnt = static_cast<uint32_t>(regs.size());
    os.write(reinterpret_cast<const char*>(&cnt), sizeof(cnt));
    for (const auto& kv : regs) {
        uint32_t val = (kv.first == 0xFFF8700Cu) ? live_rtc_sec : kv.second;
        os.write(reinterpret_cast<const char*>(&kv.first), sizeof(kv.first));
        os.write(reinterpret_cast<const char*>(&val), sizeof(val));
    }
}

bool W55PA71Peripherals::deserialize(std::istream& is) {
    uint8_t g10 = 0, t0 = 0, ar = 0;
    uint32_t tmp_aic_mask = 0, tmp_aic_pending = 0;
    uint32_t tmp_dma_half = 0, tmp_irq_status = 0;
    is.read(reinterpret_cast<char*>(&g10), 1);
    is.read(reinterpret_cast<char*>(&tmp_aic_mask), sizeof(tmp_aic_mask));
    is.read(reinterpret_cast<char*>(&tmp_aic_pending), sizeof(tmp_aic_pending));
    is.read(reinterpret_cast<char*>(&t0), 1);
    is.read(reinterpret_cast<char*>(&tmp_dma_half), sizeof(tmp_dma_half));
    is.read(reinterpret_cast<char*>(&tmp_irq_status), sizeof(tmp_irq_status));
    is.read(reinterpret_cast<char*>(&ar), 1);
    uint32_t cnt = 0;
    is.read(reinterpret_cast<char*>(&cnt), sizeof(cnt));
    if (!is || cnt > 4096) return false;
    std::unordered_map<uint32_t, uint32_t> tmp_regs;
    tmp_regs.reserve(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        uint32_t k = 0, v = 0;
        is.read(reinterpret_cast<char*>(&k), sizeof(k));
        is.read(reinterpret_cast<char*>(&v), sizeof(v));
        if (!is) return false;
        tmp_regs[k] = v;
    }

    regs = std::move(tmp_regs);
    gpb10_high = g10 != 0;
    aic_mask = tmp_aic_mask;
    aic_pending = tmp_aic_pending;
    timer0_enabled = t0 != 0;
    audio_dma_half = tmp_dma_half;
    audio_irq_status = tmp_irq_status;
    audio_running = ar != 0;
    wfi_hit = false;
    touch_pen_down = false;
    touch_raw_x = 0x200u;
    touch_raw_y = 0x200u;
    touch_sample_reads = 0;
    adc_battery_ready = false;
    adc_touch_mode = false;
    touch_irq_pending = false;
    auto it = regs.find(0xFFF8700Cu);
    _rtc_base_sec = (it != regs.end()) ? it->second : 0u;
    _rtc_epoch = std::chrono::steady_clock::now();
    return true;
}

void W55PA71Peripherals::copy_state_from(const W55PA71Peripherals& other) {
    gpb10_high = other.gpb10_high;
    aic_mask = other.aic_mask;
    aic_pending = other.aic_pending;
    timer0_enabled = other.timer0_enabled;
    audio_dma_half = other.audio_dma_half;
    audio_irq_status = other.audio_irq_status;
    audio_running = other.audio_running;
    wfi_hit = other.wfi_hit;
    touch_pen_down = other.touch_pen_down;
    touch_raw_x = other.touch_raw_x;
    touch_raw_y = other.touch_raw_y;
    touch_sample_reads = other.touch_sample_reads;
    adc_battery_ready = other.adc_battery_ready;
    adc_touch_mode = other.adc_touch_mode;
    touch_irq_pending = other.touch_irq_pending;
    regs = other.regs;
    _rtc_base_sec = other._rtc_base_sec;
    _rtc_epoch = other._rtc_epoch;
}
