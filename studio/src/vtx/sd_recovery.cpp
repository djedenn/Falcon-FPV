#include "vtx/sd_recovery.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <vector>

namespace falcon {

#ifndef _WIN32
namespace {

std::string read_trimmed_line(const std::string& path)
{
    std::ifstream f(path);
    std::string line;
    if (!f || !std::getline(f, line)) return {};
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

bool block_device_removable(const std::string& dev)
{
    const std::string prefix = "/dev/";
    if (dev.rfind(prefix, 0) != 0 || dev.size() <= prefix.size()) return false;
    std::string base = dev.substr(prefix.size());
    if (base.find('/') != std::string::npos) return false;

    auto check = [](const std::string& name) -> int {
        const std::string val = read_trimmed_line("/sys/class/block/" + name + "/removable");
        if (val == "1") return 1;
        if (val == "0") return 0;
        return -1;
    };
    int r = check(base);
    if (r == 1) return true;

    std::string parent = base;
    const size_t ppos = parent.rfind('p');
    if (parent.rfind("mmcblk", 0) == 0 && ppos != std::string::npos) {
        parent = parent.substr(0, ppos);
    } else {
        while (!parent.empty() && std::isdigit(static_cast<unsigned char>(parent.back()))) {
            parent.pop_back();
        }
    }
    if (parent.empty() || parent == base) return false;
    r = check(parent);
    if (r < 0) {
        const std::string sys_val = read_trimmed_line("/sys/block/" + parent + "/removable");
        if (sys_val == "1") return true;
    }
    return r == 1;
}

bool removable_fstype(const std::string& fstype)
{
    return fstype == "vfat" || fstype == "exfat" || fstype == "msdos" ||
           fstype == "fat" || fstype == "fuseblk" || fstype == "ntfs" ||
           fstype == "ntfs3" || fstype == "iso9660" || fstype == "udf";
}

} // namespace
#endif

std::vector<RemovableDrive> enumerate_removable_drives()
{
    std::vector<RemovableDrive> drives;
#ifdef _WIN32
    char buf[512] = {};
    DWORD len = GetLogicalDriveStringsA(sizeof(buf) - 1, buf);
    for (const char* p = buf; p < buf + len && *p; p += std::strlen(p) + 1) {
        UINT type = GetDriveTypeA(p);
        if (type == DRIVE_REMOVABLE) {
            char vol[128] = {};
            GetVolumeInformationA(p, vol, sizeof(vol), nullptr, nullptr, nullptr, nullptr, 0);
            RemovableDrive d;
            d.path = p;
            d.label = vol[0] ? std::string(vol) : "Removable microSD";
            drives.push_back(std::move(d));
        }
    }
#else
    // Only enumerate real removable block-device mounts (sysfs removable=1 or
    // removable filesystems under /media//run/media). Never list arbitrary /mnt dirs.
    std::ifstream mounts("/proc/mounts");
    std::string line;
    std::set<std::string> seen;
    while (std::getline(mounts, line)) {
        std::istringstream iss(line);
        std::string dev, mountpoint, fstype, opts;
        if (!(iss >> dev >> mountpoint >> fstype >> opts)) continue;
        if (mountpoint.rfind("/media/", 0) != 0 &&
            mountpoint.rfind("/run/media/", 0) != 0 &&
            mountpoint.rfind("/mnt/", 0) != 0) {
            continue;
        }
        const bool under_auto = (mountpoint.rfind("/media/", 0) == 0 ||
                                 mountpoint.rfind("/run/media/", 0) == 0);
        const bool removable = block_device_removable(dev) ||
                               (under_auto && removable_fstype(fstype));
        if (!removable) continue;
        std::error_code ec;
        if (!std::filesystem::is_directory(mountpoint, ec)) continue;
        if (!seen.insert(mountpoint).second) continue;
        RemovableDrive d;
        d.path = mountpoint;
        d.label = std::filesystem::path(mountpoint).filename().string();
        drives.push_back(std::move(d));
    }
#endif
    return drives;
}

bool write_recovery_safe_mode_marker(const std::string& sd_root, std::string& out_file, std::string& err)
{
    if (sd_root.empty()) {
        err = "Target microSD path is empty";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(sd_root, ec)) {
        err = "Target path does not exist: " + sd_root;
        return false;
    }
    const auto p = std::filesystem::path(sd_root) / "FALCON_SAFE_MODE";
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        err = "Failed to open for writing: " + p.string();
        return false;
    }
    f << "FALCON_SAFE_MODE\n";
    f.flush();
    if (!f.good()) {
        err = "Write error on " + p.string();
        return false;
    }
    out_file = p.string();
    return true;
}

bool write_recovery_reset_marker(const std::string& sd_root, std::string& out_file, std::string& err)
{
    if (sd_root.empty()) {
        err = "Target microSD path is empty";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(sd_root, ec)) {
        err = "Target path does not exist: " + sd_root;
        return false;
    }
    const auto write_both = [&](const char *name, const char *body) -> bool {
        const auto p_txt = std::filesystem::path(sd_root) / (std::string(name) + ".txt");
        const auto p_legacy = std::filesystem::path(sd_root) / name;
        for (const auto &p : {p_txt, p_legacy}) {
            std::ofstream f(p, std::ios::binary | std::ios::trunc);
            if (!f.is_open()) {
                err = "Failed to open for writing: " + p.string();
                return false;
            }
            f << body;
            f.flush();
            if (!f.good()) {
                err = "Write error on " + p.string();
                return false;
            }
        }
        out_file = p_txt.string();
        return true;
    };
    if (!write_both("FALCON_RESET", "FALCON_RESET\n")) {
        return false;
    }
    return true;
}

bool write_recovery_falcon_json(const std::string& sd_root, FalconAirConfig cfg,
                                std::string& out_file, std::string& err)
{
    if (sd_root.empty()) {
        err = "Target microSD path is empty";
        return false;
    }
    if (!validate_config(cfg, true, &err)) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(sd_root, ec)) {
        err = "Target path does not exist: " + sd_root;
        return false;
    }
    const std::string json_str = config_to_json(cfg);
    const auto p = std::filesystem::path(sd_root) / "falcon.json";
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        err = "Failed to open for writing: " + p.string();
        return false;
    }
    f << json_str << "\n";
    f.flush();
    if (!f.good()) {
        err = "Write error on " + p.string();
        return false;
    }
    out_file = p.string();
    return true;
}

} // namespace falcon
