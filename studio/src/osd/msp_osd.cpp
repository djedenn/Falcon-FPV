#include "osd/msp_osd.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace falcon {

namespace {
constexpr uint8_t kDpHeartbeat   = 0;
constexpr uint8_t kDpRelease     = 1;
constexpr uint8_t kDpClearScreen = 2;
constexpr uint8_t kDpWriteString = 3;
constexpr uint8_t kDpDrawScreen  = 4;
} // namespace

MspOsdState::MspOsdState()
{
    reset();
}

void MspOsdState::reset()
{
    std::lock_guard<std::mutex> lk(mu_);
    staging_.fill(' ');
    display_.fill(' ');
    rx_frames_ = 0;
    draw_count_ = 0;
    last_rx_ns_ = 0;
    has_content_ = false;
}

void MspOsdState::feed_displayport(const uint8_t* data, size_t len)
{
    if (!data || len == 0) return;

    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    std::lock_guard<std::mutex> lk(mu_);
    rx_frames_++;
    last_rx_ns_ = now_ns;

    const uint8_t subcmd = data[0];
    switch (subcmd) {
    case kDpHeartbeat:
        break;
    case kDpRelease:
    case kDpClearScreen:
        staging_.fill(' ');
        if (subcmd == kDpRelease) {
            display_.fill(' ');
            has_content_ = false;
        }
        break;
    case kDpWriteString:
        if (len >= 4) {
            const int row = static_cast<int>(data[1]);
            const int col = static_cast<int>(data[2]);
            // data[3] is attribute (blink/page); characters start at data[4]
            if (row >= 0 && row < kRows && col >= 0 && col < kCols) {
                for (size_t i = 4; i < len; ++i) {
                    const int c = col + static_cast<int>(i - 4);
                    if (c >= kCols) break;
                    const char ch = static_cast<char>(data[i]);
                    if (ch == '\0') break;
                    staging_[static_cast<size_t>(row) * kCols + static_cast<size_t>(c)] =
                        (ch >= 32 && ch < 127) ? ch : ' ';
                }
            }
        }
        break;
    case kDpDrawScreen:
        display_ = staging_;
        draw_count_++;
        has_content_ = false;
        for (char ch : display_) {
            if (ch != ' ') {
                has_content_ = true;
                break;
            }
        }
        break;
    default:
        break;
    }
}

MspOsdState::Snapshot MspOsdState::snapshot() const
{
    std::lock_guard<std::mutex> lk(mu_);
    Snapshot s;
    s.grid = display_;
    s.rx_frames = rx_frames_;
    s.draw_count = draw_count_;
    s.last_rx_ns = last_rx_ns_;
    s.has_content = has_content_;
    return s;
}

std::vector<uint8_t> MspOsdState::make_clear()
{
    return {kDpClearScreen};
}

std::vector<uint8_t> MspOsdState::make_write_string(uint8_t row, uint8_t col, uint8_t attr, const std::string& text)
{
    std::vector<uint8_t> out;
    out.reserve(4 + text.size());
    out.push_back(kDpWriteString);
    out.push_back(row);
    out.push_back(col);
    out.push_back(attr);
    for (char c : text) {
        out.push_back(static_cast<uint8_t>(c));
    }
    return out;
}

std::vector<uint8_t> MspOsdState::make_draw_screen()
{
    return {kDpDrawScreen};
}

} // namespace falcon
