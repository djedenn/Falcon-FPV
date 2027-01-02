#include "video/rx_pipeline.hpp"
#include "video/g3_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace falcon {

RxPipeline::RxPipeline(AppState& state, SalvageBridge& bridge)
    : state_(state)
    , bridge_(bridge)
{
    reset();
}

RxPipeline::~RxPipeline()
{
    if (flc_) {
        falcon_flc_writer_close(flc_);
        flc_ = nullptr;
    }
}

bool RxPipeline::start_capture(const std::string& path)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (flc_) {
        falcon_flc_writer_close(flc_);
        flc_ = nullptr;
    }
    flc_ = falcon_flc_writer_open(path.c_str());
    flc_records_ = 0;
    capture_start_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return flc_ != nullptr;
}

uint64_t RxPipeline::stop_capture()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (flc_) {
        falcon_flc_writer_close(flc_);
        flc_ = nullptr;
    }
    return flc_records_;
}

uint64_t RxPipeline::capture_records()
{
    std::lock_guard<std::mutex> lk(mu_);
    return flc_records_;
}

void RxPipeline::feed_raw_payload(const uint8_t* payload, size_t len,
                                  float rssi_dbm, float snr_db)
{
    feed_packet(payload, len, false, rssi_dbm, snr_db);
}

void RxPipeline::feed_replay_record(const uint8_t* payload, size_t len, uint32_t ts_ms)
{
    if (g3_bridge_ && payload && len) {
        g3_bridge_->send_frame(payload, len, ts_ms);
    }
    feed_packet_impl(payload, len, false, -55.0f, 22.0f, false);
}

void RxPipeline::reset()
{
    std::lock_guard<std::mutex> lk(mu_);
    falcon_rx_init(&video_rx_ctx_, &RxPipeline::on_block_cb, this);
    falcon_rx_init(&telem_rx_ctx_, &RxPipeline::on_block_cb, this);
    falcon_rx_init(&msp_rx_ctx_, &RxPipeline::on_block_cb, this);
    in_slice_ = false;
    slice_idr_ = false;
    last_video_block_id_ = 0;
    have_video_block_ = false;
    pending_lost_blocks_ = 0;
    prev_fec_recovered_blocks_ = 0;
    slice_buf_.clear();
    rate_window_start_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    forward_start_ns_ = rate_window_start_ns_;
    rate_window_bytes_ = 0;
    have_rf_sample_ = false;
}

void RxPipeline::set_sim_drop_pct(float pct)
{
    std::lock_guard<std::mutex> lk(mu_);
    sim_drop_pct_ = std::clamp(pct, 0.0f, 95.0f);
}

void RxPipeline::flush()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (in_slice_ && !slice_buf_.empty()) {
        bridge_.feed_slice(slice_buf_.data(), slice_buf_.size(), slice_idr_, false,
                           pending_lost_blocks_, true);
        slice_buf_.clear();
        in_slice_ = false;
        pending_lost_blocks_ = 0;
    }
    bridge_.flush();
}

void RxPipeline::on_sbi_subblock_cb(const falcon_sbi_hdr_t* hdr, const uint8_t* payload, void* user)
{
    auto* self = static_cast<RxPipeline*>(user);
    if (!self || !hdr || !payload) return;
    if (hdr->stream_id == FALCON_STREAM_TELEMETRY || (hdr->ver_flags & FALCON_FLAG_TELEMETRY)) {
        falcon_rx_feed_subblock(&self->telem_rx_ctx_, hdr, payload);
    } else if (hdr->stream_id == FALCON_STREAM_MSP) {
        falcon_rx_feed_subblock(&self->msp_rx_ctx_, hdr, payload);
    } else {
        falcon_rx_feed_subblock(&self->video_rx_ctx_, hdr, payload);
    }
}

void RxPipeline::on_block_cb(uint32_t block_id, uint8_t stream_id, uint8_t flags,
                             const uint8_t* data, size_t len, void* user)
{
    auto* self = static_cast<RxPipeline*>(user);
    if (self) {
        self->handle_block(block_id, stream_id, flags, data, len);
    }
}

