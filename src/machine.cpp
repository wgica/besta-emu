#include "machine.h"
#include "unicorn_loader.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <unicorn/arm.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {
const uint8_t kSigNandRd512[] = {0x00,0x10,0xd6,0xe5,0x01,0x00,0x80,0xe2,0x02,0x0c,0x50,0xe3,0x01,0x10,0xc4,0xe4,0xfa,0xff,0xff,0xba};
const uint8_t kSigNandRd16[]  = {0x00,0x20,0xd6,0xe5,0x00,0x20,0xc1,0xe7,0x01,0x00,0x80,0xe2,0x10,0x00,0x50,0xe3,0xfa,0xff,0xff,0xba};
const uint8_t kSigNandWr512[] = {0x01,0x10,0xd5,0xe4,0x00,0x10,0xc7,0xe5,0x01,0x00,0x80,0xe2,0x02,0x0c,0x50,0xe3,0xfa,0xff,0xff,0xba};
const uint8_t kSigLcdHfill[]     = {0x05,0x00,0x51,0xe1,0xb0,0x60,0xc4,0xd1,0x01,0x10,0x81,0xd2,0x01,0x18,0xc1,0xd3,0xfa,0xff,0xff,0xda};
const uint8_t kSigLcdClear[]     = {0xb0,0x10,0xcc,0xe1,0x01,0x00,0x80,0xe2,0x02,0x00,0x50,0xe1,0xfb,0xff,0xff,0xba};
const uint8_t kSigPowerOffCheck[] = {0x00,0x00,0x50,0xe3,0x10,0x80,0xbd,0x18};  // cmp r0, #0; popne {r4, pc}
const uint8_t kSigSetSysTime[]    = {0x10,0x40,0x2d,0xe9,0x00,0x40,0xa0,0xe1,0x6b,0xff,0xff,0xeb,0xba,0x20,0xd4,0xe1};  // SetSysTime @ 0x30006bcc

constexpr char kStateMagic[4] = {'B', 'S', 'T', '1'};
constexpr uint32_t kStateVersion = 2;
constexpr uint32_t kArmModes[6] = {0x10u, 0x11u, 0x12u, 0x13u, 0x17u, 0x1Bu};

// FTL slot[1] SD/MMC hooks (identical VAs in V0.37 and V0.02)
constexpr uint32_t SD_CHECK_EXIST = 0x301248E4u;
constexpr uint32_t SD_CHECK_WP    = 0x301248C0u;
constexpr uint32_t SD_INIT_CARD   = 0x301247ACu;
constexpr uint32_t SD_READ_SEC    = 0x30124658u;
constexpr uint32_t SD_WRITE_SEC   = 0x301245B0u;
}  // namespace

static bool has_rom_sig(const std::vector<uint8_t>& rom, uint32_t va, const uint8_t* sig, size_t n) {
    if (va < BESTA_SDRAM_BASE) return false;
    size_t off = va - BESTA_SDRAM_BASE;
    if (off + n > rom.size()) return false;
    return std::memcmp(rom.data() + off, sig, n) == 0;
}

BestaMachine::BestaMachine(const std::string& profile_key,
                           bool enable_overlay_persistence,
                           bool enable_audio,
                           uint32_t slice_insns)
    : _enable_overlay_persistence(enable_overlay_persistence),
      _slice_insns(slice_insns),
      _sram(SRAM_SIZE, 0),
      _sdram(BESTA_SDRAM_SIZE, 0),
      _audio_sram(AUDIO_SRAM_SIZE, 0),
      _audio(enable_audio) {
    std::string err;
    if (!get_unicorn_api().load(err)) {
        throw std::runtime_error(err);
    }

    const FirmwareProfile* prof = find_profile(profile_key);
    if (!prof) {
        throw std::runtime_error("Unknown firmware profile: " + profile_key);
    }
    _profile = *prof;
    _nand = std::make_unique<NandFlashDevice>(_profile, _enable_overlay_persistence);
    _syscalls = resolve_syscalls(_nand->rom_bytes(), _profile);
    _input.configure_addresses(_nand->rom_bytes(), _syscalls.get_pen_event);

    _periph.on_audio_start = [this](uint32_t rate, uint16_t ch) {
        _audio_rate = rate;
        _audio_channels = ch;
        _audio.start_stream(rate, ch);
        const uint8_t* dma = _audio_sram.data() + 0x79000;
        _audio.submit_pcm(dma, 2048);
        uint32_t bps = std::max<uint32_t>(8000u, rate * ch * 2u);
        uint64_t half_us = (2048ULL * 1000000ULL) / bps;
        _audio_last_submit = std::chrono::steady_clock::now() - std::chrono::microseconds(half_us / 2ULL);
    };
    _periph.on_audio_stop = [this]() {
        _audio.stop_stream();
    };

    reset("");
}

BestaMachine::~BestaMachine() {
    close();
}

void BestaMachine::close() {
    destroy_uc();
    _audio.close();
    if (_nand) _nand->close();
}

void BestaMachine::destroy_uc() {
    if (_uc) {
        get_unicorn_api().close(_uc);
        _uc = nullptr;
    }
}

uint8_t* BestaMachine::guest_ptr(uint32_t va, size_t len) {
    if (va < SRAM_SIZE && uint64_t(va) + len <= SRAM_SIZE) {
        return _sram.data() + va;
    }
    if (va >= BESTA_SDRAM_BASE && uint64_t(va - BESTA_SDRAM_BASE) + len <= _sdram.size()) {
        return _sdram.data() + (va - BESTA_SDRAM_BASE);
    }
    if (va >= AUDIO_SRAM_BASE && uint64_t(va - AUDIO_SRAM_BASE) + len <= _audio_sram.size()) {
        return _audio_sram.data() + (va - AUDIO_SRAM_BASE);
    }
    return nullptr;
}

const uint8_t* BestaMachine::guest_ptr_const(uint32_t va, size_t len) const {
    return const_cast<BestaMachine*>(this)->guest_ptr(va, len);
}

void BestaMachine::reset(const std::string& profile_key) {
    if (!profile_key.empty() && profile_key != _profile.key) {
        const FirmwareProfile* prof = find_profile(profile_key);
        if (!prof) throw std::runtime_error("Unknown firmware profile: " + profile_key);
        auto new_nand = std::make_unique<NandFlashDevice>(*prof, _enable_overlay_persistence);
        auto new_syscalls = resolve_syscalls(new_nand->rom_bytes(), *prof);

        destroy_uc();
        _audio.stop_stream();
        if (_nand) _nand->close();
        _profile = *prof;
        _nand = std::move(new_nand);
        _syscalls = new_syscalls;
    } else {
        destroy_uc();
        _audio.stop_stream();
    }

    std::fill(_sram.begin(), _sram.end(), 0);
    std::fill(_sdram.begin(), _sdram.end(), 0);
    std::fill(_audio_sram.begin(), _audio_sram.end(), 0);

    const auto& rom = _nand->rom_bytes();
    if (!rom.empty()) {
        std::memcpy(_sdram.data(), rom.data(), std::min(rom.size(), _sdram.size()));
    }

    _lcd.reset();
    _periph.reset(_profile.gpb10_high);
    _input.clear();
    _input.configure_addresses(rom, _syscalls.get_pen_event);

    _total_insns = 0;
    _accel_insns = 0;
    _swi_count = 0;
    _irq_count = 0;
    _last_slice_wfi = false;
    _hw_touch_wait_up = false;
    _unmapped_faults = 0;
    _halted_error.clear();
    _launched_apps.clear();
    _next_app_override.clear();

    init_uc(true);
}

