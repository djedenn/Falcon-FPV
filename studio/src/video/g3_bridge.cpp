#include "video/g3_bridge.hpp"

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
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <libusb.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace falcon {

namespace {

// ---- Minimal zero-dependency protobuf wire helpers (for tinkerglass.control.v1) ----
void pb_varint(std::vector<uint8_t>& out, uint64_t v)
{
    do {
        uint8_t b = static_cast<uint8_t>(v & 0x7Fu);
        v >>= 7;
        if (v) b |= 0x80u;
        out.push_back(b);
    } while (v);
}

void pb_tag(std::vector<uint8_t>& out, uint32_t field, uint32_t wire_type)
{
    pb_varint(out, (static_cast<uint64_t>(field) << 3) | (wire_type & 7u));
}

void pb_bytes(std::vector<uint8_t>& out, uint32_t field, const uint8_t* data, size_t len)
{
    pb_tag(out, field, 2);
    pb_varint(out, len);
    out.insert(out.end(), data, data + len);
}

void pb_string(std::vector<uint8_t>& out, uint32_t field, const std::string& s)
{
    pb_bytes(out, field, reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

void pb_u32(std::vector<uint8_t>& out, uint32_t field, uint32_t v)
{
    pb_tag(out, field, 0);
    pb_varint(out, v);
}

bool pb_read_varint(const uint8_t* data, size_t len, size_t& pos, uint64_t& out)
{
    out = 0;
    unsigned shift = 0;
    while (pos < len && shift < 64u) {
        uint8_t b = data[pos++];
        out |= static_cast<uint64_t>(b & 0x7Fu) << shift;
        if (!(b & 0x80u)) return true;
        shift += 7u;
    }
    return false;
}

bool pb_skip_field(const uint8_t* data, size_t len, size_t& pos, uint32_t wire_type)
{
    uint64_t v = 0;
    switch (wire_type) {
    case 0: return pb_read_varint(data, len, pos, v);
    case 1:
        if (pos > len || len - pos < 8u) return false;
        pos += 8u;
        return true;
    case 2:
        if (!pb_read_varint(data, len, pos, v) || v > len - pos) return false;
        pos += static_cast<size_t>(v);
        return true;
    case 5:
        if (pos > len || len - pos < 4u) return false;
        pos += 4u;
        return true;
    default:
        return false;
    }
}

bool pb_read_len_delim(const uint8_t* data, size_t len, size_t& pos,
                       const uint8_t*& sub, size_t& sub_len)
{
    uint64_t n = 0;
    if (!pb_read_varint(data, len, pos, n) || n > len - pos) return false;
    sub = data + pos;
    sub_len = static_cast<size_t>(n);
    pos += sub_len;
    return true;
}

// ---- Platform socket helpers (TCP bridge mode) ----
#ifdef _WIN32
struct WsaInit {
    WsaInit()
    {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WsaInit() { WSACleanup(); }
};
static WsaInit g_g3_wsa_init;
using sock_t = SOCKET;
constexpr sock_t kInvalidSock = INVALID_SOCKET;
inline void close_sock(sock_t s) { closesocket(s); }
inline int last_sock_err() { return WSAGetLastError(); }
inline bool err_in_progress(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
inline bool err_would_block(int e) { return e == WSAEWOULDBLOCK; }
inline bool err_intr(int) { return false; }
#else
using sock_t = int;
constexpr sock_t kInvalidSock = -1;
inline void close_sock(sock_t s) { ::close(s); }
inline int last_sock_err() { return errno; }
inline bool err_in_progress(int e) { return e == EINPROGRESS; }
inline bool err_would_block(int e) { return e == EAGAIN || e == EWOULDBLOCK; }
inline bool err_intr(int e) { return e == EINTR; }
#endif

bool set_nonblock(sock_t s)
{
#ifdef _WIN32
    u_long mode = 1UL;
    return ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

bool wait_writable(sock_t s, int timeout_ms)
{
#ifdef _WIN32
    fd_set wfds, efds;
    FD_ZERO(&wfds);
    FD_ZERO(&efds);
    FD_SET(s, &wfds);
    FD_SET(s, &efds);
    TIMEVAL tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int sel = select(0, nullptr, &wfds, &efds, &tv);
    return sel > 0 && FD_ISSET(s, &wfds) && !FD_ISSET(s, &efds);
#else
    struct pollfd pfd{};
    pfd.fd = s;
    pfd.events = POLLOUT;
    int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0) return false;
    return (pfd.revents & POLLOUT) != 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0;
#endif
}

sock_t connect_nonblock(const std::string& host, uint16_t port, int timeout_ms, std::string& err)
{
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port));
    struct addrinfo* res = nullptr;
    int rc = getaddrinfo(host.c_str(), port_str, &hints, &res);
    if (rc != 0 || !res) {
        err = "address resolution failed";
        return kInvalidSock;
    }
    sock_t s = kInvalidSock;
    int last_err = 0;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == kInvalidSock) { last_err = last_sock_err(); continue; }
        set_nonblock(s);
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
        int crc = connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen));
        if (crc == 0) break;
        int e = last_sock_err();
        if (!err_in_progress(e)) {
            last_err = e;
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        if (!wait_writable(s, timeout_ms)) {
            last_err = last_sock_err();
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        int so_err = 0;
#ifdef _WIN32
        int len = sizeof(so_err);
#else
        socklen_t len = sizeof(so_err);
#endif
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len);
        if (so_err != 0) {
            last_err = so_err;
            close_sock(s);
            s = kInvalidSock;
            continue;
        }
        break;
    }
    freeaddrinfo(res);
    if (s == kInvalidSock) {
        err = "connect failed (err=" + std::to_string(last_err ? last_err : last_sock_err()) + ")";
    }
    return s;
}

bool peer_closed(sock_t s)
{
    char c = 0;
    int r = recv(s, &c, 1, MSG_PEEK);
    if (r == 0) return true;
    if (r > 0) return false;
    int e = last_sock_err();
    return !err_would_block(e) && !err_intr(e);
}

// ---- USB Direct (Tinkerglass SDK 1.5.0 links-v1) session helper ----
struct UsbSession {
    libusb_context* ctx = nullptr;
    libusb_device_handle* dev = nullptr;
    int iface = -1;
    uint8_t ep_out = 0;
    uint8_t ep_in = 0;
    int ep_out_mps = 512;
    uint8_t stream_ch = 0;

    bool is_open() const { return dev != nullptr && stream_ch > 0; }

    void close(bool send_stream_close)
    {
        if (dev && iface >= 0) {
            if (send_stream_close && stream_ch > 0) {
                auto msg = tglink::EncodeStreamClose(2u, stream_ch);
                auto frm = tglink::WrapFrame(0u, msg.data(), msg.size());
                int xfer = 0;
                (void)libusb_bulk_transfer(dev, ep_out, frm.data(), static_cast<int>(frm.size()), &xfer, 120);
            }
            (void)libusb_release_interface(dev, iface);
        }
        if (dev) libusb_close(dev);
        dev = nullptr;
        iface = -1;
        ep_out = 0;
        ep_in = 0;
        ep_out_mps = 512;
        stream_ch = 0;
    }

    ~UsbSession()
    {
        close(false);
        if (ctx) libusb_exit(ctx);
    }

    bool send_frame_bytes(uint8_t channel, const uint8_t* data, size_t len, int timeout_ms, std::string& err)
    {
        if (!dev) { err = "USB closed"; return false; }
        auto frm = tglink::WrapFrame(channel, data, len);
        size_t off = 0;
        while (off < frm.size()) {
            int xfer = 0;
            int chunk = static_cast<int>(std::min<size_t>(frm.size() - off, 65536u));
            int rc = libusb_bulk_transfer(dev, ep_out, frm.data() + off, chunk, &xfer, timeout_ms);
            if (rc != 0) {
                err = std::string("USB bulk OUT: ") + libusb_error_name(rc);
                return false;
            }
            off += static_cast<size_t>(xfer);
        }
        if (ep_out_mps > 0 && (frm.size() % static_cast<size_t>(ep_out_mps)) == 0) {
            uint8_t zlp = 0;
            int xfer = 0;
            int rc = libusb_bulk_transfer(dev, ep_out, &zlp, 0, &xfer, timeout_ms);
            if (rc != 0) {
                err = std::string("USB ZLP: ") + libusb_error_name(rc);
                return false;
            }
        }
        return true;
    }

    bool recv_control_frame(std::vector<uint8_t>& out_payload, int timeout_ms, std::string& err)
    {
        std::vector<uint8_t> buf;
        std::vector<uint8_t> tmp(4096);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (rem < 20) rem = 20;
            int xfer = 0;
            int rc = libusb_bulk_transfer(dev, ep_in, tmp.data(), static_cast<int>(tmp.size()),
                                          &xfer, std::min(rem, 150));
            if (rc == LIBUSB_ERROR_TIMEOUT) continue;
            if (rc != 0) {
                err = std::string("USB bulk IN: ") + libusb_error_name(rc);
                return false;
            }
            if (xfer > 0) buf.insert(buf.end(), tmp.data(), tmp.data() + xfer);
            while (!buf.empty()) {
                uint8_t ch = 0;
                std::vector<uint8_t> pl;
                size_t consumed = 0;
                if (!tglink::ParseFrame(buf.data(), buf.size(), ch, pl, consumed)) {
                    if (buf[0] != tglink::kFrameMagic) {
                        buf.erase(buf.begin());
                        continue;
                    }
                    break;
                }
                buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(consumed));
                if (ch == 0) {
                    out_payload = std::move(pl);
                    return true;
                }
            }
        }
        err = "USB control handshake timeout";
        return false;
    }

    bool try_open_and_handshake(std::string& err)
    {
        if (!ctx) {
            int rc = libusb_init(&ctx);
            if (rc != 0) {
                err = std::string("libusb_init failed: ") + libusb_error_name(rc);
                return false;
            }
        }
        libusb_device** list = nullptr;
        ssize_t count = libusb_get_device_list(ctx, &list);
        if (count < 0) {
            err = "libusb_get_device_list failed";
            return false;
        }
        bool found_g3 = false;
        std::string last_detail;
        for (ssize_t i = 0; i < count; ++i) {
            libusb_device_descriptor desc{};
            if (libusb_get_device_descriptor(list[i], &desc) != 0) continue;
            /* STRICT FILTER: ONLY Tinkerglass Goggles 3 (0x2CA3:0x0020). NEVER touch RTL8812AU (0x0BDA:*). */
            if (desc.idVendor != tglink::kUsbVid || desc.idProduct != tglink::kUsbPid) continue;
            found_g3 = true;

            libusb_config_descriptor* cfg = nullptr;
            if (libusb_get_active_config_descriptor(list[i], &cfg) != 0 || !cfg) {
                last_detail = "cannot read USB config descriptor";
                continue;
            }
            struct Cand { int iface; uint8_t ep_out; uint8_t ep_in; int mps; };
            std::vector<Cand> cands;
            for (int ii = 0; ii < cfg->bNumInterfaces; ++ii) {
                const auto& intf = cfg->interface[ii];
                for (int ai = 0; ai < intf.num_altsetting; ++ai) {
                    const auto& alt = intf.altsetting[ai];
                    if (alt.bInterfaceClass != tglink::kUsbIfClass ||
                        alt.bInterfaceSubClass != tglink::kUsbIfSubClass ||
                        alt.bInterfaceProtocol != tglink::kUsbIfProtocol)
                        continue;
                    uint8_t eo = 0, ei = 0;
                    int mps = 512;
                    for (int ei_idx = 0; ei_idx < alt.bNumEndpoints; ++ei_idx) {
                        const auto& ep = alt.endpoint[ei_idx];
                        if ((ep.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) != LIBUSB_TRANSFER_TYPE_BULK)
                            continue;
                        if (ep.bEndpointAddress & LIBUSB_ENDPOINT_IN) {
                            ei = ep.bEndpointAddress;
                        } else {
                            eo = ep.bEndpointAddress;
                            mps = ep.wMaxPacketSize > 0 ? ep.wMaxPacketSize : 512;
                        }
                    }
                    if (eo && ei) cands.push_back({alt.bInterfaceNumber, eo, ei, mps});
                }
            }
            libusb_free_config_descriptor(cfg);
            if (cands.empty()) {
                last_detail = "Goggles 3 not in tinkerglass links-v1 USB mode (ff/54/01 missing)";
                continue;
            }
            libusb_device_handle* h = nullptr;
            int orc = libusb_open(list[i], &h);
            if (orc != 0 || !h) {
                last_detail = std::string("USB open failed: ") + libusb_error_name(orc);
                continue;
            }
            for (const auto& c : cands) {
                int crc = libusb_claim_interface(h, c.iface);
                if (crc != 0) {
                    last_detail = std::string("USB link interface busy: ") + libusb_error_name(crc);
                    continue;
                }
                dev = h;
                iface = c.iface;
                ep_out = c.ep_out;
                ep_in = c.ep_in;
                ep_out_mps = c.mps;
                h = nullptr;

                // 1) Hello -> Welcome (Protocol v2)
                auto hello = tglink::EncodeHello("falcon-studio 2.0");
                if (!send_frame_bytes(0u, hello.data(), hello.size(), 500, last_detail)) {
                    close(false);
                    break;
                }
                bool got_welcome = false;
                uint32_t proto = 0;
                std::string ver;
                for (int tries = 0; tries < 6 && !got_welcome; ++tries) {
                    std::vector<uint8_t> pl;
                    if (!recv_control_frame(pl, 800, last_detail)) break;
                    if (tglink::DecodeWelcome(pl.data(), pl.size(), proto, ver)) got_welcome = true;
                }
                if (!got_welcome) {
                    if (last_detail.empty()) last_detail = "missing Welcome from core.link";
                    close(false);
                    break;
                }
                if (proto != tglink::kProtocolV2) {
                    last_detail = "unsupported core.link protocol v" + std::to_string(proto) + " (need v2)";
                    close(false);
                    break;
                }

                // 2) StreamOpen{service="falcon"} -> StreamOpened{channel}
                auto open_msg = tglink::EncodeStreamOpen(1u, "falcon");
                if (!send_frame_bytes(0u, open_msg.data(), open_msg.size(), 500, last_detail)) {
                    close(false);
                    break;
                }
                bool got_opened = false;
                uint32_t code = 0, ch = 0;
                std::string resp_msg;
                for (int tries = 0; tries < 8 && !got_opened; ++tries) {
                    std::vector<uint8_t> pl;
                    if (!recv_control_frame(pl, 1200, last_detail)) break;
                    if (tglink::DecodeStreamOpened(pl.data(), pl.size(), 1u, code, ch, resp_msg))
                        got_opened = true;
                }
                if (!got_opened) {
                    if (last_detail.empty()) last_detail = "StreamOpen('falcon') timed out";
                    close(false);
                    break;
                }
                if (code != 0 || ch == 0 || ch > 255u) {
                    last_detail = resp_msg.empty()
                        ? ("StreamOpen('falcon') failed (code=" + std::to_string(code) + ")")
                        : resp_msg;
                    close(false);
                    break;
                }
                stream_ch = static_cast<uint8_t>(ch);
                libusb_free_device_list(list, 1);
                err.clear();
                return true;
            }
            if (h) libusb_close(h);
        }
        libusb_free_device_list(list, 1);
        err = found_g3 ? (last_detail.empty() ? "Goggles 3 USB link unavailable" : last_detail)
                       : "Waiting for Goggles 3 USB (2ca3:0020, ff/54/01)...";
        return false;
    }
};

