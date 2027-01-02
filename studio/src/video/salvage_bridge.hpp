#pragma once

#include "app_state.hpp"
#include "video/dvr_recorder.hpp"
#include "video/video_decoder.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

extern "C" {
#include <salvage/depay.h>
#include <salvage/salvage.h>
#include "retarget.h"
#include "bits.h"
}

namespace falcon {

class SalvageBridge {
public:
    SalvageBridge(AppState& state, VideoDecoder& decoder, DvrRecorder& dvr);
    ~SalvageBridge();

    // Feed a recovered (or truncated) Annex-B slice buffer from falcon-link.
    // lost_blocks_before > 0 signals packet loss prior to this slice so libsalvage
    // synthesizes missing first slices when slice 0 of a frame was lost.
    void feed_slice(const uint8_t* annexb, size_t len, bool is_idr,
                    bool fec_recovered, uint32_t lost_blocks_before,
                    bool truncated_tail = false);

    void flush();

private:
    static void on_au_cb(const SalvageAu* au, void* ctx);
    static void on_pic_cb(const uint8_t* annexb, size_t len, bool repaired, void* ctx);

    void send_nal_rtp(const uint8_t* nal, size_t nal_len, bool fec_recovered,
                      bool marker, bool truncated_tail);
    void emit_rtp_packet(const uint8_t* payload, size_t payload_len,
                         bool marker, bool recovered);

    AppState& state_;
    VideoDecoder& decoder_;
    DvrRecorder& dvr_;

    std::mutex mu_;
    SalvageDepay* depay_ = nullptr;
    SalvageStage* salvage_ = nullptr;

    uint16_t rtp_seq_ = 1;
    uint32_t rtp_ts_ = 90000;
    bool au_has_vcl_ = false;
    bool have_current_poc_ = false;
    uint32_t current_poc_lsb_ = 0;
    SalvageSps sps_{};
    SalvagePps pps_{};
    std::vector<uint8_t> rbsp_scratch_;
    std::vector<uint8_t> rtp_buf_;
};

} // namespace falcon