void BestaMachine::init_uc(bool /*write_rom_to_sdram*/) {
    auto& uc_api = get_unicorn_api();
    uc_engine* uc = nullptr;
    uc_err err = uc_api.open(UC_ARCH_ARM, UC_MODE_ARM, &uc);
    if (err != UC_ERR_OK || !uc) {
        throw std::runtime_error(std::string("uc_open failed: ") + uc_api.strerror(err));
    }
    _uc = uc;

    auto require_uc = [&](uc_err e, const char* what) {
        if (e != UC_ERR_OK) {
            std::string msg = std::string(what) + ": " + uc_api.strerror(e);
            destroy_uc();
            throw std::runtime_error(msg);
        }
    };

    require_uc(uc_api.mem_map_ptr(uc, SRAM_BASE, SRAM_SIZE, UC_PROT_ALL, _sram.data()), "mem_map_ptr SRAM");
    require_uc(uc_api.mem_map_ptr(uc, BESTA_SDRAM_BASE, BESTA_SDRAM_SIZE, UC_PROT_ALL, _sdram.data()), "mem_map_ptr SDRAM");
    require_uc(uc_api.mem_map_ptr(uc, AUDIO_SRAM_BASE, AUDIO_SRAM_SIZE, UC_PROT_ALL, _audio_sram.data()), "mem_map_ptr AUDIO_SRAM");

    // LCD EBI MMIO
    auto lcd_r = [](uc_engine*, uint64_t off, unsigned, void* ud) -> uint64_t {
        auto* m = static_cast<BestaMachine*>(ud);
        if (off == 0) return m->_lcd.read_cmd();
        if (off == 0x400020) {
            if (m->_lcd.reg_index() == 0x22) m->_accel_insns += 19ULL;
            return m->_lcd.read_data();
        }
        return 0;
    };
    auto lcd_w = [](uc_engine*, uint64_t off, unsigned, uint64_t val, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        if (off == 0) {
            m->_lcd.write_cmd(static_cast<uint16_t>(val));
        } else if (off == 0x400020) {
            if (m->_lcd.reg_index() == 0x22) m->_accel_insns += 23ULL;
            m->_lcd.write_data(static_cast<uint16_t>(val));
        }
    };
    require_uc(uc_api.mmio_map(uc, LCD_BASE, LCD_SIZE, +lcd_r, this, +lcd_w, this), "mmio_map LCD");

    // NAND EBI MMIO
    auto nand_r = [](uc_engine*, uint64_t off, unsigned, void* ud) -> uint64_t {
        auto* m = static_cast<BestaMachine*>(ud);
        return (off == 0) ? m->_nand->read_data() : 0xFFu;
    };
    auto nand_w = [](uc_engine*, uint64_t off, unsigned, uint64_t val, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        uint8_t b = static_cast<uint8_t>(val & 0xFFu);
        if (off == 0) m->_nand->write_data(b);
        else if (off == 4) m->_nand->write_cle(b);
        else if (off == 8) m->_nand->write_ale(b);
    };
    require_uc(uc_api.mmio_map(uc, NAND_BASE, NAND_SIZE, +nand_r, this, +nand_w, this), "mmio_map NAND");

    // W55PA71 SoC MMIO
    _periph.on_wfi = [uc]() { get_unicorn_api().emu_stop(uc); };
    auto mmio_r = [](uc_engine*, uint64_t off, unsigned size, void* ud) -> uint64_t {
        auto* m = static_cast<BestaMachine*>(ud);
        uint32_t addr = MMIO_BASE + static_cast<uint32_t>(off);
        uint32_t val = m->_periph.read_reg(addr);
        if (size == 4) return val;
        uint32_t shift = (addr & 3u) * 8u;
        return (val >> shift) & ((1ULL << (size * 8)) - 1ULL);
    };
    auto mmio_w = [](uc_engine*, uint64_t off, unsigned size, uint64_t val, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        uint32_t addr = MMIO_BASE + static_cast<uint32_t>(off);
        m->_periph.write_reg(addr, static_cast<int>(size), static_cast<uint32_t>(val));
    };
    require_uc(uc_api.mmio_map(uc, MMIO_BASE, MMIO_SIZE, +mmio_r, this, +mmio_w, this), "mmio_map MMIO");

    // Unmapped memory access guard
    uc_hook hh_unmapped = 0;
    auto on_unmapped = [](uc_engine*, uc_mem_type, uint64_t, int, int64_t, void* ud) -> bool {
        auto* m = static_cast<BestaMachine*>(ud);
        ++m->_unmapped_faults;
        return false;
    };
    require_uc(uc_api.hook_add(uc, &hh_unmapped, UC_HOOK_MEM_UNMAPPED, reinterpret_cast<void*>(+on_unmapped), this, 1, 0),
               "hook_add UC_HOOK_MEM_UNMAPPED");

    // Synchronous block-level instruction budget (avoids Unicorn per-instruction count_hook overhead)
    uc_hook hh_blk = 0;
    auto on_block = [](uc_engine* u, uint64_t, uint32_t size, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        if (m->_slice_insns_exec >= m->_slice_insns_limit) {
            get_unicorn_api().emu_stop(u);
            return;
        }
        m->_slice_insns_exec += (size >= 4u) ? (size >> 2) : 1u;
    };
    require_uc(uc_api.hook_add(uc, &hh_blk, UC_HOOK_BLOCK, reinterpret_cast<void*>(+on_block), this, 1, 0),
               "hook_add UC_HOOK_BLOCK");

    // ARM SWI / Exception handler
    uc_hook hh_intr = 0;
    auto on_intr = [](uc_engine* u, uint32_t intno, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        auto& api = get_unicorn_api();
        uint32_t pc = 0;
        api.reg_read(u, UC_ARM_REG_PC, &pc);
        if (intno == 2) {
            ++m->_swi_count;
            uint32_t cpsr = 0;
            api.reg_read(u, UC_ARM_REG_CPSR, &cpsr);
            uint32_t svc_cpsr = (cpsr & ~0x3Fu) | 0x93u;
            api.reg_write(u, UC_ARM_REG_CPSR, &svc_cpsr);
            api.reg_write(u, UC_ARM_REG_SPSR, &cpsr);
            api.reg_write(u, UC_ARM_REG_LR, &pc);
            uint32_t vec = 0x00000008u;
            api.reg_write(u, UC_ARM_REG_PC, &vec);
        } else {
            char buf[96];
            snprintf(buf, sizeof(buf), "Unhandled CPU interrupt %u @ PC=%#010x", intno, pc);
            m->_halted_error = buf;
            api.emu_stop(u);
        }
    };
    require_uc(uc_api.hook_add(uc, &hh_intr, UC_HOOK_INTR, reinterpret_cast<void*>(+on_intr), this, 1, 0),
               "hook_add UC_HOOK_INTR");

    // WaitEventSem timeout reduction (GetPenEvent - 8)
    if (_syscalls.get_pen_event > 8) {
        uint32_t wait_va = _syscalls.get_pen_event - 8;
        uc_hook hh_wait = 0;
        auto on_wait = [](uc_engine* u, uint64_t, uint32_t, void*) {
            uint32_t one = 1;
            get_unicorn_api().reg_write(u, UC_ARM_REG_R1, &one);
        };
        uc_api.hook_add(uc, &hh_wait, UC_HOOK_CODE, reinterpret_cast<void*>(+on_wait), this, wait_va, wait_va);
    }

    // Prevent unrecoverable hardware deep-sleep (EnterStandby @ 0x30003678) while letting 0x300035a0 reset idle_seconds = 0
    if (_syscalls.power_off &&
        has_rom_sig(_nand->rom_bytes(), _syscalls.power_off + 0x10u, kSigPowerOffCheck, sizeof(kSigPowerOffCheck))) {
        uint32_t hook_va = _syscalls.power_off + 0x10u;
        uc_hook hh_pwroff = 0;
        auto on_pwroff = [](uc_engine* u, uint64_t, uint32_t, void*) {
            uint32_t one = 1;
            get_unicorn_api().reg_write(u, UC_ARM_REG_R0, &one);
        };
        uc_api.hook_add(uc, &hh_pwroff, UC_HOOK_CODE, reinterpret_cast<void*>(+on_pwroff), this, hook_va, hook_va);
    }

    // Intercept factory-default 2088-08-08 08:08:08 writes at SetSysTime (0x30006bcc) and replace with host local time
    if (has_rom_sig(_nand->rom_bytes(), 0x30006BCCu, kSigSetSysTime, sizeof(kSigSetSysTime))) {
        uc_hook hh_rtc_init = 0;
        auto on_set_sys_time = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
            auto* m = static_cast<BestaMachine*>(ud);
            auto& api = get_unicorn_api();
            uint32_t r0 = 0;
            api.reg_read(u, UC_ARM_REG_R0, &r0);
            uint16_t cur[7]{};
            if (const uint8_t* p = m->guest_ptr_const(r0, sizeof(cur))) {
                std::memcpy(cur, p, sizeof(cur));
            } else if (api.mem_read(u, r0, cur, sizeof(cur)) != UC_ERR_OK) {
                return;
            }
            if (cur[0] == 2088u && cur[1] == 8u && cur[3] == 8u &&
                cur[4] == 8u && cur[5] == 8u && cur[6] == 8u) {
                std::time_t now = std::time(nullptr);
                std::tm lt{};
                if (localtime_s(&lt, &now) == 0) {
                    int yr = lt.tm_year + 1900;
                    if (yr >= 1980 && yr <= 2099) {
                        uint16_t dt[7] = {
                            static_cast<uint16_t>(yr),
                            static_cast<uint16_t>(lt.tm_mon + 1),
                            static_cast<uint16_t>(lt.tm_wday),
                            static_cast<uint16_t>(lt.tm_mday),
                            static_cast<uint16_t>(lt.tm_hour),
                            static_cast<uint16_t>(lt.tm_min),
                            static_cast<uint16_t>(lt.tm_sec),
                        };
                        if (uint8_t* p = m->guest_ptr(r0, sizeof(dt))) {
                            std::memcpy(p, dt, sizeof(dt));
                        } else {
                            api.mem_write(u, r0, dt, sizeof(dt));
                        }
                    }
                }
            }
        };
        uc_api.hook_add(uc, &hh_rtc_init, UC_HOOK_CODE, reinterpret_cast<void*>(+on_set_sys_time), this, 0x30006BCCu, 0x30006BCCu);
    }

    attach_sd_hooks();
    attach_accel_hooks();

    // Telemetry: RunApplicationA
    if (_syscalls.run_application_a) {
        uc_hook hh_app = 0;
        auto on_app = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
            auto* m = static_cast<BestaMachine*>(ud);
            auto& api = get_unicorn_api();
            uint32_t r0 = 0;
            api.reg_read(u, UC_ARM_REG_R0, &r0);
            char raw[65]{};
            if (!m->_next_app_override.empty() && m->_next_app_override.size() < 63) {
                constexpr uint32_t kScratchSram = 0x0000FE00u;
                if (uint8_t* sp = m->guest_ptr(kScratchSram, 64)) {
                    std::memset(sp, 0, 64);
                    std::memcpy(sp, m->_next_app_override.data(), m->_next_app_override.size());
                    uint32_t patched_r0 = kScratchSram;
                    api.reg_write(u, UC_ARM_REG_R0, &patched_r0);
                    std::memcpy(raw, m->_next_app_override.data(), m->_next_app_override.size());
                }
                m->_next_app_override.clear();
            } else {
                if (const uint8_t* p = m->guest_ptr_const(r0, 64)) {
                    std::memcpy(raw, p, 64);
                } else {
                    api.mem_read(u, r0, raw, 64);
                }
            }
            raw[64] = '\0';
            m->_launched_apps.emplace_back(raw);
            if (m->_launched_apps.size() > 64) {
                m->_launched_apps.erase(m->_launched_apps.begin());
            }
        };
        uc_api.hook_add(uc, &hh_app, UC_HOOK_CODE, reinterpret_cast<void*>(+on_app), this,
                        _syscalls.run_application_a, _syscalls.run_application_a);
    }

    // Telemetry + key beep
    if (_syscalls.key_beep) {
        uc_hook hh_beep = 0;
        auto on_beep = [](uc_engine*, uint64_t, uint32_t, void* ud) {
            static_cast<BestaMachine*>(ud)->_audio.play_key_beep();
        };
        uc_api.hook_add(uc, &hh_beep, UC_HOOK_CODE, reinterpret_cast<void*>(+on_beep), this,
                        _syscalls.key_beep, _syscalls.key_beep);
    }

    uint32_t entry = 0;
    const auto& rom = _nand->rom_bytes();
    if (rom.size() >= 4) std::memcpy(&entry, rom.data(), 4);
    _pc = (entry >= BESTA_SDRAM_BASE && entry < BESTA_SDRAM_BASE + rom.size()) ? entry : (BESTA_SDRAM_BASE + 0x14u);
}

