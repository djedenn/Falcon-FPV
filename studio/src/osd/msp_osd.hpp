#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

class MspOsdState {
public:
    static constexpr int kCols = 53;
    static constexpr int kRows = 20;

    MspOsdState();

    void reset();

    // Feed raw MSP_DISPLAYPORT (cmd 182) payload bytes
    void feed_displayport(const uint8_t* data, size_t len);

    struct Snapshot {
        std::array<char, kCols * kRows> grid{};
        uint64_t rx_frames = 0;
        uint64_t draw_count = 0;
        int64_t last_rx_ns = 0;
        bool has_content = false;
    };

    Snapshot snapshot() const;

    // Helpers to construct MSP DisplayPort payloads (used by --sim)
    static std::vector<uint8_t> make_clear();
    static std::vector<uint8_t> make_write_string(uint8_t row, uint8_t col, uint8_t attr, const std::string& text);
    static std::vector<uint8_t> make_draw_screen();

private:
    mutable std::mutex mu_;
    std::array<char, kCols * kRows> staging_{};
    std::array<char, kCols * kRows> display_{};
    uint64_t rx_frames_ = 0;
    uint64_t draw_count_ = 0;
    int64_t last_rx_ns_ = 0;
    bool has_content_ = false;
};

} // namespace falcon
