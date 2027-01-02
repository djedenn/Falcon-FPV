#pragma once

#include "app_state.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

struct AVFormatContext;
struct AVStream;

namespace falcon {

class DvrRecorder {
public:
    explicit DvrRecorder(AppState& state);
    ~DvrRecorder();

    bool start(const std::string& path, const std::string& format); // "ts" or "mp4"
    void stop();
    bool is_recording() const { return active_.load(); }

    void write_au(const uint8_t* annexb, size_t len);

private:
    bool open_muxer_with_extradata(const uint8_t* annexb, size_t len);

    AppState& state_;
    std::mutex mu_;
    std::atomic<bool> active_{false};

    AVFormatContext* fmt_ = nullptr;
    AVStream* stream_ = nullptr;
    std::string path_;
    std::string format_ = "ts";
    bool header_written_ = false;
    int64_t pts_ = 0;
    int64_t start_ms_ = 0;
};

} // namespace falcon