void BestaMachine::attach_sd_hooks() {
    auto& api = get_unicorn_api();
    auto ret_u32 = [](uc_engine* u, uint32_t val) {
        auto& a = get_unicorn_api();
        uint32_t lr = 0;
        a.reg_write(u, UC_ARM_REG_R0, &val);
        a.reg_read(u, UC_ARM_REG_LR, &lr);
        a.reg_write(u, UC_ARM_REG_PC, &lr);
    };

    uc_hook h1 = 0, h2 = 0, h3 = 0, h4 = 0, h5 = 0;
    auto on_exist = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        if (m->_sd_card) {
            uint32_t zero = 0, lr = 0;
            get_unicorn_api().reg_write(u, UC_ARM_REG_R0, &zero);
            get_unicorn_api().reg_read(u, UC_ARM_REG_LR, &lr);
            get_unicorn_api().reg_write(u, UC_ARM_REG_PC, &lr);
        }
    };
    auto on_wp = on_exist;
    auto on_init = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        if (!m->_sd_card) return;
        auto& a = get_unicorn_api();
        uint32_t dev = 0;
        a.reg_read(u, UC_ARM_REG_R0, &dev);
        uint32_t sz32 = static_cast<uint32_t>(std::min<uint64_t>(m->_sd_card->size_bytes(), 0xFFFFFFFFULL));
        uint32_t sec512 = 512;
        uint32_t pair88[2] = {sz32, 32};
        uint16_t pair94[2] = {1, 0};
        a.mem_write(u, dev + 0x20, &sz32, 4);
        a.mem_write(u, dev + 0x28, &sec512, 4);
        a.mem_write(u, dev + 0x88, pair88, 8);
        a.mem_write(u, dev + 0x94, pair94, 4);
        uint32_t zero = 0, lr = 0;
        a.reg_write(u, UC_ARM_REG_R0, &zero);
        a.reg_read(u, UC_ARM_REG_LR, &lr);
        a.reg_write(u, UC_ARM_REG_PC, &lr);
    };
    auto on_read = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        if (!m->_sd_card) return;
        auto& a = get_unicorn_api();
        uint32_t lba = 0, buf = 0, cnt = 0;
        a.reg_read(u, UC_ARM_REG_R1, &lba);
        a.reg_read(u, UC_ARM_REG_R2, &buf);
        a.reg_read(u, UC_ARM_REG_R3, &cnt);
        size_t bytes = size_t(cnt) * 512;
        if (uint8_t* gp = m->guest_ptr(buf, bytes)) {
            m->_sd_card->read_sectors(lba, cnt, gp);
        } else {
            std::vector<uint8_t> tmp(bytes);
            m->_sd_card->read_sectors(lba, cnt, tmp.data());
            a.mem_write(u, buf, tmp.data(), bytes);
        }
        m->_accel_insns += static_cast<uint64_t>(cnt) * 15100ULL;
        uint32_t zero = 0, lr = 0;
        a.reg_write(u, UC_ARM_REG_R0, &zero);
        a.reg_read(u, UC_ARM_REG_LR, &lr);
        a.reg_write(u, UC_ARM_REG_PC, &lr);
    };
    auto on_write = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
        auto* m = static_cast<BestaMachine*>(ud);
        if (!m->_sd_card) return;
        auto& a = get_unicorn_api();
        uint32_t lba = 0, buf = 0, cnt = 0;
        a.reg_read(u, UC_ARM_REG_R1, &lba);
        a.reg_read(u, UC_ARM_REG_R2, &buf);
        a.reg_read(u, UC_ARM_REG_R3, &cnt);
        size_t bytes = size_t(cnt) * 512;
        if (const uint8_t* gp = m->guest_ptr_const(buf, bytes)) {
            m->_sd_card->write_sectors(lba, gp, cnt);
        } else {
            std::vector<uint8_t> tmp(bytes);
            a.mem_read(u, buf, tmp.data(), bytes);
            m->_sd_card->write_sectors(lba, tmp.data(), cnt);
        }
        m->_accel_insns += static_cast<uint64_t>(cnt) * 18000ULL;
        uint32_t zero = 0, lr = 0;
        a.reg_write(u, UC_ARM_REG_R0, &zero);
        a.reg_read(u, UC_ARM_REG_LR, &lr);
        a.reg_write(u, UC_ARM_REG_PC, &lr);
    };
    (void)ret_u32;

    api.hook_add(_uc, &h1, UC_HOOK_CODE, reinterpret_cast<void*>(+on_exist), this, SD_CHECK_EXIST, SD_CHECK_EXIST);
    api.hook_add(_uc, &h2, UC_HOOK_CODE, reinterpret_cast<void*>(+on_wp), this, SD_CHECK_WP, SD_CHECK_WP);
    api.hook_add(_uc, &h3, UC_HOOK_CODE, reinterpret_cast<void*>(+on_init), this, SD_INIT_CARD, SD_INIT_CARD);
    api.hook_add(_uc, &h4, UC_HOOK_CODE, reinterpret_cast<void*>(+on_read), this, SD_READ_SEC, SD_READ_SEC);
    api.hook_add(_uc, &h5, UC_HOOK_CODE, reinterpret_cast<void*>(+on_write), this, SD_WRITE_SEC, SD_WRITE_SEC);
}