constexpr size_t kMaxFramePayload = 65536;
constexpr size_t kFrameHeader = 8;
constexpr size_t kMaxQueuedFrames = 16384;
constexpr size_t kMaxQueuedBytes = 32u * 1024u * 1024u;
constexpr uint64_t kTcpReconnectDelayMs = 300;
constexpr uint64_t kUsbReconnectDelayMs = 500;

} // namespace

// ---- tglink protocol implementation ----
namespace tglink {

std::vector<uint8_t> WrapFrame(uint8_t channel, const uint8_t* payload, size_t len)
{
    std::vector<uint8_t> out(kFrameHeader + len);
    out[0] = kFrameMagic;
    out[1] = kFrameVersion;
    out[2] = channel;
    out[3] = 0;
    const uint32_t n = static_cast<uint32_t>(len);
    out[4] = static_cast<uint8_t>(n & 0xFFu);
    out[5] = static_cast<uint8_t>((n >> 8) & 0xFFu);
    out[6] = static_cast<uint8_t>((n >> 16) & 0xFFu);
    out[7] = static_cast<uint8_t>((n >> 24) & 0xFFu);
    if (payload && len) std::memcpy(out.data() + kFrameHeader, payload, len);
    return out;
}

bool ParseFrame(const uint8_t* data, size_t len, uint8_t& channel,
                std::vector<uint8_t>& payload, size_t& consumed)
{
    consumed = 0;
    if (!data || len < kFrameHeader) return false;
    if (data[0] != kFrameMagic || data[1] != kFrameVersion || data[3] != 0) return false;
    const uint32_t n = static_cast<uint32_t>(data[4]) |
                       (static_cast<uint32_t>(data[5]) << 8) |
                       (static_cast<uint32_t>(data[6]) << 16) |
                       (static_cast<uint32_t>(data[7]) << 24);
    const size_t max_len = data[2] ? kMaxStreamChunk : kMaxControlPayload;
    if (n > max_len || len < kFrameHeader + n) return false;
    channel = data[2];
    payload.assign(data + kFrameHeader, data + kFrameHeader + n);
    consumed = kFrameHeader + n;
    return true;
}

std::vector<uint8_t> EncodeHello(const std::string& client_name)
{
    std::vector<uint8_t> hello;
    pb_u32(hello, 1, kRolePcApp);
    pb_u32(hello, 2, kProtocolV2);
    if (!client_name.empty()) pb_string(hello, 3, client_name);
    std::vector<uint8_t> msg;
    pb_bytes(msg, 1, hello.data(), hello.size()); // ClientMessage.hello = 1
    return msg;
}

std::vector<uint8_t> EncodeStreamOpen(uint32_t req_id, const std::string& service)
{
    std::vector<uint8_t> so;
    pb_string(so, 1, service);                    // StreamOpen.service = 1
    std::vector<uint8_t> req;
    pb_u32(req, 1, req_id);                       // Request.id = 1
    pb_bytes(req, 37, so.data(), so.size());      // Request.stream_open = 37
    std::vector<uint8_t> msg;
    pb_bytes(msg, 2, req.data(), req.size());     // ClientMessage.request = 2
    return msg;
}

std::vector<uint8_t> EncodeStreamClose(uint32_t req_id, uint32_t channel)
{
    std::vector<uint8_t> sc;
    pb_u32(sc, 1, channel);                       // StreamClose.channel = 1
    std::vector<uint8_t> req;
    pb_u32(req, 1, req_id);                       // Request.id = 1
    pb_bytes(req, 38, sc.data(), sc.size());      // Request.stream_close = 38
    std::vector<uint8_t> msg;
    pb_bytes(msg, 2, req.data(), req.size());     // ClientMessage.request = 2
    return msg;
}

bool DecodeWelcome(const uint8_t* data, size_t len, uint32_t& protocol_out, std::string& version_out)
{
    protocol_out = 0;
    version_out.clear();
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!pb_read_varint(data, len, pos, tag)) return false;
        uint32_t field = static_cast<uint32_t>(tag >> 3);
        uint32_t wt = static_cast<uint32_t>(tag & 7u);
        if (field == 1 && wt == 2) { // ServerMessage.welcome = 1
            const uint8_t* sub = nullptr;
            size_t slen = 0;
            if (!pb_read_len_delim(data, len, pos, sub, slen)) return false;
            size_t sp = 0;
            while (sp < slen) {
                uint64_t st = 0;
                if (!pb_read_varint(sub, slen, sp, st)) return false;
                uint32_t sf = static_cast<uint32_t>(st >> 3);
                uint32_t sw = static_cast<uint32_t>(st & 7u);
                if (sf == 1 && sw == 0) {
                    uint64_t pv = 0;
                    if (!pb_read_varint(sub, slen, sp, pv)) return false;
                    protocol_out = static_cast<uint32_t>(pv);
                } else if (sf == 2 && sw == 2) {
                    const uint8_t* vp = nullptr;
                    size_t vl = 0;
                    if (!pb_read_len_delim(sub, slen, sp, vp, vl)) return false;
                    version_out.assign(reinterpret_cast<const char*>(vp), vl);
                } else if (!pb_skip_field(sub, slen, sp, sw)) {
                    return false;
                }
            }
            return true;
        }
        if (!pb_skip_field(data, len, pos, wt)) return false;
    }
    return false;
}

