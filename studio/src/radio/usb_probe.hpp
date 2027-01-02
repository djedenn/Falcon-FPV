#pragma once

#include "app_state.hpp"

#include <string>
#include <vector>

namespace falcon {

class UsbProbe {
public:
    static std::vector<AdapterInfo> scan();
    static bool generate_udev_rules(const std::string& out_path, std::string& err);
    static std::string udev_rules_content();
};

} // namespace falcon
