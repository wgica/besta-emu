#include "sdcard.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;

static constexpr uint32_t FAT16_MIN_CLUSTERS = 4096;
static constexpr uint32_t FAT16_MAX_CLUSTERS = 65500;
static constexpr uint32_t MAX_FAT16_SECTORS = 4000000;  // ~1953 MiB (< 2 GiB signed & FAT16 bounds)

static std::string make_83_name(const std::wstring& wname, std::set<std::string>& used) {
    fs::path p(wname);
    std::wstring wbase = p.stem().wstring();
    std::wstring wext = p.extension().wstring();

    auto clean_ascii = [](const std::wstring& src) -> std::string {
        std::string out;
        for (wchar_t wc : src) {
            if (wc >= L'a' && wc <= L'z') out.push_back(static_cast<char>(wc - L'a' + L'A'));
            else if (wc >= L'A' && wc <= L'Z') out.push_back(static_cast<char>(wc));
            else if (wc >= L'0' && wc <= L'9') out.push_back(static_cast<char>(wc));
            else if (wc == L'_' || wc == L'-' || wc == L'$' || wc == L'@' || wc == L'~') {
                out.push_back(static_cast<char>(wc));
            }
        }
        return out;
    };

    std::string cb = clean_ascii(wbase);
    if (cb.empty()) cb = "FILE";
    if (!wext.empty() && wext[0] == L'.') wext = wext.substr(1);
    std::string ce = clean_ascii(wext);
    if (ce.size() > 3) ce.resize(3);

    auto pad = [](std::string s, size_t n) {
        if (s.size() > n) s.resize(n);
        s.resize(n, ' ');
        return s;
    };

    std::string cand = pad(cb, 8) + pad(ce, 3);
    if (used.insert(cand).second) return cand;

    for (int idx = 1; idx < 9999; ++idx) {
        std::string suf = "~" + std::to_string(idx);
        std::string pref = cb.substr(0, 8 - std::min<size_t>(8, suf.size())) + suf;
        cand = pad(pref, 8) + pad(ce, 3);
        if (used.insert(cand).second) return cand;
    }
    throw std::runtime_error("Could not allocate unique 8.3 short name");
}

static uint8_t lfn_checksum(const std::string& short11) {
    uint8_t s = 0;
    for (int i = 0; i < 11; ++i) {
        s = static_cast<uint8_t>(((s & 1) << 7) + (s >> 1) + static_cast<uint8_t>(short11[i]));
    }
    return s;
}

static void append_lfn_entries(std::vector<uint8_t>& out, const std::wstring& wname, const std::string& short11) {
    auto rtrim = [](std::string s) {
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    };
    std::string b8 = rtrim(short11.substr(0, 8));
    std::string e3 = rtrim(short11.substr(8, 3));
    std::string canon = e3.empty() ? b8 : (b8 + "." + e3);
    if (wname.size() == canon.size()) {
        bool exact = true;
        for (size_t i = 0; i < canon.size(); ++i) {
            if (wname[i] != static_cast<wchar_t>(static_cast<unsigned char>(canon[i]))) {
                exact = false;
                break;
            }
        }
        if (exact) return;
    }

    std::vector<uint16_t> u16;
    for (wchar_t wc : wname) u16.push_back(static_cast<uint16_t>(wc));
    u16.push_back(0);
    while (u16.size() % 13 != 0) u16.push_back(0xFFFFu);

    uint8_t chk = lfn_checksum(short11);
    size_t num_entries = u16.size() / 13;
    for (size_t seq = num_entries; seq >= 1; --seq) {
        const uint16_t* chunk = u16.data() + (seq - 1) * 13;
        uint8_t ent[32]{};
        ent[0] = static_cast<uint8_t>(seq | (seq == num_entries ? 0x40 : 0x00));
        std::memcpy(ent + 1, chunk + 0, 10);
        ent[11] = 0x0F;
        ent[13] = chk;
        std::memcpy(ent + 14, chunk + 5, 12);
        std::memcpy(ent + 28, chunk + 11, 4);
        out.insert(out.end(), ent, ent + 32);
    }
}