void RxPipeline::handle_block(uint32_t block_id, uint8_t stream_id, uint8_t flags,
                              const uint8_t* data, size_t len)
{
    if (!data || len == 0) return;

    if (stream_id == FALCON_STREAM_TELEMETRY || (flags & FALCON_FLAG_TELEMETRY)) {
        falcon_telemetry_t t{};
        if (falcon_telemetry_decode(data, len, &t) == 0) {
            std::lock_guard<std::mutex> mlk(state_.metrics_mu);
            state_.air_telem.valid = true;
            state_.air_telem.rx_count++;
            state_.air_telem.power_mode = t.power_mode;
            state_.air_telem.rf_state = t.rf_state;
            state_.air_telem.vbat_dv = t.vbat_dv;
            state_.air_telem.tx_power = t.tx_power;
            state_.air_telem.mcs = t.mcs;
            state_.air_telem.bw_mhz = t.bw_mhz;
            state_.air_telem.channel = t.channel;
            state_.air_telem.stbc = t.stbc;
            state_.air_telem.fec_k = t.fec_k;
            state_.air_telem.fec_n = t.fec_n;
            state_.air_telem.health_committed = t.health_committed;
            state_.air_telem.soc_temp_c = static_cast<float>(t.soc_temp_c_x10) * 0.1f;
            state_.air_telem.fps = static_cast<float>(t.fps_x10) * 0.1f;
            state_.air_telem.bitrate_kbps = t.bitrate_kbps;
            state_.air_telem.waybeam_drop_cnt = t.waybeam_drop_cnt;
            state_.air_telem.uptime_s = t.uptime_s;
            state_.air_telem.rollback_cnt = t.rollback_cnt;
        }
        return;
    }

    if (stream_id == FALCON_STREAM_MSP) {
        state_.osd.feed_displayport(data, len);
        std::lock_guard<std::mutex> mlk(state_.metrics_mu);
        state_.hud.msp_frames_rx++;
        return;
    }

    if (stream_id != FALCON_STREAM_VIDEO) {
        return;
    }

    const bool sof = (flags & FALCON_FLAG_SOF) != 0;
    const bool eof = (flags & FALCON_FLAG_EOF) != 0;
    const bool idr = (flags & FALCON_FLAG_IDR) != 0;
    const bool fec_rec = (video_rx_ctx_.blocks_fec_recovered > prev_fec_recovered_blocks_);
    prev_fec_recovered_blocks_ = video_rx_ctx_.blocks_fec_recovered;

    uint32_t lost_gap = 0;
    if (have_video_block_ && block_id > last_video_block_id_ + 1) {
        lost_gap = block_id - last_video_block_id_ - 1;
    }
    have_video_block_ = true;
    last_video_block_id_ = block_id;

    if (sof) {
        if (in_slice_ && !slice_buf_.empty()) {
            // Previous slice missed its EOF block — flush partial slice to libsalvage
            bridge_.feed_slice(slice_buf_.data(), slice_buf_.size(), slice_idr_, fec_rec,
                               pending_lost_blocks_, true);
            pending_lost_blocks_ = 0;
        }
        slice_buf_.clear();
        in_slice_ = true;
        slice_idr_ = idr;
        pending_lost_blocks_ += lost_gap;
    } else if (!in_slice_) {
        // Leading SOF block of this slice was lost; signal gap and wait for next SOF
        pending_lost_blocks_ += lost_gap + 1;
        return;
    } else if (lost_gap > 0) {
        // Middle block lost inside multi-block slice: flush partial head & drop tail
        if (!slice_buf_.empty()) {
            bridge_.feed_slice(slice_buf_.data(), slice_buf_.size(), slice_idr_, fec_rec,
                               pending_lost_blocks_, true);
            pending_lost_blocks_ = 0;
        }
        slice_buf_.clear();
        in_slice_ = false;
        pending_lost_blocks_ += lost_gap;
        return;
    }

    if (slice_buf_.size() + len <= (2u << 20)) {
        slice_buf_.insert(slice_buf_.end(), data, data + len);
    }

    if (eof) {
        if (!slice_buf_.empty()) {
            bridge_.feed_slice(slice_buf_.data(), slice_buf_.size(), slice_idr_, fec_rec,
                               pending_lost_blocks_, false);
            pending_lost_blocks_ = 0;
        }
        slice_buf_.clear();
        in_slice_ = false;
    }
}

void RxPipeline::feed_packet(const uint8_t* payload, size_t len, bool crc_err,
                             float rssi_dbm, float snr_db)
{
    feed_packet_impl(payload, len, crc_err, rssi_dbm, snr_db, true);
}