bool DecodeStreamOpened(const uint8_t* data, size_t len, uint32_t want_req_id,
                        uint32_t& code_out, uint32_t& channel_out, std::string& message_out)
{
    code_out = 0;
    channel_out = 0;
    message_out.clear();
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!pb_read_varint(data, len, pos, tag)) return false;
        uint32_t field = static_cast<uint32_t>(tag >> 3);
        uint32_t wt = static_cast<uint32_t>(tag & 7u);
        if (field == 2 && wt == 2) { // ServerMessage.response = 2
            const uint8_t* sub = nullptr;
            size_t slen = 0;
            if (!pb_read_len_delim(data, len, pos, sub, slen)) return false;
            uint32_t rid = 0;
            uint32_t code = 0;
            uint32_t ch = 0;
            std::string msg;
            size_t sp = 0;
            while (sp < slen) {
                uint64_t st = 0;
                if (!pb_read_varint(sub, slen, sp, st)) return false;
                uint32_t sf = static_cast<uint32_t>(st >> 3);
                uint32_t sw = static_cast<uint32_t>(st & 7u);
                if (sf == 1 && sw == 0) {
                    uint64_t v = 0;
                    if (!pb_read_varint(sub, slen, sp, v)) return false;
                    rid = static_cast<uint32_t>(v);
                } else if (sf == 2 && sw == 0) {
                    uint64_t v = 0;
                    if (!pb_read_varint(sub, slen, sp, v)) return false;
                    code = static_cast<uint32_t>(v);
                } else if (sf == 3 && sw == 2) {
                    const uint8_t* mp = nullptr;
                    size_t ml = 0;
                    if (!pb_read_len_delim(sub, slen, sp, mp, ml)) return false;
                    msg.assign(reinterpret_cast<const char*>(mp), ml);
                } else if (sf == 20 && sw == 2) { // Response.stream_opened = 20
                    const uint8_t* op = nullptr;
                    size_t ol = 0;
                    if (!pb_read_len_delim(sub, slen, sp, op, ol)) return false;
                    size_t op_pos = 0;
                    while (op_pos < ol) {
                        uint64_t ot = 0;
                        if (!pb_read_varint(op, ol, op_pos, ot)) return false;
                        uint32_t of = static_cast<uint32_t>(ot >> 3);
                        uint32_t ow = static_cast<uint32_t>(ot & 7u);
                        if (of == 1 && ow == 0) {
                            uint64_t cv = 0;
                            if (!pb_read_varint(op, ol, op_pos, cv)) return false;
                            ch = static_cast<uint32_t>(cv);
                        } else if (!pb_skip_field(op, ol, op_pos, ow)) {
                            return false;
                        }
                    }
                } else if (!pb_skip_field(sub, slen, sp, sw)) {
                    return false;
                }
            }
            if (rid == want_req_id) {
                code_out = code;
                channel_out = ch;
                message_out = std::move(msg);
                return true;
            }
        } else if (!pb_skip_field(data, len, pos, wt)) {
            return false;
        }
    }
    return false;
}

} // namespace tglink