void VirtualSDCard::read_single_sector(uint32_t lba, uint8_t* out) {
    auto dit = _dirty_sectors.find(lba);
    if (dit != _dirty_sectors.end()) {
        std::memcpy(out, dit->second.data(), SECTOR_SIZE);
        return;
    }
    if (lba >= _total_sectors) {
        std::memset(out, 0, SECTOR_SIZE);
        return;
    }
    if (lba < _header_sectors) {
        std::memcpy(out, _header_img.data() + size_t(lba) * SECTOR_SIZE, SECTOR_SIZE);
        return;
    }
    auto drit = _dir_sectors.find(lba);
    if (drit != _dir_sectors.end()) {
        std::memcpy(out, drit->second.data(), SECTOR_SIZE);
        return;
    }

    auto it = std::upper_bound(_extents.begin(), _extents.end(), lba,
                               [](uint32_t v, const FileExtent& e) { return v < e.start_lba; });
    if (it != _extents.begin()) {
        --it;
        if (lba >= it->start_lba && lba < it->end_lba) {
            uint64_t off = uint64_t(lba - it->start_lba) * SECTOR_SIZE;
            if (off >= it->file_size) {
                std::memset(out, 0, SECTOR_SIZE);
                return;
            }
            FILE* fp = _wfopen(it->host_path.c_str(), L"rb");
            if (!fp) {
                std::memset(out, 0, SECTOR_SIZE);
                return;
            }
            _fseeki64(fp, static_cast<long long>(off), SEEK_SET);
            size_t got = fread(out, 1, SECTOR_SIZE, fp);
            fclose(fp);
            if (got < SECTOR_SIZE) std::memset(out + got, 0, SECTOR_SIZE - got);
            return;
        }
    }
    std::memset(out, 0, SECTOR_SIZE);
}

void VirtualSDCard::read_sectors(uint32_t lba, uint32_t count, uint8_t* out) {
    _read_sectors_count += count;
    if (count == 0) return;
    if (count == 1) {
        read_single_sector(lba, out);
        return;
    }

    uint32_t i = 0;
    while (i < count) {
        uint32_t s = lba + i;
        if (s < _total_sectors && s >= _header_sectors &&
            _dirty_sectors.find(s) == _dirty_sectors.end() &&
            _dir_sectors.find(s) == _dir_sectors.end()) {
            auto it = std::upper_bound(_extents.begin(), _extents.end(), s,
                                       [](uint32_t v, const FileExtent& e) { return v < e.start_lba; });
            if (it != _extents.begin()) {
                --it;
                if (s >= it->start_lba && s < it->end_lba) {
                    uint32_t run_max = std::min(count - i, it->end_lba - s);
                    uint32_t run = 0;
                    while (run < run_max && _dirty_sectors.find(s + run) == _dirty_sectors.end()) {
                        ++run;
                    }
                    if (run > 1) {
                        uint64_t foff = uint64_t(s - it->start_lba) * SECTOR_SIZE;
                        size_t want = size_t(run) * SECTOR_SIZE;
                        uint8_t* dst = out + size_t(i) * SECTOR_SIZE;
                        size_t got = 0;
                        FILE* fp = _wfopen(it->host_path.c_str(), L"rb");
                        if (fp) {
                            _fseeki64(fp, static_cast<long long>(foff), SEEK_SET);
                            got = fread(dst, 1, want, fp);
                            fclose(fp);
                        }
                        if (got < want) std::memset(dst + got, 0, want - got);
                        i += run;
                        continue;
                    }
                }
            }
        }
        read_single_sector(s, out + size_t(i) * SECTOR_SIZE);
        ++i;
    }
}

void VirtualSDCard::write_sectors(uint32_t lba, const uint8_t* data, uint32_t count) {
    _write_sectors_count += count;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t sec = lba + i;
        if (sec < _total_sectors) {
            std::vector<uint8_t> buf(SECTOR_SIZE);
            std::memcpy(buf.data(), data + size_t(i) * SECTOR_SIZE, SECTOR_SIZE);
            _dirty_sectors[sec] = std::move(buf);
        }
    }
}

