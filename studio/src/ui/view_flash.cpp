#include "ui/ui_shell.hpp"
#include "ui/anim.hpp"
#include "ui/design_system.hpp"
#include "ui/icons.hpp"
#include "ui/widgets.hpp"
#include "util/falcon_cfg.hpp"
#include "vtx/ota_flasher.hpp"
#include "vtx/sd_recovery.hpp"
#include "vtx/vtx_client.hpp"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace falcon::ui {

namespace {

struct FlashUiState {
    std::mutex mu;
    bool running = false;
    float progress = 0.0f;
    std::string stage;
    std::string stage_key;
    std::chrono::steady_clock::time_point stage_started_tp{};
    OtaFlashResult last_result{};
    bool has_result = false;
};

FlashUiState g_flash_ui;
std::future<OtaFlashResult> g_flash_fut;

struct LatestFirmware {
    bool found = false;
    bool has_bundle = false;
    std::string path;
    std::string filename;
    std::string kernel_path;
    std::string label;
    std::string commit;
    std::string build_time;
    std::string version;
    uint64_t size = 0;
    uint64_t kernel_size = 0;
};

ImVec2 MeasureF(ImFont* f, const char* s)
{
    if (!f) return ImGui::CalcTextSize(s ? s : "");
    return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.0f, s ? s : "");
}

void DrawF(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 col, const char* s)
{
    if (!s || !*s) return;
    if (f) dl->AddText(f, f->FontSize, pos, Col(col), s);
    else dl->AddText(pos, Col(col), s);
}

void CaptionF(const char* text)
{
    ImFont* cf = UiFontCaption();
    if (cf) ImGui::PushFont(cf);
    ImGui::TextColored(tokens::TextMuted, "%s", text);
    if (cf) ImGui::PopFont();
}

std::string LowerName(const std::filesystem::path& p)
{
    std::string low = p.has_filename() ? p.filename().string() : std::string();
    std::transform(low.begin(), low.end(), low.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return low;
}

bool LooksLikeKernel(const std::filesystem::path& p)
{
    const std::string low = LowerName(p);
    return low.rfind("uimage", 0) == 0 || low.find("kernel") != std::string::npos;
}

bool LooksLikeRootfs(const std::filesystem::path& p)
{
    if (!p.has_filename() || LooksLikeKernel(p)) return false;
    const std::string low = LowerName(p);
    return low.find("rootfs") != std::string::npos || low.find(".squashfs") != std::string::npos ||
           low.find(".img") != std::string::npos;
}

LatestFirmware FindLatestFirmware()
{
    LatestFirmware best;
    std::filesystem::file_time_type best_time{};
    std::vector<std::filesystem::path> dirs;
    dirs.push_back(std::filesystem::path("firmware") / "out");
    dirs.push_back(std::filesystem::path("..") / "firmware" / "out");
#ifdef FALCON_STUDIO_SOURCE_DIR
    dirs.push_back(std::filesystem::path(FALCON_STUDIO_SOURCE_DIR) / ".." / "firmware" / "out");
#endif
    FalconBundleInfo bundle = find_latest_falcon_bundle();
    if (bundle.found && !bundle.bundle_dir.empty()) {
        dirs.push_back(std::filesystem::path(bundle.bundle_dir));
    }
    const std::string label = bundle.found ? ("Bundle " + bundle.timestamp) : "Local build";
    for (const auto& dir : dirs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) continue;
        std::filesystem::path rootfs_cand;
        std::filesystem::path kernel_cand;
        std::filesystem::file_time_type rootfs_time{};
        std::filesystem::file_time_type kernel_time{};
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            const auto t = entry.last_write_time(ec);
            if (ec) continue;
            if (LooksLikeRootfs(entry.path())) {
                if (rootfs_cand.empty() || t > rootfs_time) {
                    rootfs_cand = entry.path();
                    rootfs_time = t;
                }
            } else if (LooksLikeKernel(entry.path())) {
                if (kernel_cand.empty() || t > kernel_time) {
                    kernel_cand = entry.path();
                    kernel_time = t;
                }
            }
        }
        if (rootfs_cand.empty()) continue;
        if (!best.found || rootfs_time > best_time) {
            best.found = true;
            best_time = rootfs_time;
            best.path = rootfs_cand.string();
            best.filename = rootfs_cand.filename().string();
            best.size = static_cast<uint64_t>(std::filesystem::file_size(rootfs_cand, ec));
            best.has_bundle = !kernel_cand.empty();
            best.kernel_path = kernel_cand.empty() ? std::string() : kernel_cand.string();
            best.kernel_size = kernel_cand.empty()
                ? 0u : static_cast<uint64_t>(std::filesystem::file_size(kernel_cand, ec));
            best.label = label;
            const auto rel = read_firmware_release_info(dir.string());
            best.commit = rel.commit;
            best.build_time = rel.build_time;
            best.version = rel.version;
        }
    }
    return best;
}

} // namespace

