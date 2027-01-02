#include "vtx/ota_flasher.hpp"
#include "util/http_client.hpp"
#include "util/sha256.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shellapi.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace falcon {

const std::vector<PartitionSpec>& mario_aio_partitions()
{
    static const std::vector<PartitionSpec> kParts = {
        // 0x00000 - 0x50000 is U-Boot + U-Boot env: NEVER LISTED AS WRITABLE, HARD-BLOCKED
        {"kernel",      "/dev/mtd2", 0x00050000u, kKernelMaxSize}, // <= 0x200000
        {"rootfs",      "/dev/mtd3", 0x00250000u, kRootfsMaxSize}, // <= 0x800000
        {"rootfs_data", "/dev/mtd4", 0x00A50000u, 0x005B0000u},
    };
    return kParts;
}

static std::string to_lower_ascii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

OtaValidationResult OtaSafetyValidator::validate(const std::string& image_path,
                                                 uint32_t target_offset,
                                                 uint32_t partition_max_size,
                                                 const std::string& expected_sha256_hex)
{
    OtaValidationResult res;

    // ZERO-BRICK FLASH POLICY: hard-block any overlap with SPI NOR 0x00000 - 0x50000 (U-Boot)
    if (target_offset < kUbootEndOffset) {
        res.uboot_blocked = true;
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "BLOCKED: Target offset 0x%08X overlaps protected U-Boot region [0x00000-0x50000)",
                      target_offset);
        res.error = buf;
        return res;
    }

    if (partition_max_size == 0) {
        res.error = "Invalid partition max size (0)";
        return res;
    }

    // Check overflow on target_offset + partition_max_size
    if (static_cast<uint64_t>(target_offset) + static_cast<uint64_t>(partition_max_size) > 0x01000000ULL) {
        res.size_exceeded = true;
        res.error = "Partition range exceeds 16 MiB SPI NOR flash boundary";
        return res;
    }

    uint64_t file_size = 0;
    std::string digest;
    if (!Sha256::hash_file(image_path, digest, &file_size)) {
        res.error = "Unable to read image file: " + image_path;
        return res;
    }

    res.file_size = file_size;
    res.computed_sha256 = digest;

    if (file_size == 0) {
        res.error = "Image file is empty (0 bytes)";
        return res;
    }

    if (file_size > static_cast<uint64_t>(partition_max_size)) {
        res.size_exceeded = true;
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "BLOCKED: Image size %llu bytes exceeds partition limit %u bytes (0x%X)",
                      static_cast<unsigned long long>(file_size),
                      partition_max_size, partition_max_size);
        res.error = buf;
        return res;
    }

    if (!expected_sha256_hex.empty()) {
        const std::string exp = to_lower_ascii(expected_sha256_hex);
        if (exp.size() != 64 || exp != digest) {
            res.sha256_mismatch = true;
            res.error = "SHA-256 mismatch (expected " + exp + ", got " + digest + ")";
            return res;
        }
    }

    res.ok = true;
    return res;
}

static std::string shell_quote_arg(const std::string& s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

static int run_cmd_capture(const std::string& cmd, std::string& output,
                           const std::string& stdin_data = std::string())
{
    output.clear();
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_r = nullptr;
    HANDLE out_w = nullptr;
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) return -1;
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);

    HANDLE in_r = nullptr;
    HANDLE in_w = nullptr;
    if (!stdin_data.empty()) {
        if (!CreatePipe(&in_r, &in_w, &sa, 0)) {
            CloseHandle(out_r);
            CloseHandle(out_w);
            return -1;
        }
        SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    }
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = out_w;
    si.hStdError = out_w;
    si.hStdInput = in_r ? in_r : ((nul != INVALID_HANDLE_VALUE) ? nul : nullptr);

    PROCESS_INFORMATION pi{};
    std::vector<char> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back('\0');
    const BOOL ok = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(out_w);
    if (in_r) CloseHandle(in_r);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        if (in_w) CloseHandle(in_w);
        CloseHandle(out_r);
        return -1;
    }
    if (in_w) {
        DWORD wrote = 0;
        WriteFile(in_w, stdin_data.data(), static_cast<DWORD>(stdin_data.size()), &wrote, nullptr);
        CloseHandle(in_w);
    }

    char buf[512];
    DWORD got = 0;
    while (ReadFile(out_r, buf, sizeof(buf), &got, nullptr) && got > 0) {
        output.append(buf, static_cast<size_t>(got));
    }
    CloseHandle(out_r);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exit_code);
#else
    (void)stdin_data;
    FILE* pipe = popen((cmd + " 2>&1").c_str(), "r");
    if (!pipe) return -1;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
        output.append(buf);
    }
    return pclose(pipe);
#endif
}

static std::string resolve_tool(const char* exe)
{
#ifdef _WIN32
    char found[MAX_PATH * 4] = {0};
    DWORD n = SearchPathA(nullptr, exe, nullptr, static_cast<DWORD>(sizeof(found)), found, nullptr);
    if (n > 0 && n < sizeof(found)) return std::string(found, n);

    std::vector<std::filesystem::path> dirs;
    char module_path[MAX_PATH] = {0};
    DWORD m = GetModuleFileNameA(nullptr, module_path, MAX_PATH);
    if (m > 0 && m < MAX_PATH) {
        std::filesystem::path exe_dir = std::filesystem::path(std::string(module_path, m)).parent_path();
        dirs.push_back(exe_dir / "tools");
        dirs.push_back(exe_dir);
    }
    const char* env_names[] = {"ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"};
    const char* subdirs[] = {"PuTTY", "Programs\\PuTTY", "Programs\\PuTTY\\bin"};
    for (const char* env_name : env_names) {
        const char* base = std::getenv(env_name);
        if (!base || !*base) continue;
        for (const char* sub : subdirs) {
            dirs.push_back(std::filesystem::path(base) / sub);
        }
    }
    for (const auto& dir : dirs) {
        std::error_code ec;
        std::filesystem::path p = dir / exe;
        if (std::filesystem::is_regular_file(p, ec)) return p.string();
    }
    return {};
#else
    return exe;
#endif
}

static const std::string& plink_tool()
{
    static const std::string path = resolve_tool("plink.exe");
    return path;
}

static const std::string& pscp_tool()
{
    static const std::string path = resolve_tool("pscp.exe");
    return path;
}

static bool has_putty_tools()
{
#ifdef _WIN32
    return !plink_tool().empty() && !pscp_tool().empty();
#else
    return false;
#endif
}

