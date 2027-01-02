#pragma once

#include "app_state.hpp"
#include "falcon_link.h"
#include "video/salvage_bridge.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

class G3BridgeForwarder;

class RxPipeline {
public:
    RxPipeline(AppState& state, SalvageBridge& bridge);
    ~RxPipeline();

    void reset();
    void flush();
    void set_sim_drop_pct(float pct);

    // Feed raw 802.11 payload (after 802.11 MAC header + FCS strip)
    void feed_packet(const uint8_t* payload, size_t len, bool crc_err,
                     float rssi_dbm, float snr_db);

    // SDR / .flc replay entry point: ingest raw payload bytes directly without
    // requiring a valid 802.11 FCS; relies on per-256B CRC16 + RS FEC salvage.
    void feed_raw_payload(const uint8_t* payload, size_t len,
                          float rssi_dbm = -55.0f, float snr_db = 22.0f);

    // Replay record with its capture timestamp: forwards it once to the Goggles 3 bridge
    // (when attached) using the original timestamp, then feeds the local pipeline.
    void feed_replay_record(const uint8_t* payload, size_t len, uint32_t ts_ms);

    // Optional Goggles 3 bridge forwarder (non-blocking; nullptr disables).
    void set_g3_bridge(G3BridgeForwarder* bridge) { g3_bridge_ = bridge; }

    // Golden RF capture (.flc) of raw received falcon-link SBI packets.
    bool start_capture(const std::string& path);
    uint64_t stop_capture();
    uint64_t capture_records();

private:
    static void on_sbi_subblock_cb(const falcon_sbi_hdr_t* hdr, const uint8_t* payload, void* user);
    static void on_block_cb(uint32_t block_id, uint8_t stream_id, uint8_t flags,
                            const uint8_t* data, size_t len, void* user);
    void handle_block(uint32_t block_id, uint8_t stream_id, uint8_t flags,
                      const uint8_t* data, size_t len);
    void feed_packet_impl(const uint8_t* payload, size_t len, bool crc_err,
                          float rssi_dbm, float snr_db, bool forward_live);

    G3BridgeForwarder* g3_bridge_ = nullptr;

    AppState& state_;
    SalvageBridge& bridge_;

    std::mutex mu_;
    falcon_rx_ctx_t video_rx_ctx_{};
    falcon_rx_ctx_t telem_rx_ctx_{};
    falcon_rx_ctx_t msp_rx_ctx_{};

    // Slice reassembly across block_id sequence
    bool in_slice_ = false;
    bool slice_idr_ = false;
    uint32_t last_video_block_id_ = 0;
    bool have_video_block_ = false;
    uint32_t pending_lost_blocks_ = 0;
    uint64_t prev_fec_recovered_blocks_ = 0;
    std::vector<uint8_t> slice_buf_;

    // Rolling bitrate / pps / RSSI / SNR
    int64_t rate_window_start_ns_ = 0;
    int64_t forward_start_ns_ = 0;
    uint64_t rate_window_bytes_ = 0;
    uint64_t rate_window_pkts_ = 0;
    float rssi_ema_ = -99.0f;
    float snr_ema_ = 0.0f;
    bool have_rf_sample_ = false;
    float sim_drop_pct_ = 0.0f;
    uint64_t sim_drop_rng_ = 0x9E3779B97F4A7C15ULL;

    falcon_flc_writer_t* flc_ = nullptr;
    uint64_t flc_records_ = 0;
    int64_t capture_start_ns_ = 0;
};

} // namespace falcon