void LaunchSafeFlashAsync(const OtaFlashRequest& req)
{
    {
        std::lock_guard<std::mutex> lk(g_flash_ui.mu);
        g_flash_ui.running = true;
        g_flash_ui.progress = 0.02f;
        g_flash_ui.stage = format_flash_step_message(1);
        g_flash_ui.stage_key = "1";
        g_flash_ui.stage_started_tp = std::chrono::steady_clock::now();
        g_flash_ui.has_result = false;
    }
    g_flash_fut = std::async(std::launch::async, [req]() {
        return execute_safe_ota_flash(req, [](float p, const std::string& st) {
            std::lock_guard<std::mutex> lk(g_flash_ui.mu);
            const std::string key = st.substr(0, std::min<size_t>(8, st.size()));
            if (key != g_flash_ui.stage_key) {
                g_flash_ui.stage_key = key;
                g_flash_ui.stage_started_tp = std::chrono::steady_clock::now();
            }
            g_flash_ui.progress = p;
            g_flash_ui.stage = st;
        });
    });
}

void PollSafeFlashResult(AppState& state)
{
    if (!g_flash_fut.valid()) return;
    if (g_flash_fut.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
    OtaFlashResult res = g_flash_fut.get();
    {
        std::lock_guard<std::mutex> lk(g_flash_ui.mu);
        g_flash_ui.running = false;
        g_flash_ui.last_result = res;
        g_flash_ui.has_result = true;
    }
    const bool verified = res.ok && res.outcome == OtaFlashOutcome::Verified;
    state.push_toast(res.detail, verified ? ToastSeverity::Ok : ToastSeverity::Err, 7.0f);
}

void UiShell::render_view_flash()
{
    PollSafeFlashResult(svc_.state);

    VtxStatusState vtx;
    {
        std::lock_guard<std::mutex> lk(svc_.state.vtx_mu);
        vtx = svc_.state.vtx;
    }
    static LatestFirmware fw{};
    static decltype(enumerate_removable_drives()) drives;
    static std::chrono::steady_clock::time_point last_scan{};
    static bool cache_init = false;
    const auto now_tp = std::chrono::steady_clock::now();
    if (!cache_init || (now_tp - last_scan) >= std::chrono::seconds(3)) {
        fw = FindLatestFirmware();
        drives = enumerate_removable_drives();
        last_scan = now_tp;
        cache_init = true;
    }

    static char img_buf[260] = "";
    static char ssh_host[64] = "";
    static char ssh_pass[64] = "";
    static int part_idx = 1;
    static int transport_idx = 0; /* 0 = Auto (HTTP + SSH fallback), 1 = HTTP only, 2 = SSH/SCP */
    static bool adv_open = false;
    static bool fields_init = false;
    static std::string sd_feedback;
    static char sd_path[260] = "";
    static std::mutex disc_mu;
    static std::string disc_host;
    static bool disc_ready = false;

    if (!fields_init) {
        std::snprintf(ssh_host, sizeof(ssh_host), "%s", svc_.prefs.vtx_ip.c_str());
        if (fw.found) std::snprintf(img_buf, sizeof(img_buf), "%s", fw.path.c_str());
        fields_init = true;
        const std::string pref_ip = svc_.prefs.vtx_ip;
        const uint16_t pref_port = svc_.prefs.vtx_port;
        std::thread([pref_ip, pref_port]() {
            const std::string found = discover_usb_vtx_host(pref_ip, pref_port, 250);
            if (!found.empty()) {
                std::lock_guard<std::mutex> lk(disc_mu);
                disc_host = found;
                disc_ready = true;
            }
        }).detach();
    } else if (adv_open && img_buf[0] == '\0' && fw.found) {
        std::snprintf(img_buf, sizeof(img_buf), "%s", fw.path.c_str());
    }
    {
        std::lock_guard<std::mutex> lk(disc_mu);
        if (disc_ready) {
            std::snprintf(ssh_host, sizeof(ssh_host), "%s", disc_host.c_str());
            if (!vtx.connected) svc_.vtx.set_endpoint(disc_host, svc_.prefs.vtx_port);
            disc_ready = false;
        }
    }

    bool is_running = false;
    float prog = 0.0f;
    std::string stage;
    int stage_elapsed_s = 0;
    OtaFlashResult res{};
    bool has_res = false;
    {
        std::lock_guard<std::mutex> lk(g_flash_ui.mu);
        is_running = g_flash_ui.running;
        prog = g_flash_ui.progress;
        stage = g_flash_ui.stage;
        if (is_running) {
            stage_elapsed_s = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - g_flash_ui.stage_started_tp).count());
        }
        res = g_flash_ui.last_result;
        has_res = g_flash_ui.has_result;
    }

    const PageLayout pg = BeginPage("##flash_page");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* df = UiFontDisplay();
    ImFont* hf = UiFontHeading();
    ImFont* bf = UiFontBody();
    ImFont* cf = UiFontCaption();
    ImFont* mf = UiFontMono();

    ImGui::SetCursorPosX(pg.x);
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 ts = MeasureF(df, "Flash Firmware");
        DrawF(dl, df, p, tokens::Text, "Flash Firmware");
        ImGui::Dummy(ImVec2(pg.width, ts.y));
        ImGui::SetCursorPosX(pg.x);
        const std::string sub = FitTextEllipsis("Update the Air Unit firmware safely.", pg.width, cf);
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        const ImVec2 ss = MeasureF(cf, sub.c_str());
        DrawF(dl, cf, sp, tokens::TextMuted, sub.c_str());
        ImGui::Dummy(ImVec2(pg.width, ss.y));
        ImGui::Dummy(ImVec2(0.0f, tokens::S16));
    }

    const float gap = tokens::S16;
    const float lw = (pg.width - gap) * 0.62f;
    const float rw = pg.width - gap - lw;
    ImGui::SetCursorPosX(pg.x);
    const ImVec2 row = ImGui::GetCursorScreenPos();

    BeginCard("flash_update", ImVec2(lw, 0.0f), tokens::S20, false);
    {
        SectionHeader("Firmware Update");
        ImGui::Dummy(ImVec2(0.0f, 16.0f));

        const float aw = ImGui::GetContentRegionAvail().x;
        const ImVec2 box0 = ImGui::GetCursorScreenPos();
        const float half_w = (aw - 12.0f) * 0.5f;
        const ImVec2 box1(box0.x + aw, box0.y + 104.0f);
        dl->AddRectFilled(box0, box1, Col(tokens::Input), tokens::RadiusInput);
        dl->AddRect(box0, box1, Col(tokens::Border), tokens::RadiusInput, 0, 1.0f);
        dl->AddLine(ImVec2(box0.x + half_w + 6.0f, box0.y + 12.0f),
                    ImVec2(box0.x + half_w + 6.0f, box1.y - 12.0f), Col(tokens::Border), 1.0f);

        // Left: running on VTX
        DrawF(dl, cf, ImVec2(box0.x + 16.0f, box0.y + 11.0f), tokens::TextMuted, "RUNNING ON VTX");
        const std::string running_title = vtx.connected
            ? (vtx.fw_commit.empty() ? std::string("Old firmware (no fw_commit)") : vtx.fw_commit)
            : std::string("Not connected");
        DrawF(dl, hf, ImVec2(box0.x + 16.0f, box0.y + 29.0f),
              vtx.connected ? (vtx.fw_commit.empty() ? tokens::Warn : tokens::Text) : tokens::TextMuted,
              FitTextEllipsis(running_title.c_str(), half_w - 28.0f, hf).c_str());
        const std::string running_meta = "Running FW: " + format_running_fw(vtx) +
            (vtx.manifest_commit.empty() ? std::string() : ("  manifest " + vtx.manifest_commit));
        DrawF(dl, cf, ImVec2(box0.x + 16.0f, box0.y + 55.0f), tokens::TextMuted,
              FitTextEllipsis(running_meta.c_str(), half_w - 28.0f, cf).c_str());

        // Right: selected image
        const ImVec2 rb0(box0.x + half_w + 16.0f, box0.y);
        DrawF(dl, cf, ImVec2(rb0.x, box0.y + 11.0f), tokens::TextMuted, "SELECTED IMAGE");
        const std::string name = fw.found
            ? (fw.has_bundle ? std::string("Falcon firmware bundle") : fw.filename)
            : std::string("No firmware image found");
        DrawF(dl, hf, ImVec2(rb0.x, box0.y + 29.0f),
              fw.found ? tokens::Text : tokens::Warn, FitTextEllipsis(name.c_str(), half_w - 24.0f, hf).c_str());
        char meta[256];
        if (fw.found) {
            const std::string commit = fw.commit.empty() ? std::string("commit unknown") : ("commit " + fw.commit);
            if (fw.has_bundle) {
                std::snprintf(meta, sizeof(meta), "%s  \xC2\xB7  %s  \xC2\xB7  kernel + rootfs  \xC2\xB7  %.1f MB",
                              fw.label.c_str(), commit.c_str(),
                              static_cast<double>(fw.size + fw.kernel_size) / (1024.0 * 1024.0));
            } else {
                std::snprintf(meta, sizeof(meta), "%s  \xC2\xB7  %s  \xC2\xB7  %.1f MB",
                              fw.label.c_str(), commit.c_str(),
                              static_cast<double>(fw.size) / (1024.0 * 1024.0));
            }
        } else {
            std::snprintf(meta, sizeof(meta), "Place rootfs.squashfs.ssc338q in firmware/out");
        }
        DrawF(dl, cf, ImVec2(rb0.x, box0.y + 55.0f), tokens::TextMuted,
              FitTextEllipsis(meta, half_w - 24.0f, cf).c_str());

        // Explicit Up to date / Update available / Mismatch indicator.
        const auto rel = compare_running_vs_selected(vtx, fw.commit, fw.build_time);
        ImVec4 rel_col = tokens::TextMuted;
        if (rel.relation == FirmwareRelation::UpToDate) rel_col = tokens::Ok;
        else if (rel.relation == FirmwareRelation::UpdateAvailable) rel_col = tokens::Warn;
        else if (rel.relation == FirmwareRelation::Mismatch) rel_col = tokens::Err;
        DrawF(dl, cf, ImVec2(box0.x + 16.0f, box0.y + 78.0f), rel_col,
              FitTextEllipsis((rel.label + "  —  " + rel.detail).c_str(), aw - 32.0f, cf).c_str());
        ImGui::InvisibleButton("flash_info_tip", ImVec2(aw, 104.0f));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Running FW: %s\nManifest commit: %s\nSelected commit: %s\nBuild: %s\n%s",
                              format_running_fw(vtx).c_str(),
                              vtx.manifest_commit.empty() ? "unknown" : vtx.manifest_commit.c_str(),
                              fw.commit.empty() ? "unknown" : fw.commit.c_str(),
                              fw.build_time.empty() ? "unknown" : fw.build_time.c_str(),
                              fw.found ? fw.path.c_str() : "no selected image");
        }
        ImGui::Dummy(ImVec2(0.0f, 16.0f));

        struct StepInfo {
            const char* title;
            std::string status;
            ImVec4 status_color;
            bool done;
        };
        std::vector<StepInfo> steps;
        char vbat[64];
        if (vtx.lipo_vbat_mv > 1000u) {
            std::snprintf(vbat, sizeof(vbat), "Battery %.2f V", static_cast<float>(vtx.lipo_vbat_mv) / 1000.0f);
            steps.push_back({"Connect a LiPo battery", vbat, vtx.lipo_vbat_mv > 6000u ? tokens::Ok : tokens::Warn, vtx.lipo_vbat_mv > 6000u});
        } else {
            steps.push_back({"Connect a LiPo battery", "Required before flashing", tokens::TextMuted, false});
        }
        steps.push_back({"Connect the Air Unit", vtx.connected ? "Connected" : "Plug in USB-C or set IP in Advanced",
                         vtx.connected ? tokens::Ok : tokens::TextMuted, vtx.connected});
        steps.push_back({"Run the update", fw.found ? "SHA-256 and U-Boot checks included" : "No image available",
                         fw.found ? tokens::TextMuted : tokens::Warn, false});

        for (size_t i = 0; i < steps.size(); ++i) {
            const ImVec2 sp = ImGui::GetCursorScreenPos();
            const ImVec2 c_c(sp.x + 12.0f, sp.y + 15.0f);
            dl->AddCircleFilled(c_c, 11.0f, Col(tokens::Input));
            dl->AddCircle(c_c, 11.0f, Col(steps[i].done ? tokens::Ok : tokens::BorderHover), 0, 1.2f);
            if (steps[i].done) {
                DrawIcon(dl, Icon::Check, c_c, 12.0f, Col(tokens::Ok), 1.7f);
            } else {
                char num[8];
                std::snprintf(num, sizeof(num), "%zu", i + 1);
                const ImVec2 ns = MeasureF(cf, num);
                DrawF(dl, cf, ImVec2(c_c.x - ns.x * 0.5f, c_c.y - ns.y * 0.5f), tokens::TextMuted, num);
            }
            const ImVec2 tsz = MeasureF(bf, steps[i].title);
            DrawF(dl, bf, ImVec2(sp.x + 34.0f, sp.y + 4.0f), tokens::Text, steps[i].title);
            DrawF(dl, cf, ImVec2(sp.x + 34.0f, sp.y + 4.0f + tsz.y + 2.0f), steps[i].status_color,
                  FitTextEllipsis(steps[i].status.c_str(), aw - 34.0f, cf).c_str());
            ImGui::Dummy(ImVec2(aw, 39.0f));
        }
        ImGui::Dummy(ImVec2(0.0f, 16.0f));

        const bool can_flash = fw.found && !is_running;
        const ImVec2 bp = ImGui::GetCursorScreenPos();
        if (DrawButtonAt("flash_start", "Flash Firmware via USB", bp, ImVec2(aw, 44.0f),
                         ButtonVariant::Primary, can_flash, Icon::Download)) {
            const std::string target = ssh_host[0] ? std::string(ssh_host) : svc_.prefs.vtx_ip;
            OtaFlashRequest req;
            req.transport = (adv_open && transport_idx == 2) ? OtaTransport::SshScp : OtaTransport::Http;
            req.allow_ssh_fallback = !(adv_open && transport_idx == 1);
            req.host = target;
            req.http_port = svc_.prefs.vtx_port;
            req.ssh_user = "root";
            req.ssh_password = ssh_pass;
            req.image_path = (adv_open && img_buf[0]) ? img_buf : fw.path;
            const auto& parts = mario_aio_partitions();
            const int selected_part = (!adv_open && fw.has_bundle)
                ? 1 : std::clamp(part_idx, 0, static_cast<int>(parts.size()) - 1);
            req.partition = parts[static_cast<size_t>(selected_part)];
            req.kernel_path = (!adv_open && fw.has_bundle) ? fw.kernel_path : std::string();
            req.expected_sha256 = "";
            req.verify_running_commit = true;
            req.reboot_timeout_s = 45;
            if (req.image_path == fw.path) {
                req.expected_commit = fw.commit;
                req.expected_build_time = fw.build_time;
            } else {
                const auto img_rel = read_firmware_release_info(
                    std::filesystem::path(req.image_path).parent_path().string());
                req.expected_commit = img_rel.commit;
                req.expected_build_time = img_rel.build_time;
            }
            req.lipo_confirmed = false;
            req.reboot_after_flash = true;
            pending_flash_req_ = req;
            pending_flash_valid_ = true;
            flash_check_ = false;
            flash_modal_.open_requested = true;
        }
        ImGui::Dummy(ImVec2(aw, 44.0f));
        ImGui::Dummy(ImVec2(0.0f, 16.0f));

        if (is_running) {
            std::string disp_stage = stage;
            const auto ep = disp_stage.find(" [Elapsed:");
            if (ep != std::string::npos) disp_stage = disp_stage.substr(0, ep);
            if (disp_stage.rfind("Step 3/5", 0) == 0 || disp_stage.rfind("Step 4/5", 0) == 0) {
                disp_stage += " [Elapsed: " + std::to_string(stage_elapsed_s) + "s]";
            }
            if (cf) ImGui::PushFont(cf);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + aw);
            ImGui::TextColored(tokens::Text, "%s", disp_stage.c_str());
            ImGui::PopTextWrapPos();
            if (cf) ImGui::PopFont();
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1(p0.x + aw, p0.y + 8.0f);
            dl->AddRectFilled(p0, p1, Col(tokens::Input), 4.0f);
            const float frac = std::clamp(prog, 0.0f, 1.0f);
            if (frac > 0.005f) {
                dl->AddRectFilled(p0, ImVec2(p0.x + aw * frac, p1.y), Col(tokens::Accent), 4.0f);
            }
            ImGui::Dummy(ImVec2(aw, 12.0f));
        } else if (has_res) {
            const bool verified = res.ok && res.outcome == OtaFlashOutcome::Verified;
            const ImVec4 rc = verified ? tokens::Ok : tokens::Err;
            DrawIcon(dl, verified ? Icon::Check : Icon::Warn,
                     ImVec2(ImGui::GetCursorScreenPos().x + 9.0f, ImGui::GetCursorScreenPos().y + 9.0f),
                     16.0f, Col(rc), 1.7f);
            ImGui::Dummy(ImVec2(22.0f, 18.0f));
            ImGui::SameLine(0.0f, 8.0f);
            if (bf) ImGui::PushFont(bf);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(rc, "%s", verified ? res.detail.c_str() : res.detail.c_str());
            ImGui::PopTextWrapPos();
            if (bf) ImGui::PopFont();
        } else {
            if (cf) ImGui::PushFont(cf);
            ImGui::TextColored(tokens::TextMuted, "Bootloader region is never touched during an update.");
            if (cf) ImGui::PopFont();
        }

        ImGui::Dummy(ImVec2(0.0f, 16.0f));
        {
            const ImVec2 sp = ImGui::GetCursorScreenPos();
            const ImVec2 ts = MeasureF(bf, "Advanced options");
            bool adv = adv_open;
            ImGui::SetCursorScreenPos(ImVec2(sp.x, sp.y + 1.0f));
            if (ToggleSwitch("flash_adv", &adv)) adv_open = adv;
            DrawF(dl, bf, ImVec2(sp.x + 56.0f, sp.y + (24.0f - ts.y) * 0.5f), tokens::TextMuted, "Advanced options");
            ImGui::SetCursorScreenPos(ImVec2(sp.x, sp.y));
            ImGui::Dummy(ImVec2(aw, 28.0f));
        }
        if (adv_open) {
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            if (bf) ImGui::PushFont(bf);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 8.0f));
            CaptionF("Firmware image path");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##flash_img", img_buf, sizeof(img_buf));
            CaptionF("Air Unit IP");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##flash_host", ssh_host, sizeof(ssh_host));
            CaptionF("Transport");
            const char* t_labels[] = {"Auto (HTTP + SSH fallback)", "HTTP only", "SSH / SCP"};
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##flash_transport", &transport_idx, t_labels, 3);
            CaptionF("SSH password (only if legacy VTX falls back to SSH)");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##flash_pass", ssh_pass, sizeof(ssh_pass), ImGuiInputTextFlags_Password);
            CaptionF("Partition");
            const char* p_labels[] = {"kernel", "rootfs"};
            part_idx = std::clamp(part_idx, 0, 1);
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##flash_part", &part_idx, p_labels, 2);
            ImGui::PopStyleVar(2);
            if (bf) ImGui::PopFont();
        }
    }
    EndCard();
    const float h_update = LastCardHeight();

    ImGui::SetCursorScreenPos(ImVec2(row.x + lw + gap, row.y));
    BeginCard("flash_conn", ImVec2(rw, 0.0f), tokens::S20, false);
    {
        SectionHeader("Connection");
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        const char* st = vtx.connected
            ? (vtx.rf_state.empty() ? "Connected" : vtx.rf_state.c_str())
            : (vtx.ever_connected ? "Disconnected / Reconnecting..." : "Air Unit offline");
        StatusBadge(st, vtx.connected ? tokens::Ok : (vtx.ever_connected ? tokens::Warn : tokens::TextMuted),
                    true, vtx.connected);
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        const std::string endpoint_host = ssh_host[0] ? std::string(ssh_host) : svc_.prefs.vtx_ip;
        KeyValueRow("Endpoint", (std::to_string(svc_.prefs.vtx_port) + "  /  " + endpoint_host).c_str());
        KeyValueRow("Running FW", format_running_fw(vtx).c_str());
        if (!vtx.manifest_commit.empty()) {
            KeyValueRow("Manifest FW", vtx.manifest_commit.c_str());
        }
        if (vtx.last_ota_state != "none") {
            const std::string ota_line = vtx.last_ota_state +
                (vtx.last_ota_error.empty() ? "" : (" — " + vtx.last_ota_error));
            KeyValueRow("Last OTA", ota_line.c_str());
        }
        KeyValueRow("Radio", vtx.radio_ready ? "0bda:881a ready" : "0bda:881a off");
        KeyValueRow("Battery", format_vbat(vtx.lipo_vbat_mv).c_str());
        if (!vtx.connected) {
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            if (cf) ImGui::PushFont(cf);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(tokens::TextMuted,
                               "USB-C Ethernet fallback: Air Unit 192.168.2.10, PC adapter 192.168.2.2/24.");
            ImGui::PopTextWrapPos();
            if (cf) ImGui::PopFont();
        }
        if (vtx.disconnect_count >= 2) {
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            if (cf) ImGui::PushFont(cf);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(tokens::Warn,
                               "Repeated USB-only connection drops. Flashing/RF on Mario AIO is more stable "
                               "with a LiPo battery connected and a cooling fan; PC USB ports can brown out.");
            ImGui::PopTextWrapPos();
            if (cf) ImGui::PopFont();
        }
    }
    EndCard();
    const float h_conn = LastCardHeight();

    ImGui::SetCursorScreenPos(ImVec2(row.x + lw + gap, row.y + h_conn + gap));
    BeginCard("flash_sd", ImVec2(rw, 0.0f), tokens::S20, false);
    {
        SectionHeader("Recovery SD Card");
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        if (cf) ImGui::PushFont(cf);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(tokens::TextMuted, "Write recovery markers to the Air Unit microSD card.");
        ImGui::PopTextWrapPos();
        if (cf) ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, 8.0f));

        if (!drives.empty() && sd_path[0] == '\0') {
            std::snprintf(sd_path, sizeof(sd_path), "%s", drives[0].path.c_str());
        }
        if (bf) ImGui::PushFont(bf);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 6.0f));
        CaptionF("microSD path");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##flash_sd_path", sd_path, sizeof(sd_path));
        ImGui::PopStyleVar();
        if (bf) ImGui::PopFont();
        if (!drives.empty()) {
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            const std::string dlbl = "Use " + drives[0].path + "##flash_sd_use";
            if (SecondaryButton(dlbl.c_str(), 30.0f, Icon::Folder)) {
                std::snprintf(sd_path, sizeof(sd_path), "%s", drives[0].path.c_str());
            }
        }
        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        const float aw = ImGui::GetContentRegionAvail().x;
        auto full_btn = [&](const char* id, const char* label, Icon icon) -> bool {
            const ImVec2 bp = ImGui::GetCursorScreenPos();
            const bool clk = DrawButtonAt(id, label, bp, ImVec2(aw, 34.0f), ButtonVariant::Secondary, true, icon);
            ImGui::Dummy(ImVec2(aw, 34.0f));
            ImGui::Dummy(ImVec2(0.0f, 6.0f));
            return clk;
        };
        if (full_btn("flash_sd_safe", "Write FALCON_SAFE_MODE", Icon::Warn)) {
            std::string out, err;
            sd_feedback = write_recovery_safe_mode_marker(sd_path, out, err) ? ("Wrote " + out) : err;
            svc_.state.push_toast(sd_feedback, err.empty() ? ToastSeverity::Ok : ToastSeverity::Err);
        }
        if (full_btn("flash_sd_reset", "Write FALCON_RESET.txt (+ legacy)", Icon::Refresh)) {
            std::string out, err;
            sd_feedback = write_recovery_reset_marker(sd_path, out, err) ? ("Wrote " + out) : err;
            svc_.state.push_toast(sd_feedback, err.empty() ? ToastSeverity::Ok : ToastSeverity::Err);
        }
        if (full_btn("flash_sd_json", "Export falcon.json", Icon::Folder)) {
            FalconAirConfig def{};
            std::string out, err;
            sd_feedback = write_recovery_falcon_json(sd_path, def, out, err) ? ("Wrote " + out) : err;
            svc_.state.push_toast(sd_feedback, err.empty() ? ToastSeverity::Ok : ToastSeverity::Err);
        }
        if (!sd_feedback.empty()) {
            if (cf) ImGui::PushFont(cf);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(tokens::TextMuted, "%s", FitTextEllipsis(sd_feedback.c_str(), aw, cf).c_str());
            ImGui::PopTextWrapPos();
            if (cf) ImGui::PopFont();
        }
    }
    EndCard();
    const float h_sd = LastCardHeight();
    (void)mf;
    ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + std::max(h_update, h_conn + gap + h_sd) + tokens::S16));
    ImGui::SetCursorPosX(pg.x);
    EndPage();
}

} // namespace falcon::ui