void BestaMachine::attach_accel_hooks() {
    auto& api = get_unicorn_api();
    const auto& rom = _nand->rom_bytes();

    if (has_rom_sig(rom, 0x30009A9Cu, kSigNandRd512, sizeof(kSigNandRd512))) {
        uc_hook hh = 0;
        auto cb = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
            auto* m = static_cast<BestaMachine*>(ud);
            auto& a = get_unicorn_api();
            uint32_t r0 = 0, r6 = 0;
            a.reg_read(u, UC_ARM_REG_R0, &r0);
            a.reg_read(u, UC_ARM_REG_R6, &r6);
            if (r0 == 0 && r6 == NAND_BASE && m->_nand->current_cmd() == 0x00) {
                uint32_t dst = 0;
                a.reg_read(u, UC_ARM_REG_R4, &dst);
                uint8_t last_b = 0;
                if (uint8_t* gp = m->guest_ptr(dst, 0x200)) {
                    m->_nand->read_bulk(gp, 0x200);
                    last_b = gp[0x1FF];
                } else {
                    uint8_t tmp[0x200];
                    m->_nand->read_bulk(tmp, 0x200);
                    last_b = tmp[0x1FF];
                    a.mem_write(u, dst, tmp, 0x200);
                }
                uint32_t r0n = 0x200, r1n = last_b, r4n = dst + 0x200u, pcn = 0x30009AB0u;
                a.reg_write(u, UC_ARM_REG_R0, &r0n);
                a.reg_write(u, UC_ARM_REG_R1, &r1n);
                a.reg_write(u, UC_ARM_REG_R4, &r4n);
                a.reg_write(u, UC_ARM_REG_PC, &pcn);
                m->_accel_insns += 26500ULL;
            }
        };
        api.hook_add(_uc, &hh, UC_HOOK_CODE, reinterpret_cast<void*>(+cb), this, 0x30009A9Cu, 0x30009A9Cu);
    }

    if (has_rom_sig(rom, 0x300099F0u, kSigNandRd16, sizeof(kSigNandRd16))) {
        uc_hook hh = 0;
        auto cb = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
            auto* m = static_cast<BestaMachine*>(ud);
            auto& a = get_unicorn_api();
            uint32_t r0 = 0, r6 = 0;
            a.reg_read(u, UC_ARM_REG_R0, &r0);
            a.reg_read(u, UC_ARM_REG_R6, &r6);
            if (r0 == 0 && r6 == NAND_BASE && m->_nand->current_cmd() == 0x00) {
                uint32_t dst = 0;
                a.reg_read(u, UC_ARM_REG_R1, &dst);
                uint8_t last_b = 0;
                if (uint8_t* gp = m->guest_ptr(dst, 16)) {
                    m->_nand->read_bulk(gp, 16);
                    last_b = gp[15];
                } else {
                    uint8_t tmp[16];
                    m->_nand->read_bulk(tmp, 16);
                    last_b = tmp[15];
                    a.mem_write(u, dst, tmp, 16);
                }
                uint32_t r0n = 16, r2n = last_b, pcn = 0x30009A04u;
                a.reg_write(u, UC_ARM_REG_R0, &r0n);
                a.reg_write(u, UC_ARM_REG_R2, &r2n);
                a.reg_write(u, UC_ARM_REG_PC, &pcn);
                m->_accel_insns += 800ULL;
            }
        };
        api.hook_add(_uc, &hh, UC_HOOK_CODE, reinterpret_cast<void*>(+cb), this, 0x300099F0u, 0x300099F0u);
    }

    if (has_rom_sig(rom, 0x30009D80u, kSigNandWr512, sizeof(kSigNandWr512))) {
        uc_hook hh = 0;
        auto cb = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
            auto* m = static_cast<BestaMachine*>(ud);
            auto& a = get_unicorn_api();
            uint32_t r0 = 0, r7 = 0;
            a.reg_read(u, UC_ARM_REG_R0, &r0);
            a.reg_read(u, UC_ARM_REG_R7, &r7);
            if (r0 == 0 && r7 == NAND_BASE && m->_nand->current_cmd() == 0x80) {
                uint32_t src = 0;
                a.reg_read(u, UC_ARM_REG_R5, &src);
                uint8_t last_b = 0;
                if (const uint8_t* gp = m->guest_ptr_const(src, 0x200)) {
                    m->_nand->write_bulk(gp, 0x200);
                    last_b = gp[0x1FF];
                } else {
                    uint8_t tmp[0x200];
                    a.mem_read(u, src, tmp, 0x200);
                    m->_nand->write_bulk(tmp, 0x200);
                    last_b = tmp[0x1FF];
                }
                uint32_t r0n = 0x200, r1n = last_b, r5n = src + 0x200u, pcn = 0x30009D94u;
                a.reg_write(u, UC_ARM_REG_R0, &r0n);
                a.reg_write(u, UC_ARM_REG_R1, &r1n);
                a.reg_write(u, UC_ARM_REG_R5, &r5n);
                a.reg_write(u, UC_ARM_REG_PC, &pcn);
                m->_accel_insns += 26500ULL;
            }
        };
        api.hook_add(_uc, &hh, UC_HOOK_CODE, reinterpret_cast<void*>(+cb), this, 0x30009D80u, 0x30009D80u);
    }

    if (has_rom_sig(rom, 0x3007CCF0u, kSigLcdHfill, sizeof(kSigLcdHfill))) {
        uc_hook hh = 0;
        auto cb = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
            auto* m = static_cast<BestaMachine*>(ud);
            auto& a = get_unicorn_api();
            uint32_t r4 = 0;
            a.reg_read(u, UC_ARM_REG_R4, &r4);
            if (r4 == 0x88400020u && m->_lcd.reg_index() == 0x22) {
                int32_t x0 = 0, x1 = 0, y = 0;
                a.reg_read(u, UC_ARM_REG_R1, &x0);
                a.reg_read(u, UC_ARM_REG_R5, &x1);
                a.reg_read(u, UC_ARM_REG_R2, &y);
                if (x0 >= 0 && x0 <= x1 && x1 < 320 && y >= 0 && y < 240) {
                    uint32_t val = 0;
                    a.reg_read(u, UC_ARM_REG_R6, &val);
                    if (m->_lcd.fill_hspan(y, x0, x1, static_cast<uint16_t>(val))) {
                        uint32_t r1n = static_cast<uint32_t>(x1 + 1) & 0xFFFFu;
                        uint32_t pcn = 0x3007CD04u;
                        a.reg_write(u, UC_ARM_REG_R1, &r1n);
                        a.reg_write(u, UC_ARM_REG_PC, &pcn);
                        m->_accel_insns += static_cast<uint64_t>(x1 - x0 + 1) * 12ULL;
                    }
                }
            }
        };
        api.hook_add(_uc, &hh, UC_HOOK_CODE, reinterpret_cast<void*>(+cb), this, 0x3007CCF0u, 0x3007CCF0u);
    }

    if (has_rom_sig(rom, 0x30007714u, kSigLcdClear, sizeof(kSigLcdClear))) {
        uc_hook hh = 0;
        auto cb = [](uc_engine* u, uint64_t, uint32_t, void* ud) {
            auto* m = static_cast<BestaMachine*>(ud);
            auto& a = get_unicorn_api();
            uint32_t r0 = 0, r2 = 0, r12 = 0;
            a.reg_read(u, UC_ARM_REG_R0, &r0);
            a.reg_read(u, UC_ARM_REG_R2, &r2);
            a.reg_read(u, UC_ARM_REG_R12, &r12);
            if (r0 == 0 && r2 == 0x12C00u && r12 == 0x88400020u && m->_lcd.reg_index() == 0x22) {
                uint32_t val = 0;
                a.reg_read(u, UC_ARM_REG_R1, &val);
                m->_lcd.fill_screen(static_cast<uint16_t>(val));
                uint32_t r0n = 0x12C00u, pcn = 0x30007724u;
                a.reg_write(u, UC_ARM_REG_R0, &r0n);
                a.reg_write(u, UC_ARM_REG_PC, &pcn);
                m->_accel_insns += 0x12C00ULL * 12ULL;
            }
        };
        api.hook_add(_uc, &hh, UC_HOOK_CODE, reinterpret_cast<void*>(+cb), this, 0x30007714u, 0x30007714u);
    }
}