std::unique_ptr<VirtualSDCard> VirtualSDCard::from_directory(const std::wstring& host_dir_in, uint32_t min_size_mb) {
    std::error_code ec;
    fs::path root_path = fs::weakly_canonical(fs::path(host_dir_in), ec);
    if (ec) root_path = fs::path(host_dir_in);
    if (!fs::is_directory(root_path, ec)) {
        throw std::runtime_error("SD directory does not exist");
    }

    std::vector<uint64_t> file_sizes;
    std::vector<std::wstring> files;
    uint64_t dir_count = 1;
    uint64_t total_payload = 0;

    for (fs::recursive_directory_iterator it(root_path, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) continue;
        if (it->is_directory(ec)) {
            ++dir_count;
        } else if (it->is_regular_file(ec)) {
            uint64_t sz = it->file_size(ec);
            if (ec) continue;
            file_sizes.push_back(sz);
            total_payload += sz;
            std::wstring rel = fs::relative(it->path(), root_path, ec).wstring();
            std::replace(rel.begin(), rel.end(), L'\\', L'/');
            files.push_back(std::move(rel));
        }
    }

    uint32_t chosen_spc = 0;
    uint64_t est_clusters = 0;
    uint64_t subdir_slack = std::max<uint64_t>(128, dir_count * 2);
    for (uint32_t spc : {8u, 16u, 32u, 64u}) {
        uint64_t cbytes = uint64_t(spc) * SECTOR_SIZE;
        uint64_t fc = 0;
        for (uint64_t sz : file_sizes) {
            if (sz > 0) fc += (sz + cbytes - 1) / cbytes;
        }
        uint64_t need = fc + subdir_slack;
        uint64_t usable = std::min<uint64_t>(FAT16_MAX_CLUSTERS - 128, (MAX_FAT16_SECTORS - 1024) / spc);
        if (need <= usable) {
            chosen_spc = spc;
            est_clusters = need;
            break;
        }
    }

    if (chosen_spc == 0) {
        double mb = static_cast<double>(total_payload) / (1024.0 * 1024.0);
        throw std::runtime_error("Folder size (" + std::to_string(int(mb)) +
                                 " MB) exceeds FAT16 limit (~1950 MB). Choose a smaller subfolder.");
    }

    uint32_t spc = chosen_spc;
    uint32_t cluster_bytes = spc * SECTOR_SIZE;
    uint32_t reserved_sectors = 1;
    uint32_t root_entries = 512;
    uint32_t root_sectors = (root_entries * 32) / SECTOR_SIZE;
    uint32_t num_fats = 2;

    uint64_t min_sectors_fat16 = reserved_sectors + root_sectors + 512 + uint64_t(FAT16_MIN_CLUSTERS) * spc;
    uint64_t req_sectors = reserved_sectors + root_sectors + 512 +
                           std::max<uint64_t>((uint64_t(min_size_mb) * 1024ULL * 1024ULL) / SECTOR_SIZE,
                                              est_clusters * spc + 2048ULL * spc);
    uint32_t total_sectors = static_cast<uint32_t>(std::min<uint64_t>(MAX_FAT16_SECTORS, std::max(min_sectors_fat16, req_sectors)));

    uint32_t approx_clusters = std::clamp<uint32_t>((total_sectors - reserved_sectors - root_sectors) / spc,
                                                    FAT16_MIN_CLUSTERS, FAT16_MAX_CLUSTERS);
    uint32_t fat_sectors = ((approx_clusters + 2) * 2 + SECTOR_SIZE - 1) / SECTOR_SIZE;
    uint32_t root_start_lba = reserved_sectors + num_fats * fat_sectors;
    uint32_t data_start_lba = root_start_lba + root_sectors;
    uint32_t max_clusters = std::min<uint32_t>(FAT16_MAX_CLUSTERS, (total_sectors - data_start_lba) / spc);
    total_sectors = data_start_lba + max_clusters * spc;

    std::vector<uint8_t> fat(size_t(fat_sectors) * SECTOR_SIZE, 0);
    fat[0] = 0xF8; fat[1] = 0xFF;
    fat[2] = 0xFF; fat[3] = 0xFF;

    std::unordered_map<uint32_t, std::vector<uint8_t>> dir_sectors;
    std::vector<FileExtent> extents;
    uint32_t next_cluster = 2;

    auto alloc_fat_chain = [&](uint32_t n_clust) -> uint32_t {
        if (n_clust == 0) return 0;
        if (next_cluster + n_clust > max_clusters + 2) {
            throw std::runtime_error("VirtualSDCard cluster limit exceeded");
        }
        uint32_t first = next_cluster;
        for (uint32_t i = 0; i < n_clust; ++i) {
            uint32_t c = next_cluster + i;
            uint16_t nxt = (i + 1 < n_clust) ? static_cast<uint16_t>(c + 1) : 0xFFFFu;
            std::memcpy(fat.data() + size_t(c) * 2, &nxt, 2);
        }
        next_cluster += n_clust;
        return first;
    };

    auto alloc_bytes_clusters = [&](const std::vector<uint8_t>& raw) -> uint32_t {
        if (raw.empty()) return 0;
        uint32_t n_clust = static_cast<uint32_t>((raw.size() + cluster_bytes - 1) / cluster_bytes);
        uint32_t first = alloc_fat_chain(n_clust);
        for (uint32_t ci = 0; ci < n_clust; ++ci) {
            uint32_t c = first + ci;
            uint32_t base_lba = data_start_lba + (c - 2) * spc;
            for (uint32_t si = 0; si < spc; ++si) {
                size_t off = size_t(ci) * cluster_bytes + size_t(si) * SECTOR_SIZE;
                std::vector<uint8_t> sec(SECTOR_SIZE, 0);
                if (off < raw.size()) {
                    size_t n = std::min<size_t>(SECTOR_SIZE, raw.size() - off);
                    std::memcpy(sec.data(), raw.data() + off, n);
                }
                dir_sectors[base_lba + si] = std::move(sec);
            }
        }
        return first;
    };

    auto alloc_file_extent = [&](const std::wstring& fp, uint64_t fsize) -> uint32_t {
        if (fsize == 0) return 0;
        uint32_t n_clust = static_cast<uint32_t>((fsize + cluster_bytes - 1) / cluster_bytes);
        uint32_t first = alloc_fat_chain(n_clust);
        uint32_t start_lba = data_start_lba + (first - 2) * spc;
        extents.push_back(FileExtent{start_lba, start_lba + n_clust * spc, fp, fsize});
        return first;
    };

    const size_t max_root = size_t(root_entries) * 32;

    struct DirBuildResult {
        std::vector<uint8_t> bytes;
        std::vector<uint32_t> child_lba0s;
    };

    auto build_dir = [&](auto& self, const fs::path& dp, bool is_root) -> DirBuildResult {
        DirBuildResult res;
        std::set<std::string> used83;
        if (!is_root) {
            uint8_t dot[32]{};
            std::memcpy(dot, ".          ", 11);
            dot[11] = 0x10;
            res.bytes.insert(res.bytes.end(), dot, dot + 32);
            uint8_t dotdot[32]{};
            std::memcpy(dotdot, "..         ", 11);
            dotdot[11] = 0x10;
            res.bytes.insert(res.bytes.end(), dotdot, dotdot + 32);
        }

        std::vector<fs::directory_entry> entries;
        std::error_code lec;
        for (fs::directory_iterator it(dp, fs::directory_options::skip_permission_denied, lec), end;
             it != end; it.increment(lec)) {
            if (!lec) entries.push_back(*it);
        }
        std::sort(entries.begin(), entries.end(), [](const fs::directory_entry& a, const fs::directory_entry& b) {
            return a.path().filename().wstring() < b.path().filename().wstring();
        });

        for (const auto& de : entries) {
            std::wstring name = de.path().filename().wstring();
            std::error_code dec;
            if (de.is_directory(dec)) {
                std::string s11 = make_83_name(name, used83);
                std::vector<uint8_t> entry_buf;
                append_lfn_entries(entry_buf, name, s11);
                if (is_root && res.bytes.size() + entry_buf.size() + 32 > max_root) {
                    throw std::runtime_error(
                        "Root directory exceeds FAT16 512-entry limit (including long filenames). Move files into subfolders.");
                }
                DirBuildResult sub = self(self, de.path(), false);
                uint32_t sub_clust = alloc_bytes_clusters(sub.bytes);
                if (sub_clust >= 2) {
                    uint32_t lba0 = data_start_lba + (sub_clust - 2) * spc;
                    uint16_t sc16 = static_cast<uint16_t>(sub_clust);
                    std::memcpy(dir_sectors[lba0].data() + 26, &sc16, 2);
                    for (uint32_t clba0 : sub.child_lba0s) {
                        std::memcpy(dir_sectors[clba0].data() + 32 + 26, &sc16, 2);
                    }
                    res.child_lba0s.push_back(lba0);
                }
                uint8_t ent[32]{};
                std::memcpy(ent, s11.data(), 11);
                ent[11] = 0x10;
                uint16_t sc16 = static_cast<uint16_t>(sub_clust);
                std::memcpy(ent + 26, &sc16, 2);
                entry_buf.insert(entry_buf.end(), ent, ent + 32);
                res.bytes.insert(res.bytes.end(), entry_buf.begin(), entry_buf.end());
            } else if (de.is_regular_file(dec)) {
                uint64_t fsize = de.file_size(dec);
                if (dec) continue;
                std::string s11 = make_83_name(name, used83);
                std::vector<uint8_t> entry_buf;
                append_lfn_entries(entry_buf, name, s11);
                if (is_root && res.bytes.size() + entry_buf.size() + 32 > max_root) {
                    throw std::runtime_error(
                        "Root directory exceeds FAT16 512-entry limit (including long filenames). Move files into subfolders.");
                }
                uint32_t fc = alloc_file_extent(de.path().wstring(), fsize);
                uint8_t ent[32]{};
                std::memcpy(ent, s11.data(), 11);
                ent[11] = 0x20;
                uint16_t fc16 = static_cast<uint16_t>(fc);
                uint32_t sz32 = static_cast<uint32_t>(std::min<uint64_t>(fsize, 0xFFFFFFFFULL));
                std::memcpy(ent + 26, &fc16, 2);
                std::memcpy(ent + 28, &sz32, 4);
                entry_buf.insert(entry_buf.end(), ent, ent + 32);
                res.bytes.insert(res.bytes.end(), entry_buf.begin(), entry_buf.end());
            }
        }
        return res;
    };

    DirBuildResult root_res = build_dir(build_dir, root_path, true);

    std::vector<uint8_t> header_img(size_t(data_start_lba) * SECTOR_SIZE, 0);
    std::memcpy(header_img.data() + size_t(root_start_lba) * SECTOR_SIZE, root_res.bytes.data(), root_res.bytes.size());
    for (uint32_t fi = 0; fi < num_fats; ++fi) {
        std::memcpy(header_img.data() + size_t(reserved_sectors + fi * fat_sectors) * SECTOR_SIZE, fat.data(), fat.size());
    }

    // FAT16 BPB at LBA 0
    uint8_t* bpb = header_img.data();
    bpb[0] = 0xEB; bpb[1] = 0x3C; bpb[2] = 0x90;
    std::memcpy(bpb + 3, "BESTASD ", 8);
    auto put16 = [&](size_t off, uint16_t v) { std::memcpy(bpb + off, &v, 2); };
    auto put32 = [&](size_t off, uint32_t v) { std::memcpy(bpb + off, &v, 4); };
    put16(11, SECTOR_SIZE);
    bpb[13] = static_cast<uint8_t>(spc);
    put16(14, static_cast<uint16_t>(reserved_sectors));
    bpb[16] = static_cast<uint8_t>(num_fats);
    put16(17, static_cast<uint16_t>(root_entries));
    put16(19, total_sectors < 65536 ? static_cast<uint16_t>(total_sectors) : 0);
    bpb[21] = 0xF8;
    put16(22, static_cast<uint16_t>(fat_sectors));
    put16(24, 32);
    put16(26, 64);
    put32(28, 0);
    put32(32, total_sectors >= 65536 ? total_sectors : 0);
    bpb[36] = 0x80;
    bpb[38] = 0x29;
    put32(39, 0x20261213u);
    std::memcpy(bpb + 43, "BESTA_SD   ", 11);
    std::memcpy(bpb + 54, "FAT16   ", 8);
    bpb[510] = 0x55;
    bpb[511] = 0xAA;

    std::sort(extents.begin(), extents.end(), [](const FileExtent& a, const FileExtent& b) {
        return a.start_lba < b.start_lba;
    });

    auto sd = std::make_unique<VirtualSDCard>();
    sd->_header_img = std::move(header_img);
    sd->_header_sectors = data_start_lba;
    sd->_dir_sectors = std::move(dir_sectors);
    sd->_extents = std::move(extents);
    sd->_host_dir = root_path.wstring();
    sd->_files = std::move(files);
    sd->_total_sectors = total_sectors;
    return sd;
}