void RxPipeline::feed_packet_impl(const uint8_t* payload, size_t len, bool crc_err,
                                  float rssi_dbm, float snr_db, bool forward_live)
{
    if (!payload || len < FALCON_SUBBLOCK_SIZE) return;

    std::lock_guard<std::mutex> lk(mu_);

    if (forward_live && g3_bridge_) {
        const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const uint32_t ts_ms = forward_start_ns_ > 0 && now_ns >= forward_start_ns_
            ? static_cast<uint32_t>((now_ns - forward_start_ns_) / 1000000LL)
            : 0u;
        g3_bridge_->send_frame(payload, len, ts_ms);
    }

    if (sim_drop_pct_ > 0.0f) {
        sim_drop_rng_ ^= sim_drop_rng_ >> 12;
        sim_drop_rng_ ^= sim_drop_rng_ << 25;
        sim_drop_rng_ ^= sim_drop_rng_ >> 27;
        const float u = static_cast<float>((sim_drop_rng_ * 0x2545F4914F6CDD1DULL) >> 40) /
                        static_cast<float>(1ULL << 24);
        if (u * 100.0f < sim_drop_pct_) {
            return;
        }
    }

    const size_t total_sbs = len / FALCON_SUBBLOCK_SIZE;
    const uint64_t valid_before = video_rx_ctx_.subblocks_valid + telem_rx_ctx_.subblocks_valid;
    const size_t valid_in_pkt = falcon_sbi_parse_packet(payload, len, &RxPipeline::on_sbi_subblock_cb, this);
    const uint64_t total_valid_now = video_rx_ctx_.subblocks_valid + telem_rx_ctx_.subblocks_valid;
    const uint64_t new_valid = total_valid_now - valid_before;

    bool has_falcon_magic = (valid_in_pkt > 0);
    if (!has_falcon_magic) {
        for (size_t i = 0; i < total_sbs; ++i) {
            const uint8_t* sb = payload + i * FALCON_SUBBLOCK_SIZE;
            if (sb[0] == static_cast<uint8_t>((FALCON_MAGIC >> 8) & 0xFFu) &&
                sb[1] == static_cast<uint8_t>(FALCON_MAGIC & 0xFFu)) {
                has_falcon_magic = true;
                break;
            }
        }
    }
    if (!has_falcon_magic) {
        return; // Ignore ambient non-Falcon 802.11 traffic on the same channel
    }

    if (!have_rf_sample_) {
        rssi_ema_ = rssi_dbm;
        snr_ema_ = snr_db;
        have_rf_sample_ = true;
    } else {
        rssi_ema_ = rssi_ema_ * 0.85f + rssi_dbm * 0.15f;
        snr_ema_ = snr_ema_ * 0.85f + snr_db * 0.15f;
    }

    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (flc_) {
        const int64_t dt_ms = (now_ns - capture_start_ns_) / 1000000LL;
        const uint32_t ts_ms = dt_ms > 0 ? static_cast<uint32_t>(dt_ms) : 0u;
        if (falcon_flc_writer_append(flc_, payload, len, ts_ms) == 0) {
            flc_records_++;
        }
    }

    rate_window_bytes_ += valid_in_pkt * FALCON_PAYLOAD_SIZE;
    rate_window_pkts_++;
    const double dt = static_cast<double>(now_ns - rate_window_start_ns_) * 1e-9;

    std::lock_guard<std::mutex> mlk(state_.metrics_mu);
    auto& h = state_.hud;
    h.link_active = true;
    h.rf_locked = (video_rx_ctx_.blocks_completed > 0);
    h.rssi_dbm = rssi_ema_;
    h.snr_db = snr_ema_;
    h.rx_packets++;
    h.sbi_valid = total_valid_now;

    if (crc_err) {
        h.corrupted_pkts++;
        h.sbi_total_corrupted_pkt += total_sbs;
        h.sbi_salvaged_in_corrupted_pkt += new_valid;
    }
    if (h.sbi_total_corrupted_pkt > 0) {
        h.sbi_salvaged_pct = 100.0f * static_cast<float>(h.sbi_salvaged_in_corrupted_pkt) /
                             static_cast<float>(h.sbi_total_corrupted_pkt);
    }

    h.blocks_completed = video_rx_ctx_.blocks_completed;
    h.blocks_fec_recovered = video_rx_ctx_.blocks_fec_recovered;
    h.blocks_dropped = video_rx_ctx_.blocks_dropped;
    const uint64_t total_blocks = h.blocks_completed + h.blocks_dropped;
    if (total_blocks > 0) {
        h.fec_recovered_pct = 100.0f * static_cast<float>(h.blocks_fec_recovered) /
                              static_cast<float>(total_blocks);
        h.fec_lost_pct = 100.0f * static_cast<float>(h.blocks_dropped) /
                         static_cast<float>(total_blocks);
    }

    if (dt >= 0.5) {
        h.bitrate_kbps = static_cast<float>((static_cast<double>(rate_window_bytes_) * 8.0) /
                                            (dt * 1000.0));
        h.rx_pps = static_cast<float>(static_cast<double>(rate_window_pkts_) / dt);
        rate_window_bytes_ = 0;
        rate_window_pkts_ = 0;
        rate_window_start_ns_ = now_ns;
    }
}

} // namespace falcon