VirtualSDCard* BestaMachine::mount_sd_dir(const std::wstring& host_dir) {
    _sd_card = VirtualSDCard::from_directory(host_dir);
    return _sd_card.get();
}

void BestaMachine::unmount_sd() {
    _sd_card.reset();
}

void BestaMachine::service_audio_dma() {
    if (!_periph.audio_running || (_periph.aic_mask & (1u << W55PA71Peripherals::IRQ_AUDIO)) == 0) {
        return;
    }

    auto now = std::chrono::steady_clock::now();
    uint32_t bps = std::max<uint32_t>(8000u, _audio_rate * _audio_channels * 2u);
    uint64_t half_us = (2048ULL * 1000000ULL) / bps;
    auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(now - _audio_last_submit).count();

    bool fire = false;
    if (_audio.is_enabled()) {
        if (elapsed_us >= static_cast<long long>(half_us) && _audio.queued_buffers() < 8) {
            fire = true;
            _audio_last_submit += std::chrono::microseconds(half_us);
            if (now - _audio_last_submit > std::chrono::microseconds(half_us * 4ULL)) {
                _audio_last_submit = now;
            }
        }
    } else if (speed_mode() == SpeedMode::Speed_Max) {
        if ((_irq_count & 3ULL) == 0ULL) fire = true;
    } else {
        if (elapsed_us >= static_cast<long long>(half_us)) {
            fire = true;
            _audio_last_submit += std::chrono::microseconds(half_us);
            if (now - _audio_last_submit > std::chrono::microseconds(half_us * 4ULL)) {
                _audio_last_submit = now;
            }
        }
    }

    if (fire) {
        uint32_t refill_half = _periph.audio_dma_half & 1u;
        uint32_t play_half = refill_half ^ 1u;
        const uint8_t* dma = _audio_sram.data() + 0x79000 + size_t(play_half) * 2048u;
        _audio.submit_pcm(dma, 2048);
        _periph.audio_irq_status = (1u << refill_half);
        _periph.audio_dma_half = play_half;
        _periph.raise_irq(W55PA71Peripherals::IRQ_AUDIO);
    }
}