bool VirtualSDCard::read_root_file(const std::string& dos_name_83, std::vector<uint8_t>& out) {
    out.clear();

    // Format uppercase 11-byte 8.3 directory name (e.g., "SYSBENCH.TXT" -> "SYSBENCHTXT")
    std::string target(11, ' ');
    size_t dot = dos_name_83.find('.');
    std::string base = (dot == std::string::npos) ? dos_name_83 : dos_name_83.substr(0, dot);
    std::string ext = (dot == std::string::npos) ? "" : dos_name_83.substr(dot + 1);
    auto to_upper = [](char ch) -> char {
        return (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - 'a' + 'A') : ch;
    };
    for (size_t i = 0; i < std::min<size_t>(8, base.size()); ++i) target[i] = to_upper(base[i]);
    for (size_t i = 0; i < std::min<size_t>(3, ext.size()); ++i) target[8 + i] = to_upper(ext[i]);

    uint8_t bpb[SECTOR_SIZE]{};
    read_single_sector(0, bpb);
    if (bpb[510] != 0x55 || bpb[511] != 0xAA) return false;

    uint16_t bytes_per_sec = 0, rsvd_sec = 0, root_entries = 0, fat_secs = 0;
    std::memcpy(&bytes_per_sec, bpb + 11, 2);
    uint8_t spc = bpb[13];
    std::memcpy(&rsvd_sec, bpb + 14, 2);
    uint8_t num_fats = bpb[16];
    std::memcpy(&root_entries, bpb + 17, 2);
    std::memcpy(&fat_secs, bpb + 22, 2);
    if (bytes_per_sec != SECTOR_SIZE || spc == 0 || fat_secs == 0 || root_entries == 0) return false;

    uint32_t root_start = rsvd_sec + uint32_t(num_fats) * fat_secs;
    uint32_t root_secs = (uint32_t(root_entries) * 32u + SECTOR_SIZE - 1u) / SECTOR_SIZE;
    uint32_t data_start = root_start + root_secs;

    uint16_t start_clust = 0;
    uint32_t file_size = 0;
    bool found = false;
    uint8_t sec[SECTOR_SIZE]{};
    for (uint32_t s = 0; s < root_secs && !found; ++s) {
        read_single_sector(root_start + s, sec);
        for (size_t off = 0; off < SECTOR_SIZE; off += 32) {
            uint8_t first = sec[off];
            if (first == 0x00) {
                s = root_secs;
                break;
            }
            if (first == 0xE5 || sec[off + 11] == 0x0F || (sec[off + 11] & 0x18) != 0) continue;
            if (std::memcmp(sec + off, target.data(), 11) == 0) {
                std::memcpy(&start_clust, sec + off + 26, 2);
                std::memcpy(&file_size, sec + off + 28, 4);
                found = true;
                break;
            }
        }
    }
    if (!found) return false;
    if (file_size == 0 || start_clust < 2) return true;

    std::vector<uint8_t> fat_buf(size_t(fat_secs) * SECTOR_SIZE);
    for (uint32_t s = 0; s < fat_secs; ++s) {
        read_single_sector(rsvd_sec + s, fat_buf.data() + size_t(s) * SECTOR_SIZE);
    }

    out.reserve(file_size);
    uint16_t clust = start_clust;
    uint32_t guard = 0;
    while (clust >= 2 && clust < 0xFFF8u && out.size() < file_size && guard < 65536) {
        uint32_t base_lba = data_start + uint32_t(clust - 2) * spc;
        for (uint32_t si = 0; si < spc && out.size() < file_size; ++si) {
            read_single_sector(base_lba + si, sec);
            size_t take = std::min<size_t>(SECTOR_SIZE, file_size - out.size());
            out.insert(out.end(), sec, sec + take);
        }
        size_t fat_off = size_t(clust) * 2;
        if (fat_off + 2 > fat_buf.size()) break;
        std::memcpy(&clust, fat_buf.data() + fat_off, 2);
        ++guard;
    }
    return out.size() == file_size;
}