struct TempPwFile {
    std::string path;
    explicit TempPwFile(const std::string& pw)
    {
        if (pw.empty()) return;
        std::error_code ec;
        const auto dir = std::filesystem::temp_directory_path(ec);
        if (ec) return;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path p = dir / ("falcon_pw_" + std::to_string(stamp) + ".tmp");
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return;
        f << pw << "\n";
        f.close();
        if (f) path = p.string();
    }
    ~TempPwFile()
    {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }
};

static bool ota_is_conn_reset_err(int err)
{
#ifdef _WIN32
    return err == WSAECONNRESET || err == WSAECONNABORTED;
#else
    return err == ECONNRESET || err == EPIPE;
#endif
}

static int run_scp_upload(const std::string& host, uint16_t port,
                          const std::string& user, const std::string& password,
                          const std::string& local_path, const std::string& remote_path,
                          std::string& out)
{
    auto exec_once = [&](const std::string& pw) -> int {
        std::ostringstream cmd;
        TempPwFile pwfile(has_putty_tools() ? pw : std::string());
        if (has_putty_tools()) {
            cmd << shell_quote_arg(pscp_tool()) << " -scp -batch -P " << port;
            if (!pwfile.path.empty()) cmd << " -pwfile " << shell_quote_arg(pwfile.path);
            cmd << " " << shell_quote_arg(local_path) << " " << user << "@" << host << ":" << remote_path;
        } else {
            cmd << "scp -O -P " << port << " -o ConnectTimeout=5 -o BatchMode=yes "
                << shell_quote_arg(local_path) << " " << user << "@" << host << ":" << remote_path;
        }
        return run_cmd_capture(cmd.str(), out);
    };
    int rc = exec_once(password);
    if (rc != 0 && password.empty() && has_putty_tools()) {
        /* Try OpenIPC default password once via auto-deleted -pwfile for legacy upgrades. */
        rc = exec_once("12345");
    }
    return rc;
}

static int run_ssh_exec(const std::string& host, uint16_t port,
                        const std::string& user, const std::string& password,
                        const std::string& remote_cmd, std::string& out)
{
    auto exec_once = [&](const std::string& pw) -> int {
        std::ostringstream cmd;
        TempPwFile pwfile(has_putty_tools() ? pw : std::string());
        if (has_putty_tools()) {
            cmd << shell_quote_arg(plink_tool()) << " -batch -P " << port;
            if (!pwfile.path.empty()) cmd << " -pwfile " << shell_quote_arg(pwfile.path);
            cmd << " " << user << "@" << host << " " << shell_quote_arg(remote_cmd);
        } else {
            cmd << "ssh -p " << port << " -o ConnectTimeout=5 -o BatchMode=yes "
                << user << "@" << host << " " << shell_quote_arg(remote_cmd);
        }
        return run_cmd_capture(cmd.str(), out);
    };
    int rc = exec_once(password);
    if (rc != 0 && password.empty() && has_putty_tools()) {
        rc = exec_once("12345");
    }
    return rc;
}

bool probe_vtx_usb_ssh(const std::string& host, uint16_t port, int timeout_ms)
{
    if (host.empty() || port == 0) return false;

#ifdef _WIN32
    static bool wsa_ok = []() {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    if (!wsa_ok) return false;
#endif

    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    const std::string port_str = std::to_string(port);
    if (getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return false;
    }

    bool connected = false;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
#ifdef _WIN32
        SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int rc = connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen));
        if (rc == 0) {
            connected = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{};
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            if (select(0, nullptr, &wfds, nullptr, &tv) > 0) {
                int so_err = 0;
                int len = sizeof(so_err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len) == 0 &&
                    so_err == 0) {
                    connected = true;
                }
            }
        }
        closesocket(s);
#else
        int s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s < 0) continue;
        const int flags = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(s, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            connected = true;
        } else if (errno == EINPROGRESS) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{};
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            if (select(s + 1, nullptr, &wfds, nullptr, &tv) > 0) {
                int so_err = 0;
                socklen_t len = sizeof(so_err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                    connected = true;
                }
            }
        }
        close(s);
#endif
        if (connected) break;
    }
    freeaddrinfo(res);
    return connected;
}

std::string discover_usb_vtx_host(const std::string& preferred_host,
                                  uint16_t http_port, int timeout_ms)
{
    std::vector<std::string> candidates;
    auto add_candidate = [&](const std::string& h) {
        if (h.empty()) return;
        if (std::find(candidates.begin(), candidates.end(), h) == candidates.end()) {
            candidates.push_back(h);
        }
    };
    add_candidate(preferred_host);
    add_candidate("192.168.2.10");
    add_candidate("192.168.1.10");

    for (const auto& host : candidates) {
        const auto r = http_get(host, http_port, "/api/status", timeout_ms);
        if (r.ok && r.status_code == 200 &&
            r.body.find("\"ok\"") != std::string::npos &&
            r.body.find("true") != std::string::npos) {
            return host;
        }
    }
    for (const auto& host : candidates) {
        if (probe_vtx_usb_ssh(host, 22, std::min(timeout_ms, 220))) {
            return host;
        }
    }
    return {};
}

ApipaUsbNic detect_apipa_usb_nic()
{
    ApipaUsbNic result;
#ifdef _WIN32
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    IP_ADAPTER_ADDRESSES* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG rc = GetAdaptersAddresses(AF_INET,
                                    GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                    nullptr, addrs, &buf_len);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        rc = GetAdaptersAddresses(AF_INET,
                                  GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, addrs, &buf_len);
    }
    if (rc != NO_ERROR) {
        return result;
    }

    auto wide_to_utf8 = [](const wchar_t* w) -> std::string {
        if (!w || !*w) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        if (n <= 1) return {};
        std::string out(static_cast<size_t>(n - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
        return out;
    };

    for (IP_ADAPTER_ADDRESSES* aa = addrs; aa != nullptr; aa = aa->Next) {
        if (aa->OperStatus != IfOperStatusUp) continue;
        if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        const std::string alias = wide_to_utf8(aa->FriendlyName);
        const std::string desc = wide_to_utf8(aa->Description);
        const std::string hay = to_lower_ascii(alias + " " + desc);
        const bool is_usb_nic = (hay.find("corechip") != std::string::npos) ||
                                (hay.find("sr9900") != std::string::npos) ||
                                (hay.find("rndis") != std::string::npos) ||
                                (hay.find("usb") != std::string::npos);
        if (!is_usb_nic) continue;

        bool has_192_168_1 = false;
        std::string apipa_ip;
        for (IP_ADAPTER_UNICAST_ADDRESS* ua = aa->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            const auto* sin = reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr);
            char ip_buf[INET_ADDRSTRLEN] = {0};
            if (!inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf))) continue;
            const std::string ip_str(ip_buf);
            if (ip_str.rfind("192.168.1.", 0) == 0 && ip_str != "192.168.1.10") {
                has_192_168_1 = true;
            } else if (ip_str.rfind("169.254.", 0) == 0) {
                apipa_ip = ip_str;
            }
        }
        if (!has_192_168_1 && !apipa_ip.empty() && !alias.empty()) {
            result.found = true;
            result.alias = alias;
            result.ip = apipa_ip;
            return result;
        }
    }