void BestaMachine::lcd_to_touch_raw(int lcd_x, int lcd_y, uint16_t& raw_x, uint16_t& raw_y) const {
    int cx = std::clamp(lcd_x, 0, 319);
    int cy = std::clamp(lcd_y, 0, 239);

    // Defaults from ROM 0x30004c7c (calibration table @ 0x303EABE4)
    int rx0 = 43, ry0 = 145;
    int sx0 = 90, sy0 = 210;
    int sx1 = 348, sy1 = 50;
    int rdx = 555, rdy = -500;

    uint16_t raw_mode = static_cast<uint16_t>(read_ram_u32(_input.pen_struct_va() + 0x04u) & 0xFFFFu);
    if (raw_mode == 0u) {
        if (const uint8_t* p = guest_ptr_const(0x303EABE4u, 20)) {
            int16_t rx0_g = 0, ry0_g = 0, sx0_g = 0, sy0_g = 0, sx1_g = 0, sy1_g = 0;
            int32_t rdx_g = 0, rdy_g = 0;
            std::memcpy(&rx0_g, p + 0x00, 2);
            std::memcpy(&ry0_g, p + 0x02, 2);
            std::memcpy(&sx0_g, p + 0x04, 2);
            std::memcpy(&sy0_g, p + 0x06, 2);
            std::memcpy(&sx1_g, p + 0x08, 2);
            std::memcpy(&sy1_g, p + 0x0A, 2);
            std::memcpy(&rdx_g, p + 0x0C, 4);
            std::memcpy(&rdy_g, p + 0x10, 4);
            if (rdx_g != 0 && rdy_g != 0 && sx1_g != sx0_g && sy1_g != sy0_g &&
                std::abs(rdx_g) < 2000 && std::abs(rdy_g) < 2000) {
                rx0 = rx0_g;
                ry0 = ry0_g;
                sx0 = sx0_g;
                sy0 = sy0_g;
                sx1 = sx1_g;
                sy1 = sy1_g;
                rdx = rdx_g;
                rdy = rdy_g;
            }
        }
    }

    int cal_x = cx + 58;  // TpEmit (0x300050b0) subtracts 0x3a (58) before PushEvent
    int cal_y = cy;

    int dx_scr = sx1 - sx0;
    int dy_scr = sy1 - sy0;
    int rx = static_cast<int>(std::llround(double(rx0) + double(cal_x) * double(rdx) / double(dx_scr)));
    int ry = static_cast<int>(std::llround(double(ry0) + double(cal_y) * double(rdy) / double(dy_scr)));

    for (int d = -1; d <= 1; ++d) {
        int cand = rx + d;
        if (((cand - rx0) * dx_scr) / rdx == cal_x) {
            rx = cand;
            break;
        }
    }
    for (int d = -1; d <= 1; ++d) {
        int cand = ry + d;
        if (((cand - ry0) * dy_scr) / rdy == cal_y) {
            ry = cand;
            break;
        }
    }

    raw_x = static_cast<uint16_t>(std::clamp(rx, 0x19, 0x3DF));
    raw_y = static_cast<uint16_t>(std::clamp(ry, 0x19, 0x3DF));
}

void BestaMachine::service_touch_hw() {
    bool tp_active = _profile.gpb10_high && (read_ram_u32(_input.pen_struct_va() + 0x18u) != 0u);
    if (!tp_active) {
        _hw_touch_wait_up = false;
        _input.flush_to_guest(_sdram.data(), _sdram.size(), true);
        return;
    }

    // Flush keys directly to the ring buffer; route touch via W55PA71 Touch ADC + IRQ 9
    // so TpTask -> TpPoll -> PushEvent (0x3009a2bc) reaches the handwriting IME hook (0x300a95d4).
    _input.flush_to_guest(_sdram.data(), _sdram.size(), false);

    uint16_t tp_down_guest = static_cast<uint16_t>(read_ram_u32(_input.pen_struct_va() + 0x08u) >> 16);
    if (!_periph.touch_pen_down) {
        if (_hw_touch_wait_up) {
            if (tp_down_guest == 0u) {
                _hw_touch_wait_up = false;
            } else {
                return;
            }
        }
        TouchEvent ev{};
        while (_input.pop_touch(ev)) {
            if (!ev.down) continue;
            uint16_t rx = 0, ry = 0;
            lcd_to_touch_raw(ev.x, ev.y, rx, ry);
            _periph.set_touch_hw(true, rx, ry);
            break;
        }
    } else {
        if (_periph.touch_sample_reads == 0u && !_periph.touch_irq_pending) {
            _periph.maybe_raise_touch_irq();
        }
        if (_periph.touch_sample_reads >= 12u && (_periph.touch_sample_reads % 12u) == 0u) {
            TouchEvent ev{};
            if (_input.pop_touch(ev)) {
                if (ev.down) {
                    while (_input.touch_queue_size() > 6u) {
                        uint16_t cur_rx = _periph.touch_raw_x;
                        uint16_t cur_ry = _periph.touch_raw_y;
                        uint16_t next_rx = 0, next_ry = 0;
                        lcd_to_touch_raw(ev.x, ev.y, next_rx, next_ry);
                        if (std::abs(int(next_rx) - int(cur_rx)) + std::abs(int(next_ry) - int(cur_ry)) >= 8) {
                            break;
                        }
                        TouchEvent peek_ev{};
                        if (!_input.pop_touch(peek_ev)) break;
                        ev = peek_ev;
                        if (!ev.down) break;
                    }
                }
                if (ev.down) {
                    uint16_t rx = 0, ry = 0;
                    lcd_to_touch_raw(ev.x, ev.y, rx, ry);
                    _periph.touch_raw_x = rx;
                    _periph.touch_raw_y = ry;
                    _periph.touch_sample_reads = 0;
                } else {
                    _periph.set_touch_hw(false, _periph.touch_raw_x, _periph.touch_raw_y);
                    _hw_touch_wait_up = true;
                }
            }
        }
    }
}

bool BestaMachine::step_slice(uint32_t count, bool tick_irq) {
    if (!_uc || !_halted_error.empty()) return false;
    auto& api = get_unicorn_api();

    service_touch_hw();

    _periph.wfi_hit = false;
    _slice_insns_exec = 0;
    _slice_insns_limit = count ? count : _slice_insns;

    uint32_t cpsr = 0;
    api.reg_read(_uc, UC_ARM_REG_CPSR, &cpsr);
    uint64_t start_pc = _pc | ((cpsr & 0x20u) ? 1ULL : 0ULL);

    uc_err err = api.emu_start(_uc, start_pc, 0, 0, 0);
    if (err != UC_ERR_OK) {
        api.reg_read(_uc, UC_ARM_REG_PC, &_pc);
        char buf[160];
        snprintf(buf, sizeof(buf), "%s @ PC=%#010x", api.strerror(err), _pc);
        _halted_error = buf;
        return false;
    }

    _last_slice_wfi = _periph.wfi_hit;
    _total_insns += _slice_insns_exec;
    api.reg_read(_uc, UC_ARM_REG_PC, &_pc);

    if (tick_irq && _periph.timer0_enabled && (_periph.aic_mask & (1u << W55PA71Peripherals::IRQ_TIMER0))) {
        _periph.raise_irq(W55PA71Peripherals::IRQ_TIMER0);
    }
    service_audio_dma();

    maybe_deliver_irq();
    return true;
}

