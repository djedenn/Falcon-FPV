#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

enum class G3BridgeMode : uint8_t {
    UsbDirect = 0, // Tinkerglass SDK 1.5.0 links-v1 USB control link (0x2CA3:0x0020, ff/54/01)
    Tcp = 1,       // TCP bridge (127.0.0.1:47800, host tests / optional adb forward)
};

// Parses "host:port" (port 1..65535). Returns false on malformed input.
bool ParseG3Endpoint(const std::string& text, std::string& host, uint16_t& port);
std::string FormatG3Endpoint(const std::string& host, uint16_t port);

// Parses "usb" / "usb_bulk" / "usb_direct" (UsbDirect) or "host:port" (Tcp).
bool ParseG3Target(const std::string& text, G3BridgeMode& mode, std::string& host, uint16_t& port);

// Tinkerglass SDK 1.5.0 links-v1 constants & testable wire helpers (Control Protocol v2).
namespace tglink {
constexpr uint16_t kUsbVid = 0x2CA3u;           // TG_USB_VID (11427)
constexpr uint16_t kUsbPid = 0x0020u;           // TG_USB_PID (32)
constexpr uint8_t  kUsbIfClass = 0xFFu;
constexpr uint8_t  kUsbIfSubClass = 0x54u;
constexpr uint8_t  kUsbIfProtocol = 0x01u;      // TG_USB_LINK_PROTOCOL (links-v1)
constexpr uint8_t  kFrameMagic = 0x54u;         // 'T'
constexpr uint8_t  kFrameVersion = 1u;
constexpr size_t   kFrameHeaderSize = 8u;
constexpr size_t   kMaxControlPayload = 16384u; // TG_LIMIT_LINK_PAYLOAD_MAX
constexpr size_t   kMaxStreamChunk = 65536u;    // TG_LIMIT_LINK_STREAM_CHUNK
constexpr uint32_t kProtocolV2 = 2u;            // tinkerglass.control.v1.PROTOCOL_V2
constexpr uint32_t kRolePcApp = 2u;             // ROLE_PC_APP

std::vector<uint8_t> WrapFrame(uint8_t channel, const uint8_t* payload, size_t len);
bool ParseFrame(const uint8_t* data, size_t len, uint8_t& channel,
                std::vector<uint8_t>& payload, size_t& consumed);

std::vector<uint8_t> EncodeHello(const std::string& client_name);
std::vector<uint8_t> EncodeStreamOpen(uint32_t req_id, const std::string& service);
std::vector<uint8_t> EncodeStreamClose(uint32_t req_id, uint32_t channel);
bool DecodeWelcome(const uint8_t* data, size_t len, uint32_t& protocol_out, std::string& version_out);
bool DecodeStreamOpened(const uint8_t* data, size_t len, uint32_t want_req_id,
                        uint32_t& code_out, uint32_t& channel_out, std::string& message_out);
} // namespace tglink

// Forwards received (or replayed) falcon-link SBI records to tinkerglass-mod-falcon using its
// exact 8-byte big-endian frame format:
//   u32 payload_len (multiple of 256, 1..65536), u32 timestamp_ms, payload[payload_len]
// Supports both direct Tinkerglass USB links-v1 (zero adb) and TCP mode.
// Enqueueing is non-blocking with a bounded queue and never stalls local video decode.
class G3BridgeForwarder {
public:
    struct Stats {
        bool enabled = false;
        bool connected = false;
        G3BridgeMode mode = G3BridgeMode::UsbDirect;
        std::string endpoint;
        uint64_t frames_queued = 0;
        uint64_t frames_sent = 0;
        uint64_t bytes_sent = 0;
        uint64_t connects = 0;
        uint64_t disconnects = 0;
        uint64_t dropped = 0;
        uint64_t queued = 0;
        std::string last_error;
    };

    G3BridgeForwarder();
    ~G3BridgeForwarder();
    G3BridgeForwarder(const G3BridgeForwarder&) = delete;
    G3BridgeForwarder& operator=(const G3BridgeForwarder&) = delete;

    void start();
    void stop();
    void set_mode(G3BridgeMode mode);
    G3BridgeMode mode() const;
    void set_endpoint(const std::string& host, uint16_t port);
    void set_enabled(bool enabled);
    bool enabled() const;
    // Non-blocking: trims to a multiple of 256 bytes, ignores <256, bounds the queue.
    void send_frame(const uint8_t* payload, size_t len, uint32_t ts_ms);
    void clear_queue();
    // Waits until every queued frame has been written (or dropped/timed out).
    bool flush(int timeout_ms);
    Stats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace falcon