#endif
    return result;
}

bool fix_apipa_usb_nic_elevated(const std::string& alias)
{
#ifdef _WIN32
    if (alias.empty()) return false;
    for (unsigned char c : alias) {
        if (c < 0x20 || c == '"' || c == '&' || c == '|' || c == ';') {
            return false;
        }
    }
    const std::string params = "interface ip set address name=\"" + alias +
                               "\" static 192.168.1.2 255.255.255.0";
    INT_PTR rc = reinterpret_cast<INT_PTR>(
        ShellExecuteA(nullptr, "runas", "netsh.exe", params.c_str(), nullptr, SW_HIDE));
    return rc > 32;
#else
    (void)alias;
    return false;
#endif
}

FalconBundleInfo find_latest_falcon_bundle()
{
    namespace fs = std::filesystem;
    std::vector<fs::path> roots;
    std::error_code ec;
    fs::path cur = fs::current_path(ec);
    for (int depth = 0; depth < 5 && !cur.empty(); ++depth) {
        roots.push_back(cur);
        if (!cur.has_parent_path() || cur.parent_path() == cur) break;
        cur = cur.parent_path();
    }
#ifdef FALCON_STUDIO_SOURCE_DIR
    roots.push_back(fs::path(FALCON_STUDIO_SOURCE_DIR).parent_path());
#endif

    static const char* kRequiredBins[] = {
        "falcon-air-afpacket",
        "falcon-air",
        "libfalcon_tmpcfg.so",
    };

    for (const auto& root : roots) {
        const fs::path bin_dir = root / "out" / "star6e";
        const fs::path cfg_file = root / "air" / "configs" / "falcon.default.json";
        if (!fs::is_directory(bin_dir, ec) || !fs::is_regular_file(cfg_file, ec)) {
            continue;
        }

        bool ok = true;
        std::vector<std::string> found_files;
        fs::file_time_type newest_time = fs::file_time_type::min();

        for (const char* name : kRequiredBins) {
            const fs::path p = bin_dir / name;
            if (!fs::is_regular_file(p, ec)) {
                ok = false;
                break;
            }
            found_files.push_back(p.string());
            const auto wt = fs::last_write_time(p, ec);
            if (!ec && wt > newest_time) newest_time = wt;
        }
        if (!ok) continue;

        const fs::path waybeam_p = bin_dir / "waybeam";
        if (fs::is_regular_file(waybeam_p, ec)) {
            found_files.push_back(waybeam_p.string());
        }

        FalconBundleInfo info;
        info.found = true;
        info.bundle_dir = bin_dir.string();
        info.config_path = cfg_file.string();
        info.files = std::move(found_files);

        if (newest_time != fs::file_time_type::min()) {
            const auto sys_now = std::chrono::system_clock::now();
            const auto fs_now = fs::file_time_type::clock::now();
            const auto sys_tp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                newest_time - fs_now + sys_now);
            const std::time_t tt = std::chrono::system_clock::to_time_t(sys_tp);
            std::tm tm_val{};
#ifdef _WIN32
            localtime_s(&tm_val, &tt);
#else
            localtime_r(&tt, &tm_val);
#endif
            char tbuf[32];
            if (std::strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M", &tm_val) > 0) {
                info.timestamp = tbuf;
            }
        }
        return info;
    }

    return {};
}

FirmwareReleaseInfo read_firmware_release_info(const std::string& firmware_dir)
{
    namespace fs = std::filesystem;
    FirmwareReleaseInfo info;
    if (firmware_dir.empty()) return info;
    std::error_code ec;
    const fs::path manifest = fs::path(firmware_dir) / "falcon-release.json";
    if (!fs::is_regular_file(manifest, ec)) return info;
    std::ifstream in(manifest, std::ios::binary);
    if (!in) return info;
    std::ostringstream ss;
    ss << in.rdbuf();
    try {
        auto j = nlohmann::json::parse(ss.str());
        if (!j.is_object()) return info;
        if (j.contains("git_commit") && j["git_commit"].is_string()) {
            info.commit = j["git_commit"].get<std::string>();
        } else if (j.contains("commit") && j["commit"].is_string()) {
            info.commit = j["commit"].get<std::string>();
        }
        if (j.contains("build_timestamp") && j["build_timestamp"].is_string()) {
            info.build_time = j["build_timestamp"].get<std::string>();
        } else if (j.contains("build_time") && j["build_time"].is_string()) {
            info.build_time = j["build_time"].get<std::string>();
        }
        if (j.contains("fw_version") && j["fw_version"].is_string()) {
            info.version = j["fw_version"].get<std::string>();
        } else if (j.contains("version") && j["version"].is_string()) {
            info.version = j["version"].get<std::string>();
        }
        if (j.contains("dirty") && j["dirty"].is_boolean()) {
            info.dirty = j["dirty"].get<bool>();
        } else {
            info.dirty = info.commit.find("-dirty") != std::string::npos;
        }
        info.found = !info.commit.empty();
    } catch (...) {
        return FirmwareReleaseInfo{};
    }
    return info;
}

std::string read_firmware_release_commit(const std::string& firmware_dir)
{
    return read_firmware_release_info(firmware_dir).commit;
}