void BestaMachine::maybe_deliver_irq() {
    if (!_periph.has_pending_irq()) return;
    auto& api = get_unicorn_api();
    uint32_t cpsr = 0;
    api.reg_read(_uc, UC_ARM_REG_CPSR, &cpsr);
    if ((cpsr & 0x80u) != 0) return;

    uint32_t irq_cpsr = (cpsr & ~0x3Fu) | 0x92u;
    uint32_t lr = _pc + 4u;
    api.reg_write(_uc, UC_ARM_REG_CPSR, &irq_cpsr);
    api.reg_write(_uc, UC_ARM_REG_SPSR, &cpsr);
    api.reg_write(_uc, UC_ARM_REG_LR, &lr);
    _pc = 0x00000018u;
    ++_irq_count;
}

uint32_t BestaMachine::read_ram_u32(uint32_t va) const {
    if (const uint8_t* p = guest_ptr_const(va, 4)) {
        uint32_t v = 0;
        std::memcpy(&v, p, 4);
        return v;
    }
    uint32_t v = 0;
    if (_uc) get_unicorn_api().mem_read(_uc, va, &v, 4);
    return v;
}

uint32_t BestaMachine::get_tick_count() const {
    if (!_uc) return 0;
    if (_profile.key != "ba709_1024m") {
        return read_ram_u32(0x30380080u);
    }
    return static_cast<uint32_t>(_irq_count);
}

bool BestaMachine::debug_write_ram(uint32_t va, const uint8_t* data, size_t len) {
    if (!data || !len) return false;
    if (uc_engine* u = _uc) {
        return get_unicorn_api().mem_write(u, va, data, len) == UC_ERR_OK;
    }
    return false;
}

void BestaMachine::run_quick_setup(const std::atomic<bool>& cancel_flag,
                                   const std::function<void()>& on_tick) {
    reset("");
    if (on_tick) on_tick();

    auto run_slices = [&](int n) -> bool {
        for (int i = 0; i < n; ++i) {
            if (cancel_flag.load(std::memory_order_relaxed)) return false;
            if (!step_slice()) {
                if (on_tick) on_tick();
                return false;
            }
            if (on_tick && (i & 0x1F) == 0) on_tick();
        }
        return true;
    };

    if (!run_slices(1200)) return;

    _input.tap(112, 134);  // [x] 清除用户资料(C)
    if (!run_slices(200)) return;
    _input.tap(100, 178);  // 是(Y)
    if (!run_slices(300)) return;
    _input.tap(100, 178);  // 确认清除 是(Y)
    if (!run_slices(3500)) return;
    _input.tap(295, 14);   // 完成 日期/时间设定
    if (!run_slices(6500)) return;
    if (on_tick) on_tick();
}

bool BestaMachine::save_state(const std::wstring& path, std::string& err_out) {
    if (!_uc) {
        err_out = "CPU not initialized";
        return false;
    }
    std::error_code ec;
    fs::path target_p(path);
    if (target_p.has_parent_path()) {
        fs::create_directories(target_p.parent_path(), ec);
    }
    std::wstring tmp = path + L".tmp";
    {
        std::ofstream os(tmp, std::ios::binary | std::ios::trunc);
        if (!os) {
            err_out = "Cannot open temporary snapshot file for writing";
            return false;
        }

        os.write(kStateMagic, 4);
        os.write(reinterpret_cast<const char*>(&kStateVersion), sizeof(kStateVersion));
        uint32_t klen = static_cast<uint32_t>(_profile.key.size());
        os.write(reinterpret_cast<const char*>(&klen), sizeof(klen));
        os.write(_profile.key.data(), klen);

        // Save ARM registers across all banked modes
        auto& api = get_unicorn_api();
        uint32_t orig_cpsr = 0;
        api.reg_read(_uc, UC_ARM_REG_CPSR, &orig_cpsr);

        uint32_t r0_7[8]{};
        static const int kR0_7[8] = {
            UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
            UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7
        };
        for (int i = 0; i < 8; ++i) api.reg_read(_uc, kR0_7[i], &r0_7[i]);

        static const int kR8_12[5] = {UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_R12};
        uint32_t usr_r8_12[5]{}, fiq_r8_12[5]{};
        uint32_t bank_sp[6]{}, bank_lr[6]{}, bank_spsr[6]{};

        for (int m = 0; m < 6; ++m) {
            uint32_t mc = (orig_cpsr & ~0x1Fu) | kArmModes[m];
            api.reg_write(_uc, UC_ARM_REG_CPSR, &mc);
            api.reg_read(_uc, UC_ARM_REG_SP, &bank_sp[m]);
            api.reg_read(_uc, UC_ARM_REG_LR, &bank_lr[m]);
            api.reg_read(_uc, UC_ARM_REG_SPSR, &bank_spsr[m]);
            if (m == 0) {
                for (int i = 0; i < 5; ++i) api.reg_read(_uc, kR8_12[i], &usr_r8_12[i]);
            } else if (m == 1) {
                for (int i = 0; i < 5; ++i) api.reg_read(_uc, kR8_12[i], &fiq_r8_12[i]);
            }
        }
        api.reg_write(_uc, UC_ARM_REG_CPSR, &orig_cpsr);

        os.write(reinterpret_cast<const char*>(&orig_cpsr), sizeof(orig_cpsr));
        os.write(reinterpret_cast<const char*>(&_pc), sizeof(_pc));
        os.write(reinterpret_cast<const char*>(r0_7), sizeof(r0_7));
        os.write(reinterpret_cast<const char*>(usr_r8_12), sizeof(usr_r8_12));
        os.write(reinterpret_cast<const char*>(fiq_r8_12), sizeof(fiq_r8_12));
        os.write(reinterpret_cast<const char*>(bank_sp), sizeof(bank_sp));
        os.write(reinterpret_cast<const char*>(bank_lr), sizeof(bank_lr));
        os.write(reinterpret_cast<const char*>(bank_spsr), sizeof(bank_spsr));

        os.write(reinterpret_cast<const char*>(&_total_insns), sizeof(_total_insns));
        os.write(reinterpret_cast<const char*>(&_swi_count), sizeof(_swi_count));
        os.write(reinterpret_cast<const char*>(&_irq_count), sizeof(_irq_count));
        uint8_t wfi = _last_slice_wfi ? 1 : 0;
        os.write(reinterpret_cast<const char*>(&wfi), 1);

        os.write(reinterpret_cast<const char*>(_sram.data()), _sram.size());
        os.write(reinterpret_cast<const char*>(_sdram.data()), _sdram.size());
        os.write(reinterpret_cast<const char*>(_audio_sram.data()), _audio_sram.size());

        _lcd.serialize(os);
        _periph.serialize(os);
        _nand->serialize(os);

        os.flush();
        if (!os.good()) {
            os.close();
            fs::remove(fs::path(tmp), ec);
            err_out = "I/O error writing snapshot";
            return false;
        }
        os.close();
        if (!os.good()) {
            fs::remove(fs::path(tmp), ec);
            err_out = "I/O error closing snapshot";
            return false;
        }
    }

    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(fs::path(tmp), ec);
        err_out = "Failed to replace snapshot file atomically";
        return false;
    }
    return true;
}

