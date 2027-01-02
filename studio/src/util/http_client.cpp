#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "util/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace falcon {

namespace {

#ifdef _WIN32
struct WsaInit {
    WsaInit() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WsaInit() { WSACleanup(); }
};
static WsaInit g_wsa_init;
using sock_t = SOCKET;
constexpr sock_t kInvalidSock = INVALID_SOCKET;
inline void close_sock(sock_t s) { closesocket(s); }
inline int last_sock_err() { return WSAGetLastError(); }
#else
using sock_t = int;
constexpr sock_t kInvalidSock = -1;
inline void close_sock(sock_t s) { ::close(s); }
inline int last_sock_err() { return errno; }
#endif

int set_nonblock(sock_t s, bool nb)
{
#ifdef _WIN32
    u_long mode = nb ? 1UL : 0UL;
    return ioctlsocket(s, FIONBIO, &mode);
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(s, F_SETFL, nb ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
#endif
}

sock_t connect_with_timeout(const std::string& host, uint16_t port, int timeout_ms, std::string& err)
{
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%u", port);

    struct addrinfo* res = nullptr;
    int rc = getaddrinfo(host.c_str(), port_str, &hints, &res);
    if (rc != 0 || !res) {
        err = "DNS/address resolution failed";
        return kInvalidSock;
    }

    sock_t s = kInvalidSock;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == kInvalidSock) continue;

        set_nonblock(s, true);
        int crc = connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen));
        if (crc == 0) {
            set_nonblock(s, false);
            break;
        }
#ifdef _WIN32
        const int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK && e != WSAEINPROGRESS) {
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(s, &wfds);
        FD_SET(s, &efds);
        TIMEVAL tv{};
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int sel = select(0, nullptr, &wfds, &efds, &tv);
        if (sel <= 0 || FD_ISSET(s, &efds)) {
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        int so_err = 0;
        int len = sizeof(so_err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len);
        if (so_err != 0) {
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        set_nonblock(s, false);
        break;
#else
        if (errno != EINPROGRESS) {
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        struct pollfd pfd{};
        pfd.fd = s;
        pfd.events = POLLOUT;
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr <= 0) {
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        int so_err = 0;
        socklen_t len = sizeof(so_err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &len);
        if (so_err != 0) {
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        set_nonblock(s, false);
        break;
#endif
    }

    freeaddrinfo(res);
    if (s == kInvalidSock) {
        err = "Connection timed out or refused (err=" + std::to_string(last_sock_err()) + ")";
    }
    return s;
}

void set_rw_timeouts(sock_t s, int timeout_ms)
{
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

std::string decode_chunked(const std::string& raw)
{
    std::string out;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t eol = raw.find("\r\n", pos);
        if (eol == std::string::npos) break;
        std::string hex = raw.substr(pos, eol - pos);
        size_t semi = hex.find(';');
        if (semi != std::string::npos) hex.resize(semi);
        size_t chunk_sz = 0;
        try {
            chunk_sz = std::stoul(hex, nullptr, 16);
        } catch (...) {
            break;
        }
        pos = eol + 2;
        if (chunk_sz == 0) break;
        if (pos + chunk_sz > raw.size()) {
            out.append(raw, pos, raw.size() - pos);
            break;
        }
        out.append(raw, pos, chunk_sz);
        pos += chunk_sz + 2;
    }
    return out;
}

HttpResponse do_request(const std::string& host, uint16_t port, const std::string& req, int timeout_ms)
{
    HttpResponse resp;
    sock_t s = connect_with_timeout(host, port, timeout_ms, resp.error);
    if (s == kInvalidSock) {
        return resp;
    }
    set_rw_timeouts(s, timeout_ms);

    size_t sent = 0;
    while (sent < req.size()) {
        int w = send(s, req.data() + sent, static_cast<int>(req.size() - sent), 0);
        if (w <= 0) {
            resp.error = "Socket send failed";
            close_sock(s);
            return resp;
        }
        sent += static_cast<size_t>(w);
    }

    std::string raw;
    char buf[4096];
    for (;;) {
        int r = recv(s, buf, sizeof(buf), 0);
        if (r > 0) {
            raw.append(buf, static_cast<size_t>(r));
            if (raw.size() > 32 * 1024 * 1024) break;
        } else {
            break;
        }
    }
    close_sock(s);

    size_t hdr_end = raw.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        resp.error = "Malformed HTTP response";
        return resp;
    }

    std::string hdrs = raw.substr(0, hdr_end);
    std::string body = raw.substr(hdr_end + 4);

    size_t line_end = hdrs.find("\r\n");
    std::string status_line = (line_end == std::string::npos) ? hdrs : hdrs.substr(0, line_end);
    size_t sp = status_line.find(' ');
    if (sp != std::string::npos) {
        resp.status_code = std::atoi(status_line.c_str() + sp + 1);
    }

    std::string lower_hdrs = hdrs;
    std::transform(lower_hdrs.begin(), lower_hdrs.end(), lower_hdrs.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower_hdrs.find("transfer-encoding: chunked") != std::string::npos) {
        body = decode_chunked(body);
    }

    resp.body = std::move(body);
    resp.ok = (resp.status_code > 0);
    return resp;
}

} // namespace

HttpResponse http_get(const std::string& host, uint16_t port, const std::string& path, int timeout_ms)
{
    std::string req = "GET " + path + " HTTP/1.0\r\n"
                      "Host: " + host + ":" + std::to_string(port) + "\r\n"
                      "Connection: close\r\n\r\n";
    return do_request(host, port, req, timeout_ms);
}

HttpResponse http_post(const std::string& host, uint16_t port, const std::string& path,
                       const std::string& content_type, const std::string& body, int timeout_ms)
{
    std::string req = "POST " + path + " HTTP/1.0\r\n"
                      "Host: " + host + ":" + std::to_string(port) + "\r\n"
                      "Content-Type: " + content_type + "\r\n"
                      "Content-Length: " + std::to_string(body.size()) + "\r\n"
                      "Connection: close\r\n\r\n" + body;
    return do_request(host, port, req, timeout_ms);
}

std::string url_encode(const std::string& value)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xFu]);
            out.push_back(kHex[c & 0xFu]);
        }
    }
    return out;
}

} // namespace falcon