bool ParseG3Endpoint(const std::string& text, std::string& host, uint16_t& port)
{
    if (text.empty()) return false;
    std::string h, p;
    if (text.front() == '[') {
        const size_t close = text.find(']');
        if (close == std::string::npos || close + 1 >= text.size() || text[close + 1] != ':') return false;
        h = text.substr(1, close - 1);
        p = text.substr(close + 2);
    } else {
        const size_t colon = text.rfind(':');
        if (colon == std::string::npos || colon == 0) return false;
        h = text.substr(0, colon);
        p = text.substr(colon + 1);
    }
    if (h.empty() || p.empty() || p.size() > 5) return false;
    for (char c : p) {
        if (c < '0' || c > '9') return false;
    }
    long v = std::strtol(p.c_str(), nullptr, 10);
    if (v < 1 || v > 65535) return false;
    for (char c : h) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') return false;
    }
    host = h;
    port = static_cast<uint16_t>(v);
    return true;
}

std::string FormatG3Endpoint(const std::string& host, uint16_t port)
{
    if (host.find(':') != std::string::npos)
        return "[" + host + "]:" + std::to_string(port);
    return host + ":" + std::to_string(port);
}

bool ParseG3Target(const std::string& text, G3BridgeMode& mode, std::string& host, uint16_t& port)
{
    std::string low = text;
    std::transform(low.begin(), low.end(), low.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (low == "usb" || low == "usb_bulk" || low == "usb_direct") {
        mode = G3BridgeMode::UsbDirect;
        return true;
    }
    if (ParseG3Endpoint(text, host, port)) {
        mode = G3BridgeMode::Tcp;
        return true;
    }
    return false;
}

struct G3BridgeForwarder::Impl {
    struct Frame {
        std::vector<uint8_t> bytes;
    };

    mutable std::mutex mu;
    std::condition_variable cv;
    std::thread worker;
    bool started = false;
    bool stop = false;
    bool enabled = false;
    bool drop_conn = false;
    bool inflight = false;
    G3BridgeMode mode = G3BridgeMode::UsbDirect;
    std::string host = "127.0.0.1";
    uint16_t port = 47800;
    std::string endpoint = "usb:2ca3:0020";
    std::deque<std::shared_ptr<Frame>> queue;
    size_t queued_bytes = 0;
    uint64_t frames_queued = 0;
    uint64_t frames_sent = 0;
    uint64_t bytes_sent = 0;
    uint64_t connects = 0;
    uint64_t disconnects = 0;
    uint64_t dropped = 0;
    bool connected = false;
    std::string last_error;

    static uint64_t now_ms()
    {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    void requeue_locked(std::shared_ptr<Frame>& cur)
    {
        if (!cur) return;
        if (queue.size() < kMaxQueuedFrames && queued_bytes + cur->bytes.size() <= kMaxQueuedBytes) {
            queue.push_front(cur);
            queued_bytes += cur->bytes.size();
        } else {
            dropped++;
        }
        cur.reset();
        inflight = false;
        cv.notify_all();
    }

    void run()
    {
        sock_t sock = kInvalidSock;
        UsbSession usb;
        std::shared_ptr<Frame> cur;
        size_t off = 0;
        uint64_t next_connect_ms = 0;

        auto close_all_transports = [&](bool send_usb_close) {
            if (sock != kInvalidSock) {
                close_sock(sock);
                sock = kInvalidSock;
            }
            if (usb.dev) usb.close(send_usb_close);
        };

        for (;;) {
            bool need_connect = false;
            bool check_idle = false;
            G3BridgeMode active_mode = G3BridgeMode::UsbDirect;
            {
                std::unique_lock<std::mutex> lk(mu);
                if (stop) {
                    cur.reset();
                    inflight = false;
                    break;
                }
                if (drop_conn) {
                    drop_conn = false;
                    if (sock != kInvalidSock || usb.dev) {
                        lk.unlock();
                        close_all_transports(true);
                        lk.lock();
                        if (connected) disconnects++;
                        connected = false;
                        off = 0;
                        requeue_locked(cur);
                        next_connect_ms = now_ms() + 100;
                    }
                }
                if (!enabled) {
                    if (sock != kInvalidSock || usb.dev) {
                        lk.unlock();
                        close_all_transports(true);
                        lk.lock();
                        if (connected) disconnects++;
                        connected = false;
                    }
                    off = 0;
                    if (cur) {
                        cur.reset();
                        inflight = false;
                        cv.notify_all();
                    }
                    cv.wait(lk, [&] { return stop || enabled; });
                    continue;
                }
                active_mode = mode;
                const bool is_open = (active_mode == G3BridgeMode::Tcp) ? (sock != kInvalidSock) : usb.is_open();
                if (!is_open) {
                    const uint64_t now = now_ms();
                    if (now < next_connect_ms) {
                        cv.wait_for(lk, std::chrono::milliseconds(std::min<uint64_t>(next_connect_ms - now, 100)));
                        continue;
                    }
                    need_connect = true;
                } else if (!cur) {
                    if (!queue.empty()) {
                        cur = std::move(queue.front());
                        queue.pop_front();
                        queued_bytes -= cur->bytes.size();
                        off = 0;
                        inflight = true;
                    } else {
                        check_idle = true;
                    }
                }
                if (!need_connect && !check_idle && !cur) continue;
            }

            if (need_connect) {
                if (active_mode == G3BridgeMode::UsbDirect) {
                    std::string err;
                    bool ok = usb.try_open_and_handshake(err);
                    std::lock_guard<std::mutex> lk(mu);
                    if (stop) {
                        usb.close(true);
                        break;
                    }
                    if (!ok) {
                        connected = false;
                        last_error = err;
                        next_connect_ms = now_ms() + kUsbReconnectDelayMs;
                    } else {
                        connected = true;
                        connects++;
                        last_error.clear();
                    }
                    continue;
                } else {
                    std::string h;
                    uint16_t p = 0;
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        h = host;
                        p = port;
                    }
                    std::string err;
                    sock_t s = connect_nonblock(h, p, 400, err);
                    std::lock_guard<std::mutex> lk(mu);
                    if (stop) {
                        if (s != kInvalidSock) close_sock(s);
                        break;
                    }
                    if (s == kInvalidSock) {
                        connected = false;
                        last_error = err;
                        next_connect_ms = now_ms() + kTcpReconnectDelayMs;
                    } else {
                        sock = s;
                        connected = true;
                        connects++;
                        last_error.clear();
                    }
                    continue;
                }
            }

            if (check_idle) {
                std::unique_lock<std::mutex> lk(mu);
                if (queue.empty() && !cur && enabled && !stop && !drop_conn) {
                    cv.wait_for(lk, std::chrono::milliseconds(80));
                }
                const bool still_idle = queue.empty() && !cur && enabled && !stop && !drop_conn;
                lk.unlock();
                if (still_idle && active_mode == G3BridgeMode::Tcp && sock != kInvalidSock && peer_closed(sock)) {
                    close_sock(sock);
                    sock = kInvalidSock;
                    std::lock_guard<std::mutex> lk2(mu);
                    if (connected) disconnects++;
                    connected = false;
                    last_error = "peer disconnected";
                    requeue_locked(cur);
                    off = 0;
                    next_connect_ms = now_ms() + kTcpReconnectDelayMs;
                }
                continue;
            }

            if (cur) {
                bool ok = true;
                std::string err;
                const std::vector<uint8_t>& data = cur->bytes;
                if (active_mode == G3BridgeMode::UsbDirect) {
                    size_t pos = 0;
                    while (pos < data.size()) {
                        {
                            std::lock_guard<std::mutex> lk(mu);
                            if (stop || !enabled || drop_conn) { ok = false; err = "stopped"; break; }
                        }
                        const size_t chunk = std::min<size_t>(data.size() - pos, tglink::kMaxStreamChunk);
                        if (!usb.send_frame_bytes(usb.stream_ch, data.data() + pos, chunk, 150, err)) {
                            ok = false;
                            break;
                        }
                        pos += chunk;
                    }
                } else {
                    while (off < data.size()) {
                        {
                            std::lock_guard<std::mutex> lk(mu);
                            if (stop || !enabled || drop_conn) { ok = false; err = "stopped"; break; }
                        }
                        int w = send(sock, reinterpret_cast<const char*>(data.data() + off),
                                     static_cast<int>(data.size() - off), 0);
                        if (w > 0) {
                            off += static_cast<size_t>(w);
                            continue;
                        }
                        int e = last_sock_err();
                        if (err_intr(e)) continue;
                        if (err_would_block(e)) {
                            if (!wait_writable(sock, 50)) {
                                int pe = last_sock_err();
                                if (pe == 0 || err_would_block(pe) || err_intr(pe)) continue;
                                ok = false;
                                err = "send poll failed";
                                break;
                            }
                            continue;
                        }
                        ok = false;
                        err = "send failed (err=" + std::to_string(e) + ")";
                        break;
                    }
                }
                if (ok) {
                    std::lock_guard<std::mutex> lk(mu);
                    frames_sent++;
                    bytes_sent += data.size();
                    cur.reset();
                    inflight = false;
                    off = 0;
                    cv.notify_all();
                } else {
                    bool need_close = false;
                    {
                        std::lock_guard<std::mutex> lk(mu);
                        if (stop || !enabled || drop_conn) {
                            if (!enabled) {
                                cur.reset();
                                inflight = false;
                                cv.notify_all();
                            }
                            continue;
                        }
                        need_close = true;
                    }
                    if (need_close) close_all_transports(false);
                    std::lock_guard<std::mutex> lk(mu);
                    if (connected) disconnects++;
                    connected = false;
                    last_error = err;
                    requeue_locked(cur);
                    off = 0;
                    next_connect_ms = now_ms() + (active_mode == G3BridgeMode::UsbDirect
                                                  ? kUsbReconnectDelayMs : kTcpReconnectDelayMs);
                }
            }
        }
        close_all_transports(true);
        std::lock_guard<std::mutex> lk(mu);
        connected = false;
    }
};

G3BridgeForwarder::G3BridgeForwarder() : impl_(std::make_unique<Impl>()) {}

G3BridgeForwarder::~G3BridgeForwarder() { stop(); }

void G3BridgeForwarder::start()
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->started) return;
    impl_->stop = false;
    impl_->started = true;
    impl_->worker = std::thread([this] { impl_->run(); });
}

