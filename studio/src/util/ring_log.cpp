#include "util/ring_log.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace falcon {

static std::string current_timestamp_hms_ms()
{
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms  = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t tt = system_clock::to_time_t(now);
    std::tm tm_val{};
#ifdef _WIN32
    localtime_s(&tm_val, &tt);
#else
    localtime_r(&tt, &tm_val);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d",
                  tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec,
                  static_cast<int>(ms.count()));
    return std::string(buf);
}

RingLog::RingLog(size_t capacity)
    : capacity_(capacity > 0 ? capacity : 512)
{
}

void RingLog::log(LogLevel level, const std::string& tag, const std::string& msg)
{
    LogEntry e;
    e.level = level;
    e.timestamp = current_timestamp_hms_ms();
    e.tag = tag;
    e.message = msg;

    std::lock_guard<std::mutex> lk(mu_);
    e.seq = next_seq_++;
    if (entries_.size() >= capacity_) {
        entries_.pop_front();
    }
    entries_.push_back(std::move(e));
}

std::vector<LogEntry> RingLog::snapshot() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return {entries_.begin(), entries_.end()};
}

void RingLog::clear()
{
    std::lock_guard<std::mutex> lk(mu_);
    entries_.clear();
}

uint64_t RingLog::latest_seq() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return next_seq_ - 1;
}

const char* log_level_label(LogLevel lvl)
{
    switch (lvl) {
    case LogLevel::Debug: return "DBG";
    case LogLevel::Info:  return "INF";
    case LogLevel::Warn:  return "WRN";
    case LogLevel::Error: return "ERR";
    }
    return "INF";
}

} // namespace falcon