#ifdef _WIN32
using ota_sock_t = SOCKET;
static constexpr ota_sock_t kOtaInvalidSock = INVALID_SOCKET;
static void ota_close_sock(ota_sock_t s) { closesocket(s); }
static bool ota_wsa_init()
{
    static bool ok = []() {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    return ok;
}
#else
using ota_sock_t = int;
static constexpr ota_sock_t kOtaInvalidSock = -1;
static void ota_close_sock(ota_sock_t s) { ::close(s); }
static bool ota_wsa_init() { return true; }
#endif

static ota_sock_t ota_connect_tcp(const std::string& host, uint16_t port,
                                  int timeout_ms, std::string& err)
{
    if (!ota_wsa_init()) { err = "Winsock init failed"; return kOtaInvalidSock; }
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    const std::string port_s = std::to_string(port);
    struct addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port_s.c_str(), &hints, &res) != 0 || !res) {
        err = "DNS/address resolution failed";
        return kOtaInvalidSock;
    }
    ota_sock_t out = kOtaInvalidSock;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        ota_sock_t s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == kOtaInvalidSock) continue;
#ifdef _WIN32
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int rc = connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen));
        const bool inprog = (rc != 0 && WSAGetLastError() == WSAEWOULDBLOCK);
#else
        const int flags = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(s, p->ai_addr, p->ai_addrlen);
        const bool inprog = (rc != 0 && errno == EINPROGRESS);
#endif
        bool connected = (rc == 0);
        if (!connected && inprog) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{};
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
#ifdef _WIN32
            int sel = select(0, nullptr, &wfds, nullptr, &tv);
#else
            int sel = select(s + 1, nullptr, &wfds, nullptr, &tv);
#endif
            if (sel > 0 && FD_ISSET(s, &wfds)) {
                int so_err = 0;
#ifdef _WIN32
                int len = sizeof(so_err);
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len);
#else
                socklen_t len = sizeof(so_err);
                getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &len);
#endif
                connected = (so_err == 0);
            }
        }
        if (connected) {
#ifdef _WIN32
            u_long blocking = 0;
            ioctlsocket(s, FIONBIO, &blocking);
            DWORD tv = static_cast<DWORD>(timeout_ms);
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
            fcntl(s, F_SETFL, flags);
            timeval tv{};
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
            out = s;
            break;
        }
        ota_close_sock(s);
    }
    freeaddrinfo(res);
    if (out == kOtaInvalidSock) err = "Connection failed or timed out";
    return out;
}