void G3BridgeForwarder::stop()
{
    std::thread th;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->stop = true;
        impl_->cv.notify_all();
        if (impl_->started) {
            th = std::move(impl_->worker);
            impl_->started = false;
        }
    }
    if (th.joinable()) th.join();
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->inflight = false;
    impl_->connected = false;
}

void G3BridgeForwarder::set_mode(G3BridgeMode mode)
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->mode == mode) return;
    impl_->mode = mode;
    impl_->endpoint = (mode == G3BridgeMode::UsbDirect)
        ? std::string("usb:2ca3:0020")
        : FormatG3Endpoint(impl_->host, impl_->port);
    impl_->drop_conn = true;
    impl_->last_error.clear();
    impl_->cv.notify_all();
}

G3BridgeMode G3BridgeForwarder::mode() const
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->mode;
}

void G3BridgeForwarder::set_endpoint(const std::string& host, uint16_t port)
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    const std::string nh = host.empty() ? "127.0.0.1" : host;
    const uint16_t np = port ? port : 47800;
    if (impl_->host == nh && impl_->port == np) return;
    impl_->host = nh;
    impl_->port = np;
    if (impl_->mode == G3BridgeMode::Tcp) {
        impl_->endpoint = FormatG3Endpoint(impl_->host, impl_->port);
        impl_->drop_conn = true;
        impl_->last_error.clear();
    }
    impl_->cv.notify_all();
}

