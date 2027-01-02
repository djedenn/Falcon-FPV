#pragma once

#include <cstdint>
#include <string>

namespace falcon {

struct HttpResponse {
    bool ok = false;         // transport succeeded (HTTP status received)
    int status_code = 0;
    std::string body;
    std::string error;
};

HttpResponse http_get(const std::string& host, uint16_t port, const std::string& path, int timeout_ms = 2000);
HttpResponse http_post(const std::string& host, uint16_t port, const std::string& path,
                       const std::string& content_type, const std::string& body, int timeout_ms = 3000);

// URL query value encoder for Waybeam GET /api/v1/set?k=v
std::string url_encode(const std::string& value);

} // namespace falcon
