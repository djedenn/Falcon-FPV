#include "radio/usb_probe.hpp"

#include <libusb.h>

#include <cstdio>
#include <fstream>
#include <sstream>

namespace falcon {

namespace {

struct KnownRealtekId {
    uint16_t pid;
    const char* name;
};

constexpr KnownRealtekId kKnownPids[] = {
    {0x8812, "RTL8812AU"},
    {0x881a, "RTL8812AU-VS / RTL8812EU"},
    {0x0811, "RTL8811AU"},
    {0xa811, "RTL8811AU"},
    {0xb811, "RTL8811AU / 8821AU"},
    {0x8813, "RTL8814AU"},
    {0xb812, "RTL8822BU"},
    {0xb82c, "RTL8822BU"},
    {0xc812, "RTL8812CU"},
    {0xc82c, "RTL8822CU"},
    {0xa81a, "RTL8812EU (BL-M8812EU2)"},
    {0xe822, "RTL8822EU"},
    {0xa82a, "RTL8822EU"},
};

const char* lookup_realtek_name(uint16_t vid, uint16_t pid)
{
    if (vid != 0x0bda) return nullptr;
    for (const auto& k : kKnownPids) {
        if (k.pid == pid) return k.name;
    }
    return nullptr;
}

} // namespace

std::vector<AdapterInfo> UsbProbe::scan()
{
    std::vector<AdapterInfo> out;

    libusb_context* ctx = nullptr;
    if (libusb_init(&ctx) != 0) {
        return out;
    }

    libusb_device** list = nullptr;
    ssize_t cnt = libusb_get_device_list(ctx, &list);
    for (ssize_t i = 0; i < cnt; ++i) {
        libusb_device* dev = list[i];
        libusb_device_descriptor desc{};
        if (libusb_get_device_descriptor(dev, &desc) != 0) {
            continue;
        }
        const char* chip_name = lookup_realtek_name(desc.idVendor, desc.idProduct);
        if (!chip_name) {
            continue;
        }

        AdapterInfo info;
        info.vid = desc.idVendor;
        info.pid = desc.idProduct;
        info.bus = libusb_get_bus_number(dev);
        info.port = libusb_get_port_number(dev);
        info.product_name = chip_name;

        libusb_device_handle* handle = nullptr;
        int rc = libusb_open(dev, &handle);
        if (rc == 0 && handle) {
            info.bind_state = AdapterBindState::Ready;
            info.detail = "libusb ready";
            libusb_close(handle);
        } else {
#ifdef _WIN32
            if (rc == LIBUSB_ERROR_NOT_SUPPORTED || rc == LIBUSB_ERROR_ACCESS) {
                info.bind_state = AdapterBindState::WinUsbRequired;
                info.detail = std::string("WinUSB/Zadig driver required (") + libusb_error_name(rc) + ")";
            } else {
                info.bind_state = AdapterBindState::OpenError;
                info.detail = libusb_error_name(rc);
            }
#else
            if (rc == LIBUSB_ERROR_ACCESS) {
                info.bind_state = AdapterBindState::UdevPermissionDenied;
                info.detail = "udev permission denied — install 80-falcon.rules";
            } else {
                info.bind_state = AdapterBindState::OpenError;
                info.detail = libusb_error_name(rc);
            }
#endif
        }
        out.push_back(std::move(info));
    }

    if (list) {
        libusb_free_device_list(list, 1);
    }
    libusb_exit(ctx);
    return out;
}

std::string UsbProbe::udev_rules_content()
{
    std::ostringstream ss;
    ss << "# Falcon Studio — Realtek 8812AU/8812EU/8822BU/8822CU userspace libusb permissions\n"
       << "# Install: sudo cp 80-falcon.rules /etc/udev/rules.d/ && sudo udevadm control --reload-rules && sudo udevadm trigger\n";
    for (const auto& k : kKnownPids) {
        char line[256];
        std::snprintf(line, sizeof(line),
                      "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"0bda\", ATTR{idProduct}==\"%04x\", "
                      "MODE=\"0666\", GROUP=\"plugdev\", TAG+=\"uaccess\" # %s\n",
                      k.pid, k.name);
        ss << line;
    }
    return ss.str();
}

bool UsbProbe::generate_udev_rules(const std::string& out_path, std::string& err)
{
    std::ofstream f(out_path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        err = "Failed to write " + out_path;
        return false;
    }
    f << udev_rules_content();
    f.flush();
    if (!f.good()) {
        err = "Write failed for " + out_path;
        return false;
    }
    return true;
}

} // namespace falcon