void G3BridgeForwarder::set_enabled(bool enabled)
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->enabled == enabled) return;
    impl_->enabled = enabled;
    if (!enabled) {
        impl_->dropped += impl_->queue.size();
        impl_->queue.clear();
        impl_->queued_bytes = 0;
        impl_->inflight = false;
        impl_->drop_conn = true;
    }
    impl_->cv.notify_all();
}

bool G3BridgeForwarder::enabled() const
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->enabled;
}

void G3BridgeForwarder::send_frame(const uint8_t* payload, size_t len, uint32_t ts_ms)
{
    if (!payload) return;
    size_t n = len & ~static_cast<size_t>(255);
    if (n == 0 || n > kMaxFramePayload) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->enabled) return;
    if (impl_->queue.size() >= kMaxQueuedFrames || impl_->queued_bytes + kFrameHeader + n > kMaxQueuedBytes) {
        impl_->dropped++;
        return;
    }
    auto frame = std::make_shared<Impl::Frame>();
    frame->bytes.resize(kFrameHeader + n);
    frame->bytes[0] = static_cast<uint8_t>((n >> 24) & 0xFFu);
    frame->bytes[1] = static_cast<uint8_t>((n >> 16) & 0xFFu);
    frame->bytes[2] = static_cast<uint8_t>((n >> 8) & 0xFFu);
    frame->bytes[3] = static_cast<uint8_t>(n & 0xFFu);
    frame->bytes[4] = static_cast<uint8_t>((ts_ms >> 24) & 0xFFu);
    frame->bytes[5] = static_cast<uint8_t>((ts_ms >> 16) & 0xFFu);
    frame->bytes[6] = static_cast<uint8_t>((ts_ms >> 8) & 0xFFu);
    frame->bytes[7] = static_cast<uint8_t>(ts_ms & 0xFFu);
    std::memcpy(frame->bytes.data() + kFrameHeader, payload, n);
    impl_->queued_bytes += frame->bytes.size();
    impl_->queue.push_back(std::move(frame));
    impl_->frames_queued++;
    impl_->cv.notify_all();
}

