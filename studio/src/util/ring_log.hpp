#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

enum class LogLevel : uint8_t {
    Debug = 0,
    Info  = 1,
    Warn  = 2,
    Error = 3,
};

struct LogEntry {
    uint64_t seq = 0;
    LogLevel level = LogLevel::Info;
    std::string timestamp;
    std::string tag;
    std::string message;
};

class RingLog {
public:
    explicit RingLog(size_t capacity = 2048);

    void log(LogLevel level, const std::string& tag, const std::string& msg);
    void debug(const std::string& tag, const std::string& msg) { log(LogLevel::Debug, tag, msg); }
    void info(const std::string& tag, const std::string& msg)  { log(LogLevel::Info,  tag, msg); }
    void warn(const std::string& tag, const std::string& msg)  { log(LogLevel::Warn,  tag, msg); }
    void error(const std::string& tag, const std::string& msg) { log(LogLevel::Error, tag, msg); }

    std::vector<LogEntry> snapshot() const;
    void clear();
    uint64_t latest_seq() const;

private:
    size_t capacity_;
    mutable std::mutex mu_;
    std::deque<LogEntry> entries_;
    uint64_t next_seq_ = 1;
};

const char* log_level_label(LogLevel lvl);

} // namespace falcon
