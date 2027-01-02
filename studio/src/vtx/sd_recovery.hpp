#pragma once

#include "util/falcon_cfg.hpp"

#include <string>
#include <vector>

namespace falcon {

struct RemovableDrive {
    std::string path;
    std::string label;
};

std::vector<RemovableDrive> enumerate_removable_drives();

bool write_recovery_safe_mode_marker(const std::string& sd_root, std::string& out_file, std::string& err);
bool write_recovery_reset_marker(const std::string& sd_root, std::string& out_file, std::string& err);
bool write_recovery_falcon_json(const std::string& sd_root, FalconAirConfig cfg,
                                std::string& out_file, std::string& err);

} // namespace falcon