void G3BridgeForwarder::clear_queue()
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->dropped += impl_->queue.size();
    impl_->queue.clear();
    impl_->queued_bytes = 0;
    impl_->cv.notify_all();
}

bool G3BridgeForwarder::flush(int timeout_ms)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
    std::unique_lock<std::mutex> lk(impl_->mu);
    if (!impl_->enabled) return true;
    return impl_->cv.wait_until(lk, deadline, [&] {
        return (!impl_->enabled) || (impl_->queue.empty() && !impl_->inflight);
    });
}

G3BridgeForwarder::Stats G3BridgeForwarder::stats() const
{
    std::lock_guard<std::mutex> lk(impl_->mu);
    Stats s;
    s.enabled = impl_->enabled;
    s.connected = impl_->connected;
    s.mode = impl_->mode;
    s.endpoint = impl_->endpoint;
    s.frames_queued = impl_->frames_queued;
    s.frames_sent = impl_->frames_sent;
    s.bytes_sent = impl_->bytes_sent;
    s.connects = impl_->connects;
    s.disconnects = impl_->disconnects;
    s.dropped = impl_->dropped;
    s.queued = impl_->queue.size() + (impl_->inflight ? 1u : 0u);
    s.last_error = impl_->last_error;
    return s;
}

} // namespace falcon
