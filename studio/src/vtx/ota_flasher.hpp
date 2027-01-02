#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace falcon {

constexpr uint32_t kUbootEndOffset = 0x00050000u; // 0x00000..0x50000 MUST NEVER BE TOUCHED
constexpr uint32_t kKernelMaxSize  = 0x00200000u; // 2 MiB uImage limit (mtd2)
constexpr uint32_t kRootfsMaxSize  = 0x00800000u; // 8 MiB rootfs limit (mtd3)

struct PartitionSpec {
    std::string name;
    std::string mtd_dev;
    uint32_t offset = 0;
    uint32_t max_size = 0;
};

const std::vector<PartitionSpec>& mario_aio_partitions();

struct OtaValidationResult {
    bool ok = false;
    bool uboot_blocked = false;
    bool size_exceeded = false;
    bool sha256_mismatch = false;
    uint64_t file_size = 0;
    std::string computed_sha256;
    std::string error;
};

class OtaSafetyValidator {
public:
    static OtaValidationResult validate(const std::string& image_path,
                                        uint32_t target_offset,
                                        uint32_t partition_max_size,
                                        const std::string& expected_sha256_hex = "");
};

enum class OtaTransport : uint8_t {
    Http = 0,
    SshScp,
};

struct OtaFlashRequest {
    OtaTransport transport = OtaTransport::Http; // Streaming POST /api/v1/ota (no SSH password)
    std::string host = "192.168.1.10";
    uint16_t http_port = 8080;
    std::string ssh_user = "root";
    std::string ssh_password;
    uint16_t ssh_port = 22;
    std::string image_path;
    PartitionSpec partition;
    std::string kernel_path;
    std::string expected_sha256;
    /* Expected running firmware identity (from falcon-release.json next to the image). */
    std::string expected_commit;
    std::string expected_build_time;
    bool verify_running_commit = true;
    int reboot_timeout_s = 45;
    bool lipo_confirmed = false;
    bool reboot_after_flash = true;
    bool allow_ssh_fallback = true;
};

struct FalconBundleInfo {
    bool found = false;
    std::string bundle_dir;
    std::string config_path;
    std::vector<std::string> files;
    std::string timestamp;
};

struct FirmwareReleaseInfo {
    bool found = false;
    std::string commit;
    std::string build_time;
    std::string version;
    bool dirty = false;
};

enum class OtaFlashOutcome : uint8_t {
    Failed = 0,    // validation / upload / VTX write error (HTTP non-200 or transport failure)
    Verified,      // reconnected after reboot and live fw_commit/build_time match the image
    Unverified,    // flashed, but cannot be verified (e.g. image manifest commit missing)
    Mismatch,      // came back on an old/different commit -> Flash Not Applied / Rolled Back
    Timeout,       // did not reconnect/report expected commit within deadline
};

struct OtaFlashResult {
    bool ok = false;
    bool verified = false;
    OtaFlashOutcome outcome = OtaFlashOutcome::Failed;
    std::string sha256;
    std::string expected_commit;
    std::string running_commit;
    std::string running_build_time;
    std::string last_ota_error;
    std::string detail;
};

struct ApipaUsbNic {
    bool found = false;
    std::string alias;
    std::string ip;
};

bool probe_vtx_usb_ssh(const std::string& host, uint16_t port = 22, int timeout_ms = 250);
std::string discover_usb_vtx_host(const std::string& preferred_host,
                                  uint16_t http_port = 8080,
                                  int timeout_ms = 250);
ApipaUsbNic detect_apipa_usb_nic();
bool fix_apipa_usb_nic_elevated(const std::string& alias);
FalconBundleInfo find_latest_falcon_bundle();
std::string read_firmware_release_commit(const std::string& firmware_dir);
FirmwareReleaseInfo read_firmware_release_info(const std::string& firmware_dir);

std::string format_flash_step_message(int step, const std::string& detail = "", int elapsed_s = -1);

OtaFlashResult execute_safe_ota_flash(
    const OtaFlashRequest& req,
    const std::function<void(float progress, const std::string& stage)>& on_progress);

} // namespace falcon