bool BestaMachine::load_state(const std::wstring& path, std::string& err_out) {
    std::ifstream is(path, std::ios::binary);
    if (!is) {
        err_out = "Cannot open snapshot file";
        return false;
    }

    char magic[4]{};
    uint32_t ver = 0, klen = 0;
    is.read(magic, 4);
    is.read(reinterpret_cast<char*>(&ver), sizeof(ver));
    is.read(reinterpret_cast<char*>(&klen), sizeof(klen));
    if (!is || std::memcmp(magic, kStateMagic, 4) != 0 || ver != kStateVersion || klen == 0 || klen > 64) {
        err_out = "Invalid or incompatible snapshot header";
        return false;
    }
    std::string pkey(klen, '\0');
    is.read(pkey.data(), klen);
    if (!is) {
        err_out = "Truncated snapshot profile key";
        return false;
    }

    const FirmwareProfile* target_prof = find_profile(pkey);
    if (!target_prof) {
        err_out = "Unknown firmware profile in snapshot: " + pkey;
        return false;
    }

    uint32_t orig_cpsr = 0, saved_pc = 0;
    uint32_t r0_7[8]{}, usr_r8_12[5]{}, fiq_r8_12[5]{};
    uint32_t bank_sp[6]{}, bank_lr[6]{}, bank_spsr[6]{};

    is.read(reinterpret_cast<char*>(&orig_cpsr), sizeof(orig_cpsr));
    is.read(reinterpret_cast<char*>(&saved_pc), sizeof(saved_pc));
    is.read(reinterpret_cast<char*>(r0_7), sizeof(r0_7));
    is.read(reinterpret_cast<char*>(usr_r8_12), sizeof(usr_r8_12));
    is.read(reinterpret_cast<char*>(fiq_r8_12), sizeof(fiq_r8_12));
    is.read(reinterpret_cast<char*>(bank_sp), sizeof(bank_sp));
    is.read(reinterpret_cast<char*>(bank_lr), sizeof(bank_lr));
    is.read(reinterpret_cast<char*>(bank_spsr), sizeof(bank_spsr));

    uint64_t ti = 0, sc = 0, ic = 0;
    uint8_t wfi = 0;
    is.read(reinterpret_cast<char*>(&ti), sizeof(ti));
    is.read(reinterpret_cast<char*>(&sc), sizeof(sc));
    is.read(reinterpret_cast<char*>(&ic), sizeof(ic));
    is.read(reinterpret_cast<char*>(&wfi), 1);

    std::vector<uint8_t> new_sram(SRAM_SIZE);
    std::vector<uint8_t> new_sdram(BESTA_SDRAM_SIZE);
    std::vector<uint8_t> new_asram(AUDIO_SRAM_SIZE);
    is.read(reinterpret_cast<char*>(new_sram.data()), new_sram.size());
    is.read(reinterpret_cast<char*>(new_sdram.data()), new_sdram.size());
    is.read(reinterpret_cast<char*>(new_asram.data()), new_asram.size());
    if (!is) {
        err_out = "Truncated snapshot memory block";
        return false;
    }

    ILI9320Display tmp_lcd;
    if (!tmp_lcd.deserialize(is)) {
        err_out = "Corrupted LCD state inside snapshot";
        return false;
    }
    W55PA71Peripherals tmp_periph;
    if (!tmp_periph.deserialize(is)) {
        err_out = "Corrupted peripheral state inside snapshot";
        return false;
    }
    NandFlashDevice::NandSnapshotData tmp_nand;
    uint32_t pages_per_blk = std::max<uint32_t>(1u, target_prof->block_size / target_prof->page_size);
    uint32_t target_pages = std::max<uint32_t>(pages_per_blk, target_prof->total_blocks * pages_per_blk);
    if (!NandFlashDevice::parse_snapshot(is,
                                         target_prof->page_size,
                                         target_prof->page_size + target_prof->oob_size,
                                         target_pages,
                                         tmp_nand)) {
        err_out = "Corrupted NAND state inside snapshot";
        return false;
    }

    // Commit stage: all snapshot inputs are validated
    if (pkey != _profile.key) {
        try {
            reset(pkey);
        } catch (const std::exception& ex) {
            err_out = std::string("Failed to initialize profile for snapshot: ") + ex.what();
            return false;
        }
    } else {
        _audio.stop_stream();
        destroy_uc();
        init_uc(false);
    }

    std::memcpy(_sram.data(), new_sram.data(), new_sram.size());
    std::memcpy(_sdram.data(), new_sdram.data(), new_sdram.size());
    std::memcpy(_audio_sram.data(), new_asram.data(), new_asram.size());

    _lcd.copy_state_from(tmp_lcd);
    _periph.copy_state_from(tmp_periph);
    _nand->apply_snapshot(std::move(tmp_nand));

    auto& api = get_unicorn_api();
    static const int kR0_7[8] = {
        UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
        UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7
    };
    static const int kR8_12[5] = {UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_R12};

    for (int m = 0; m < 6; ++m) {
        uint32_t mc = (orig_cpsr & ~0x1Fu) | kArmModes[m];
        api.reg_write(_uc, UC_ARM_REG_CPSR, &mc);
        api.reg_write(_uc, UC_ARM_REG_SP, &bank_sp[m]);
        api.reg_write(_uc, UC_ARM_REG_LR, &bank_lr[m]);
        api.reg_write(_uc, UC_ARM_REG_SPSR, &bank_spsr[m]);
        if (m == 0) {
            for (int i = 0; i < 5; ++i) api.reg_write(_uc, kR8_12[i], &usr_r8_12[i]);
        } else if (m == 1) {
            for (int i = 0; i < 5; ++i) api.reg_write(_uc, kR8_12[i], &fiq_r8_12[i]);
        }
    }
    api.reg_write(_uc, UC_ARM_REG_CPSR, &orig_cpsr);
    for (int i = 0; i < 8; ++i) api.reg_write(_uc, kR0_7[i], &r0_7[i]);
    api.reg_write(_uc, UC_ARM_REG_PC, &saved_pc);

    _pc = saved_pc;
    _total_insns = ti;
    _swi_count = sc;
    _irq_count = ic;
    _last_slice_wfi = (wfi != 0);
    _hw_touch_wait_up = false;
    _unmapped_faults = 0;
    _halted_error.clear();
    _input.clear();
    if (_periph.audio_running) {
        _audio_rate = _periph.current_audio_sample_rate();
        _audio_channels = _periph.current_audio_channels();
        _audio.start_stream(_audio_rate, _audio_channels);
        _audio_last_submit = std::chrono::steady_clock::now();
    }
    return true;
}