static int ota_last_sock_err()
{
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static void ota_set_recv_timeout(ota_sock_t s, int timeout_ms)
{
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

static void ota_set_send_timeout(ota_sock_t s, int timeout_ms)
{
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

static bool ota_send_all(ota_sock_t s, const void* data, size_t len, int* sock_err_out = nullptr)
{
    const char* p = static_cast<const char*>(data);
    size_t off = 0;
    while (off < len) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        int w = send(s, p + off, static_cast<int>(len - off), flags);
        if (w <= 0) {
            if (sock_err_out) *sock_err_out = ota_last_sock_err();
            return false;
        }
        off += static_cast<size_t>(w);
    }
    return true;
}

struct StreamUploadResult {
    bool transport_ok = false;
    bool conn_reset = false;
    int status_code = 0;
    std::string body;
    std::string error;
};

static bool ota_try_read_http_response(ota_sock_t s, int recv_timeout_ms, StreamUploadResult& res)
{
    ota_set_recv_timeout(s, recv_timeout_ms);
    std::string raw;
    char rbuf[4096];
    size_t expected_total = 0;
    for (;;) {
        int r = recv(s, rbuf, sizeof(rbuf), 0);
        if (r > 0) {
            raw.append(rbuf, static_cast<size_t>(r));
            if (raw.size() > 2u * 1024u * 1024u) break;
            if (expected_total == 0) {
                const size_t he = raw.find("\r\n\r\n");
                if (he != std::string::npos) {
                    const std::string head = raw.substr(0, he);
                    std::string low = head;
                    std::transform(low.begin(), low.end(), low.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    const size_t clp = low.find("content-length:");
                    if (clp != std::string::npos) {
                        const size_t vstart = clp + 15;
                        const size_t vend = low.find("\r\n", vstart);
                        const std::string v = low.substr(vstart, vend == std::string::npos ? std::string::npos : vend - vstart);
                        char* endp = nullptr;
                        const unsigned long long cl = std::strtoull(v.c_str(), &endp, 10);
                        if (endp != v.c_str()) expected_total = he + 4 + static_cast<size_t>(cl);
                    }
                }
            }
            if (expected_total > 0 && raw.size() >= expected_total) break;
        } else {
            break;
        }
    }
    const size_t hdr_end = raw.find("\r\n\r\n");
    if (hdr_end == std::string::npos) return false;
    const std::string status_line = raw.substr(0, raw.find("\r\n"));
    const size_t sp = status_line.find(' ');
    if (sp == std::string::npos) return false;
    const int code = std::atoi(status_line.c_str() + sp + 1);
    if (code <= 0) return false;
    res.status_code = code;
    res.body = raw.substr(hdr_end + 4);
    res.transport_ok = true;
    res.error.clear();
    return true;
}

static bool ota_has_readable_data(ota_sock_t s, int wait_ms = 0)
{
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(s, &rfds);
    timeval tv{};
    tv.tv_sec = wait_ms / 1000;
    tv.tv_usec = (wait_ms % 1000) * 1000;
#ifdef _WIN32
    int sel = select(0, &rfds, nullptr, nullptr, &tv);
#else
    int sel = select(s + 1, &rfds, nullptr, nullptr, &tv);
#endif
    return sel > 0 && FD_ISSET(s, &rfds);
}

// Streams a file with exact Content-Length using a fixed 16 KiB buffer (never loads image into RAM).
// If the server sends an early HTTP error (e.g. 411/409/413/400) and closes mid-upload,
// we drain and return that HTTP response instead of masking it behind "Socket send failed".
static StreamUploadResult http_post_file_stream(
    const std::string& host, uint16_t port, const std::string& path,
    const std::string& file_path, const std::string& content_type,
    int connect_timeout_ms, int send_timeout_ms, int response_timeout_ms,
    const std::function<void(uint64_t sent, uint64_t total)>& on_progress,
    const std::function<void()>& on_upload_complete = {})
{
    StreamUploadResult res;
    std::ifstream f(file_path, std::ios::binary);
    if (!f.is_open()) {
        res.error = "Unable to open image file: " + file_path;
        return res;
    }
    std::error_code ec;
    const uint64_t total = static_cast<uint64_t>(std::filesystem::file_size(file_path, ec));
    if (ec || total == 0) {
        res.error = "Image file is empty or unreadable";
        return res;
    }
    ota_sock_t s = ota_connect_tcp(host, port, connect_timeout_ms, res.error);
    if (s == kOtaInvalidSock) return res;
    ota_set_send_timeout(s, send_timeout_ms);

    std::ostringstream hdr;
    hdr << "POST " << path << " HTTP/1.1\r\n"
        << "Host: " << host << ":" << port << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << total << "\r\n"
        << "Connection: close\r\n\r\n";
    const std::string hdr_s = hdr.str();
    int serr = 0;
    if (!ota_send_all(s, hdr_s.data(), hdr_s.size(), &serr)) {
        if (!ota_try_read_http_response(s, 1000, res)) {
            res.conn_reset = ota_is_conn_reset_err(serr);
            res.error = "Socket send failed (headers, err=" + std::to_string(serr) + ")";
        }
        ota_close_sock(s);
        return res;
    }

    // Brief zero-cost early-rejection window after headers so servers that reject
    // immediately (411/409/413/400/502) and close don't race against our body upload and RST.
    if (ota_has_readable_data(s, 15)) {
        if (ota_try_read_http_response(s, 1000, res)) {
            ota_close_sock(s);
            return res;
        }
    }

    std::vector<char> buf(16384);
    uint64_t sent = 0;
    while (f) {
        f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = f.gcount();
        if (got <= 0) break;
        if (ota_has_readable_data(s, 0) && ota_try_read_http_response(s, 1000, res)) {
            ota_close_sock(s);
            return res;
        }
        if (!ota_send_all(s, buf.data(), static_cast<size_t>(got), &serr)) {
            if (!ota_try_read_http_response(s, 1000, res)) {
                res.conn_reset = ota_is_conn_reset_err(serr);
                res.error = "Socket send failed during OTA upload (sent " +
                            std::to_string(sent / 1024u) + "/" +
                            std::to_string(total / 1024u) + " KiB, err=" +
                            std::to_string(serr) + ")";
            }
            ota_close_sock(s);
            return res;
        }
        sent += static_cast<uint64_t>(got);
        if (on_progress) on_progress(sent, total);
    }

    if (on_upload_complete) on_upload_complete();
    if (!ota_try_read_http_response(s, response_timeout_ms, res)) {
        res.error = "Timed out or lost connection waiting for Air Unit to finish writing flash "
                    "(upload finished; VTX may still be flashing)";
    }
    ota_close_sock(s);
    return res;
}

struct VtxFlashHostPort {
    std::string host;
    uint16_t port = 8080;
};

struct VtxStatusProbe {
    bool reachable = false;
    bool http_ok = false;
    std::string fw_commit;
    std::string fw_build_time;
    std::string last_ota_state;
    std::string last_ota_error;
    std::string last_ota_message;
    bool last_ota_boot_verified = false;
    uint32_t uptime_s = 0;
};

static VtxStatusProbe probe_vtx_status(const VtxFlashHostPort& hostport)
{
    VtxStatusProbe p;
    auto r = http_get(hostport.host, hostport.port, "/api/v1/status", 1200);
    if (!r.ok || r.status_code == 404) {
        r = http_get(hostport.host, hostport.port, "/api/status", 1200);
    }
    if (!r.ok) return p;
    p.reachable = true;
    if (r.status_code != 200) return p;
    try {
        auto j = nlohmann::json::parse(r.body);
        if (!j.value("ok", false) || !j.contains("data") || !j["data"].is_object()) return p;
        const auto& d = j["data"];
        p.http_ok = true;
        p.fw_commit = d.value("fw_commit", "");
        p.fw_build_time = d.value("fw_build_time", "");
        p.uptime_s = d.value("uptime_s", 0u);
        if (d.contains("last_ota_status") && d["last_ota_status"].is_object()) {
            const auto& o = d["last_ota_status"];
            p.last_ota_state = o.value("state", "");
            p.last_ota_error = o.value("error", "");
            p.last_ota_message = o.value("message", "");
            p.last_ota_boot_verified = o.value("boot_verified", false);
        }
    } catch (...) {
        p.http_ok = false;
    }
    return p;
}

std::string format_flash_step_message(int step, const std::string& detail, int elapsed_s)
{
    std::string msg;
    switch (step) {
    case 1:
        msg = "Step 1/5 \xE2\x80\x94 Preparing VTX (stopping RF & camera)...";
        break;
    case 2:
        msg = detail.empty()
            ? "Step 2/5 \xE2\x80\x94 Uploading & verifying SHA-256..."
            : ("Step 2/5 \xE2\x80\x94 Uploading & verifying SHA-256... " + detail);
        break;
    case 3:
        msg = "Step 3/5 \xE2\x80\x94 Writing SPI NOR flash (" +
              (detail.empty() ? std::string("/dev/mtd3") : detail) +
              ") \xE2\x80\x94 typically 20\xE2\x80\x93" "40 s. Normal to pause here; do NOT unplug power!";
        break;
    case 4:
        msg = "Step 4/5 \xE2\x80\x94 Rebooting VTX & waiting for Ethernet \xE2\x80\x94 typically 20\xE2\x80\x93" "45 s. "
              "\"Reconnecting\" is completely normal while Linux & Ethernet boot!";
        break;
    case 5:
        msg = "Step 5/5 \xE2\x80\x94 Verified commit " +
              (detail.empty() ? std::string("unknown") : detail) +
              " & health committed \xE2\x9C\x93";
        break;
    default:
        msg = detail;
        break;
    }
    if (elapsed_s >= 0 && (step == 3 || step == 4)) {
        msg += " [Elapsed: " + std::to_string(elapsed_s) + "s]";
    }
    return msg;
}

static OtaFlashResult verify_running_commit(
    const OtaFlashRequest& req,
    OtaFlashResult out,
    const std::function<void(float progress, const std::string& stage)>& on_progress)
{
    out.expected_commit = req.expected_commit;
    if (!req.verify_running_commit) {
        out.ok = false;
        out.verified = false;
        out.outcome = OtaFlashOutcome::Unverified;
        out.detail = "Flash written, but running-commit verification is disabled; refusing to report success";
        return out;
    }
    if (!req.reboot_after_flash) {
        out.ok = false;
        out.verified = false;
        out.outcome = OtaFlashOutcome::Unverified;
        out.detail = "Flash written with reboot=0; running commit cannot be verified until the Air Unit is rebooted";
        return out;
    }
    if (req.expected_commit.empty()) {
        out.ok = false;
        out.verified = false;
        out.outcome = OtaFlashOutcome::Unverified;
        out.detail = "Flashed, but cannot verify running commit: selected image has no falcon-release.json git_commit";
        return out;
    }

    if (on_progress) on_progress(0.96f, format_flash_step_message(4, "", 0));
    VtxFlashHostPort hp{req.host, req.http_port};
    const auto start = std::chrono::steady_clock::now();
    const int timeout_s = (req.reboot_timeout_s > 0) ? req.reboot_timeout_s : 45;
    bool saw_down = false;
    int mismatch_connected_polls = 0;
    std::string last_running, last_build, last_ota_error;
    while (true) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start).count();
        if (elapsed >= timeout_s) break;
        const auto p = probe_vtx_status(hp);
        if (!p.reachable || !p.http_ok) {
            if (!saw_down) saw_down = true;
            if (on_progress) on_progress(0.98f, format_flash_step_message(4, "", static_cast<int>(elapsed)));
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            continue;
        }
        if (!saw_down) {
            // Before the reboot connection drops, the VTX can briefly answer from the old
            // process. Only accept here when the new boot already reconciled the OTA status.
            const bool commit_match = (p.fw_commit == req.expected_commit);
            const bool build_match = req.expected_build_time.empty() ||
                                     req.expected_build_time == "unknown" ||
                                     p.fw_build_time == req.expected_build_time;
            if (p.last_ota_boot_verified && commit_match && build_match) {
                out.ok = true;
                out.verified = true;
                out.outcome = OtaFlashOutcome::Verified;
                out.running_commit = p.fw_commit;
                out.running_build_time = p.fw_build_time;
                out.detail = format_flash_step_message(5, p.fw_commit);
                if (on_progress) on_progress(1.0f, out.detail);
                return out;
            }
            if (on_progress) on_progress(0.97f, format_flash_step_message(4, "", static_cast<int>(elapsed)));
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            continue;
        }
        // Connected again after a reboot gap: this is the post-reboot process.
        if (on_progress) on_progress(0.99f, format_flash_step_message(4, "", static_cast<int>(elapsed)));
        last_running = p.fw_commit;
        last_build = p.fw_build_time;
        last_ota_error = p.last_ota_error.empty() ? p.last_ota_message : p.last_ota_error;
        const bool commit_match = (!p.fw_commit.empty() && p.fw_commit == req.expected_commit);
        const bool build_match = req.expected_build_time.empty() ||
                                 req.expected_build_time == "unknown" ||
                                 p.fw_build_time == req.expected_build_time;
        if (commit_match && build_match) {
            out.ok = true;
            out.verified = true;
            out.outcome = OtaFlashOutcome::Verified;
            out.running_commit = p.fw_commit;
            out.running_build_time = p.fw_build_time;
            out.last_ota_error = p.last_ota_error;
            out.detail = format_flash_step_message(5, p.fw_commit);
            if (!p.fw_build_time.empty()) out.detail += " (build " + p.fw_build_time + ")";
            if (on_progress) on_progress(1.0f, out.detail);
            return out;
        }
        mismatch_connected_polls++;
        if (mismatch_connected_polls >= 2) {
            out.ok = false;
            out.verified = false;
            out.outcome = OtaFlashOutcome::Mismatch;
            out.running_commit = p.fw_commit;
            out.running_build_time = p.fw_build_time;
            out.last_ota_error = p.last_ota_error;
            std::string running = p.fw_commit.empty() ? std::string("<unknown/old firmware>") : p.fw_commit;
            out.detail = "Flash Not Applied / Rolled Back (expected " + req.expected_commit +
                         ", running " + running + ")";
            if (!req.expected_build_time.empty() && commit_match && !build_match) {
                out.detail += " [build expected " + req.expected_build_time +
                              ", running " + p.fw_build_time + "]";
            }
            if (!p.last_ota_error.empty()) {
                out.detail += ": " + p.last_ota_error;
            } else if (!p.last_ota_message.empty()) {
                out.detail += ": " + p.last_ota_message;
            }
            return out;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    out.ok = false;
    out.verified = false;
    out.outcome = OtaFlashOutcome::Timeout;
    out.running_commit = last_running;
    out.running_build_time = last_build;
    out.last_ota_error = last_ota_error;
    out.detail = "Timed out waiting for Air Unit to reboot and report commit " + req.expected_commit +
                 " (last running: " +
                 (last_running.empty() ? std::string("<none>") : last_running) + ")" +
                 (last_ota_error.empty() ? "" : ("; last OTA error: " + last_ota_error)) +
                 ". Check LiPo + USB-C, then refresh status.";
    return out;
}

OtaFlashResult execute_safe_ota_flash(
    const OtaFlashRequest& req,
    const std::function<void(float progress, const std::string& stage)>& on_progress)
{
    OtaFlashResult out;
    if (!req.lipo_confirmed) {
        out.detail = "BLOCKED: LiPo power confirmation is required before flashing SPI NOR";
        return out;
    }

    const std::string p_name = to_lower_ascii(req.partition.name);
    const std::string p_dev  = to_lower_ascii(req.partition.mtd_dev);
    if (p_name.find("boot") != std::string::npos || p_name.find("env") != std::string::npos ||
        p_dev == "/dev/mtd0" || p_dev == "/dev/mtd1") {
        out.detail = "BLOCKED: Protected U-Boot / env partition refused";
        return out;
    }

    if (on_progress) on_progress(0.05f, "Validating SHA-256 and partition bounds...");

    const auto val = OtaSafetyValidator::validate(
        req.image_path, req.partition.offset, req.partition.max_size, req.expected_sha256);
    out.sha256 = val.computed_sha256;

    if (!val.ok) {
        out.ok = false;
        out.detail = val.error;
        return out;
    }

    const bool has_kernel = !req.kernel_path.empty();
    OtaValidationResult kval;
    if (has_kernel) {
        const auto& parts = mario_aio_partitions();
        if (parts.empty()) {
            out.detail = "Missing kernel partition definition";
            return out;
        }
        if (on_progress) on_progress(0.07f, "Validating kernel SHA-256 and partition bounds...");
        kval = OtaSafetyValidator::validate(req.kernel_path, parts[0].offset, parts[0].max_size, "");
        if (!kval.ok) {
            out.detail = "Kernel validation failed: " + kval.error;
            return out;
        }
    }

    bool prepared = false;
    int legacy_http_status = 0;

    if (req.transport == OtaTransport::Http) {
        // Normal path: synchronously stop RF+encoder, then stream image directly
        // to /api/v1/ota (Content-Length, fixed 16 KiB buffer, no SSH password).
        if (on_progress) on_progress(0.12f, format_flash_step_message(1));
        const auto prep_resp = http_post(req.host, req.http_port, "/api/v1/prepare_flash",
                                         "application/json", "{}", 6000);
        if (!prep_resp.ok || prep_resp.status_code != 200) {
            out.detail = "ABORTED: /api/v1/prepare_flash failed (" +
                         (prep_resp.ok ? ("HTTP " + std::to_string(prep_resp.status_code))
                                       : prep_resp.error) +
                         "); refusing to upload while RF/encoder may still be active";
            return out;
        }
        prepared = true;
        // Older falcon-air builds reject unknown OTA query parameters. Only append the
        // optional commit/build_time identity when the VTX status advertises fw_commit.
        bool vtx_accepts_identity_params = false;
        for (int i = 0; i < 3; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            const auto st = http_get(req.host, req.http_port, "/api/v1/status", 1500);
            if (!st.ok || st.status_code != 200) {
                out.detail = "ABORTED: Air Unit HTTP :" + std::to_string(req.http_port) +
                             " dropped during FLASH_PREP stability check";
                return out;
            }
            if (st.body.find("\"fw_commit\"") != std::string::npos) {
                vtx_accepts_identity_params = true;
            }
        }

        struct UploadItem {
            PartitionSpec part;
            std::string path;
            std::string sha256;
            bool reboot = false;
            float p0 = 0.2f;
            float p1 = 0.9f;
            const char* label = "rootfs";
        };
        std::vector<UploadItem> items;
        if (has_kernel) {
            PartitionSpec kpart = mario_aio_partitions()[0];
            items.push_back({kpart, req.kernel_path, kval.computed_sha256, false, 0.22f, 0.55f, "kernel"});
        }
        items.push_back({req.partition, req.image_path, val.computed_sha256,
                         req.reboot_after_flash, has_kernel ? 0.56f : 0.22f, 0.96f,
                         req.partition.name.c_str()});

        bool http_ok = true;
        for (const auto& it : items) {
            std::ostringstream path;
            path << "/api/v1/ota?partition=" << url_encode(it.part.name)
                 << "&sha256=" << it.sha256
                 << "&reboot=" << (it.reboot ? "1" : "0");
            if (vtx_accepts_identity_params && !req.expected_commit.empty()) {
                path << "&commit=" << url_encode(req.expected_commit);
            }
            if (vtx_accepts_identity_params && !req.expected_build_time.empty()) {
                path << "&build_time=" << url_encode(req.expected_build_time);
            }
            if (on_progress) {
                on_progress(it.p0, format_flash_step_message(2, std::string(it.label)));
            }
            const float span = it.p1 - it.p0;
            auto resp = http_post_file_stream(
                req.host, req.http_port, path.str(), it.path, "application/octet-stream",
                10000, 30000, 600000, [&](uint64_t sent, uint64_t total) {
                    if (on_progress && total > 0) {
                        on_progress(it.p0 + span * static_cast<float>(sent) /
                                             static_cast<float>(total),
                                    format_flash_step_message(
                                        2,
                                        std::string(it.label) + " (" +
                                        std::to_string(sent / 1024u) + "/" +
                                        std::to_string(total / 1024u) + " KiB)"));
                    }
                }, [&]() {
                    if (on_progress) {
                        on_progress(it.p1, format_flash_step_message(3, it.part.mtd_dev.empty() ? "/dev/mtd3" : it.part.mtd_dev, 0));
                    }
                });
            if (!resp.transport_ok || resp.status_code != 200) {
                const bool legacy_status = resp.transport_ok &&
                    (resp.status_code == 411 || resp.status_code == 404 ||
                     resp.status_code == 405 || resp.status_code == 502);
                bool legacy_reset = false;
                if (!resp.transport_ok && resp.conn_reset && req.allow_ssh_fallback) {
                    const auto alive = http_get(req.host, req.http_port, "/api/v1/status", 1500);
                    legacy_reset = (alive.ok && alive.status_code == 200);
                }
                if ((legacy_status || legacy_reset) && req.allow_ssh_fallback) {
                    const std::string reason = legacy_status
                        ? ("HTTP " + std::to_string(resp.status_code))
                        : "TCP reset on /api/v1/ota";
                    if (probe_vtx_usb_ssh(req.host, req.ssh_port, 1000)) {
                        legacy_http_status = legacy_status ? resp.status_code : 502;
                        http_ok = false;
                        if (on_progress) {
                            on_progress(0.18f, "Legacy VTX HTTP OTA (" + reason +
                                               ") — falling back to verified USB SSH/SCP...");
                        }
                        break;
                    }
                    out.detail = "Legacy VTX firmware returned " + reason +
                                 " on /api/v1/ota" +
                                 (resp.body.empty() ? "" : (" (" + resp.body + ")")) +
                                 ", and SSH port " + std::to_string(req.ssh_port) + " is unreachable";
                    return out;
                }
                out.detail = resp.transport_ok
                    ? ("HTTP OTA rejected " + std::string(it.label) + " (" +
                       std::to_string(resp.status_code) + "): " + resp.body)
                    : ("HTTP OTA upload failed: " + resp.error);
                return out;
            }
            if (resp.body.find("\"ok\":true") == std::string::npos &&
                resp.body.find("\"ok\": true") == std::string::npos) {
                out.detail = "HTTP OTA response not ok: " + resp.body;
                return out;
            }
        }
        if (http_ok) {
            if (on_progress) on_progress(0.95f, format_flash_step_message(4, "", 0));
            out.sha256 = val.computed_sha256;
            out.expected_commit = req.expected_commit;
            return verify_running_commit(req, out, on_progress);
        }
    }

    auto legacy_hint = [&](const std::string& detail) -> std::string {
        if (legacy_http_status == 0) return detail;
        if (detail.find("Access denied") != std::string::npos ||
            detail.find("Permission denied") != std::string::npos ||
            detail.find("BatchMode") != std::string::npos ||
            detail.find("no authentication") != std::string::npos ||
            detail.find("Cannot confirm") != std::string::npos) {
            return detail + " (Legacy VTX HTTP OTA returned " + std::to_string(legacy_http_status) +
                   "; enter VTX SSH password in Advanced options [OpenIPC default: 12345] to upgrade once, "
                   "then future HTTP OTA updates work natively.)";
        }
        return detail;
    };

    // Layer 5: Stop RF + encoder first via POST /api/v1/prepare_flash and verify 5s link stability
    if (!prepared) {
        if (on_progress) on_progress(0.12f, "Calling /api/v1/prepare_flash (stopping RF & encoder)...");
        const auto prep_resp = http_post(req.host, req.http_port, "/api/v1/prepare_flash",
                                         "application/json", "{}", 2500);
        if (!prep_resp.ok || prep_resp.status_code != 200) {
            out.detail = "ABORTED: /api/v1/prepare_flash failed (" +
                         (prep_resp.ok ? ("HTTP " + std::to_string(prep_resp.status_code)) : prep_resp.error) +
                         "); refusing to flash while RF/encoder may still be active";
            return out;
        }
    }

    for (int sec = 0; sec < 5; ++sec) {
        if (on_progress) {
            on_progress(0.14f + 0.02f * static_cast<float>(sec),
                        "Checking USB-C link stability (" + std::to_string(5 - sec) + "s)...");
        }
        if (!probe_vtx_usb_ssh(req.host, req.ssh_port, 800)) {
            out.detail = "USB-C SSH link check failed at " + req.ssh_user + "@" + req.host + ":" +
                         std::to_string(req.ssh_port) +
                         " (keep LiPo + USB-C connected)";
            return out;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    // Verify live /proc/mtd partition names & byte sizes before uploading/flashing
    {
        std::string mtd_out;
        const int rc = run_ssh_exec(req.host, req.ssh_port, req.ssh_user, req.ssh_password,
                                    "cat /proc/mtd", mtd_out);
        if (rc != 0) {
            out.detail = legacy_hint("Failed to inspect /proc/mtd over SSH (rc=" + std::to_string(rc) + "): " + mtd_out);
            return out;
        }
        auto parse_mtd_bytes = [&](const char* dev_prefix, const char* label) -> uint64_t {
            std::istringstream iss(mtd_out);
            std::string line;
            while (std::getline(iss, line)) {
                if (line.rfind(dev_prefix, 0) == 0 && line.find(label) != std::string::npos) {
                    const size_t colon = line.find(':');
                    if (colon != std::string::npos) {
                        return std::strtoull(line.c_str() + colon + 1, nullptr, 16);
                    }
                }
            }
            return 0;
        };
        const uint64_t live_mtd0 = parse_mtd_bytes("mtd0:", "\"boot\"");
        const uint64_t live_mtd1 = parse_mtd_bytes("mtd1:", "\"env\"");
        const uint64_t live_mtd2 = parse_mtd_bytes("mtd2:", "\"kernel\"");
        const uint64_t live_mtd3 = parse_mtd_bytes("mtd3:", "\"rootfs\"");
        if (live_mtd0 == 0 || live_mtd1 == 0 || live_mtd2 == 0 || live_mtd3 == 0) {
            out.detail = "ABORTED: Unexpected /proc/mtd layout on target VTX; refusing to flash";
            return out;
        }
        if (has_kernel && kval.file_size > live_mtd2) {
            out.detail = "ABORTED: Kernel exceeds live mtd2 partition size";
            return out;
        }
        if (req.partition.mtd_dev == "/dev/mtd3" && val.file_size > live_mtd3) {
            out.detail = "ABORTED: Rootfs exceeds live mtd3 partition size";
            return out;
        }
    }

    const std::string remote_rootfs = "/tmp/falcon_ota.bin";
    const std::string remote_kernel = "/tmp/falcon_kernel.bin";
    if (has_kernel) {
        if (on_progress) on_progress(0.30f, "Uploading kernel image over USB...");
        std::string cmd_out;
        int rc = run_scp_upload(req.host, req.ssh_port, req.ssh_user, req.ssh_password,
                                req.kernel_path, remote_kernel, cmd_out);
        if (rc != 0) {
            out.detail = legacy_hint("Kernel upload failed (rc=" + std::to_string(rc) + "): " + cmd_out);
            return out;
        }
    }

    if (on_progress) on_progress(has_kernel ? 0.44f : 0.30f, "Uploading rootfs image over USB...");
    {
        std::string cmd_out;
        int rc = run_scp_upload(req.host, req.ssh_port, req.ssh_user, req.ssh_password,
                                req.image_path, remote_rootfs, cmd_out);
        if (rc != 0) {
            out.detail = legacy_hint("Rootfs upload failed (rc=" + std::to_string(rc) + "): " + cmd_out);
            return out;
        }
    }

    if (on_progress) {
        on_progress(0.65f, has_kernel ? "Verifying SHA-256 and flashing kernel + rootfs..."
                                      : "Verifying remote SHA-256 and flashing " + req.partition.mtd_dev + "...");
    }
    {
        std::ostringstream remote_cmd;
        if (has_kernel) {
            remote_cmd << "echo '" << kval.computed_sha256 << "  " << remote_kernel
                       << "' | sha256sum -c - && ";
        }
        remote_cmd << "echo '" << val.computed_sha256 << "  " << remote_rootfs
                   << "' | sha256sum -c - && ";
        if (has_kernel) {
            remote_cmd << "flashcp -v " << remote_kernel << " /dev/mtd2 && ";
        }
        remote_cmd << "flashcp -v " << remote_rootfs << " " << req.partition.mtd_dev << " && rm -f "
                   << remote_rootfs;
        if (has_kernel) {
            remote_cmd << " " << remote_kernel;
        }
        remote_cmd << " && sync";

        std::string cmd_out;
        int rc = run_ssh_exec(req.host, req.ssh_port, req.ssh_user, req.ssh_password,
                              remote_cmd.str(), cmd_out);
        if (rc != 0) {
            out.detail = "Remote flash failed (rc=" + std::to_string(rc) + "): " + cmd_out;
            return out;
        }
    }

    if (req.reboot_after_flash) {
        if (on_progress) on_progress(0.94f, "Waiting for Reboot...");
        std::string reboot_out;
        (void)run_ssh_exec(req.host, req.ssh_port, req.ssh_user, req.ssh_password,
                           "sync; (sleep 1; reboot) >/dev/null 2>&1 &", reboot_out);
    }

    out.sha256 = val.computed_sha256;
    out.expected_commit = req.expected_commit;
    return verify_running_commit(req, out, on_progress);
}

} // namespace falcon
