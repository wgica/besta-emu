#pragma once

#include <string>
#include <unicorn/unicorn.h>

struct UnicornApi {
    using fn_uc_version = unsigned int (*)(unsigned int* major, unsigned int* minor);
    using fn_uc_strerror = const char* (*)(uc_err code);
    using fn_uc_open = uc_err (*)(uc_arch arch, uc_mode mode, uc_engine** uc);
    using fn_uc_close = uc_err (*)(uc_engine* uc);
    using fn_uc_emu_start = uc_err (*)(uc_engine* uc, uint64_t begin, uint64_t until, uint64_t timeout, size_t count);
    using fn_uc_emu_stop = uc_err (*)(uc_engine* uc);
    using fn_uc_mem_map = uc_err (*)(uc_engine* uc, uint64_t address, uint64_t size, uint32_t perms);
    using fn_uc_mem_map_ptr = uc_err (*)(uc_engine* uc, uint64_t address, uint64_t size, uint32_t perms, void* ptr);
    using fn_uc_mmio_map = uc_err (*)(uc_engine* uc, uint64_t address, uint64_t size,
                                      uc_cb_mmio_read_t read_cb, void* user_data_read,
                                      uc_cb_mmio_write_t write_cb, void* user_data_write);
    using fn_uc_mem_read = uc_err (*)(uc_engine* uc, uint64_t address, void* bytes, size_t size);
    using fn_uc_mem_write = uc_err (*)(uc_engine* uc, uint64_t address, const void* bytes, size_t size);
    using fn_uc_reg_read = uc_err (*)(uc_engine* uc, int regid, void* value);
    using fn_uc_reg_write = uc_err (*)(uc_engine* uc, int regid, const void* value);
    using fn_uc_hook_add = uc_err (*)(uc_engine* uc, uc_hook* hh, int type, void* callback, void* user_data, uint64_t begin, uint64_t end, ...);

    fn_uc_version version = nullptr;
    fn_uc_strerror strerror = nullptr;
    fn_uc_open open = nullptr;
    fn_uc_close close = nullptr;
    fn_uc_emu_start emu_start = nullptr;
    fn_uc_emu_stop emu_stop = nullptr;
    fn_uc_mem_map mem_map = nullptr;
    fn_uc_mem_map_ptr mem_map_ptr = nullptr;
    fn_uc_mmio_map mmio_map = nullptr;
    fn_uc_mem_read mem_read = nullptr;
    fn_uc_mem_write mem_write = nullptr;
    fn_uc_reg_read reg_read = nullptr;
    fn_uc_reg_write reg_write = nullptr;
    fn_uc_hook_add hook_add = nullptr;

    void* module_handle = nullptr;
    std::wstring loaded_path;

    bool load(std::string& err_out);
    bool is_loaded() const { return module_handle != nullptr; }
};

UnicornApi& get_unicorn_api();
