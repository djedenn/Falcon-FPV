#include "video/salvage_bridge.hpp"

#include <algorithm>
#include <cstring>

namespace falcon {

namespace {

constexpr size_t kRtpHdrSize = 12;
constexpr size_t kMaxRtpPayload = 1380;

int find_sc(const uint8_t* buf, size_t len, size_t pos, size_t& sc_len)
{
    for (size_t i = pos; i + 3 < len; ++i) {
        if (buf[i] == 0x00 && buf[i + 1] == 0x00) {
            if (buf[i + 2] == 0x01) {
                sc_len = 3;
                return static_cast<int>(i);
            }
            if (i + 4 <= len && buf[i + 2] == 0x00 && buf[i + 3] == 0x01) {
                sc_len = 4;
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

} // namespace

SalvageBridge::SalvageBridge(AppState& state, VideoDecoder& decoder, DvrRecorder& dvr)
    : state_(state)
    , decoder_(decoder)
    , dvr_(dvr)
{
    rtp_buf_.resize(kRtpHdrSize + kMaxRtpPayload + 16);

    depay_ = salvage_depay_new(SALVAGE_H265, 0, &SalvageBridge::on_au_cb, this);
    SalvagePolicy policy{};
    policy.truncated = SALVAGE_TRUNCATED_FORWARD;
    policy.synthesise_first_slice = true;
    salvage_ = salvage_new(SALVAGE_H265, policy, 0, &SalvageBridge::on_pic_cb, this);
}

SalvageBridge::~SalvageBridge()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (depay_) {
        salvage_depay_free(depay_);
        depay_ = nullptr;
    }
    if (salvage_) {
        salvage_free(salvage_);
        salvage_ = nullptr;
    }
}

void SalvageBridge::on_au_cb(const SalvageAu* au, void* ctx)
{
    auto* self = static_cast<SalvageBridge*>(ctx);
    if (self && self->salvage_ && au) {
        salvage_input(self->salvage_, au);
    }
}

void SalvageBridge::on_pic_cb(const uint8_t* annexb, size_t len, bool /*repaired*/, void* ctx)
{
    auto* self = static_cast<SalvageBridge*>(ctx);
    if (!self || !annexb || len == 0) return;

    if (self->decoder_.is_async()) {
        self->decoder_.enqueue_au(annexb, len);
    } else {
        self->decoder_.decode_au(annexb, len);
    }
    self->dvr_.write_au(annexb, len);

    if (self->salvage_) {
        SalvageStats st{};
        salvage_stats(self->salvage_, &st);
        std::lock_guard<std::mutex> mlk(self->state_.metrics_mu);
        self->state_.hud.salvage_pics_in = st.pictures_in;
        self->state_.hud.salvage_pics_out = st.pictures_out;
        self->state_.hud.salvage_pics_damaged = st.pictures_damaged;
        self->state_.hud.salvage_first_slice_synth = st.first_slice_synthesised;
        self->state_.hud.salvage_truncated_fwd = st.truncated_forwarded;
    }
}

void SalvageBridge::emit_rtp_packet(const uint8_t* payload, size_t payload_len,
                                    bool marker, bool recovered)
{
    if (!depay_ || !payload || payload_len == 0) return;

    const size_t total = kRtpHdrSize + payload_len;
    if (rtp_buf_.size() < total) {
        rtp_buf_.resize(total);
    }
    uint8_t* p = rtp_buf_.data();
    p[0] = 0x80; // V=2
    p[1] = static_cast<uint8_t>((marker ? 0x80u : 0x00u) | 96u);
    p[2] = static_cast<uint8_t>((rtp_seq_ >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(rtp_seq_ & 0xFFu);
    p[4] = static_cast<uint8_t>((rtp_ts_ >> 24) & 0xFFu);
    p[5] = static_cast<uint8_t>((rtp_ts_ >> 16) & 0xFFu);
    p[6] = static_cast<uint8_t>((rtp_ts_ >> 8) & 0xFFu);
    p[7] = static_cast<uint8_t>(rtp_ts_ & 0xFFu);
    p[8]  = 0xFA; p[9]  = 0x1C; p[10] = 0x00; p[11] = 0x02;

    std::memcpy(p + kRtpHdrSize, payload, payload_len);
    rtp_seq_++;
    salvage_depay_input(depay_, p, total, recovered);
}

void SalvageBridge::send_nal_rtp(const uint8_t* nal, size_t nal_len, bool fec_recovered,
                                 bool marker, bool truncated_tail)
{
    if (!nal || nal_len < 2) return;

    if (nal_len <= kMaxRtpPayload && !truncated_tail) {
        emit_rtp_packet(nal, nal_len, marker, fec_recovered);
        return;
    }

    // RFC 7798 Fragmentation Unit (type 49)
    const uint8_t nal_type = static_cast<uint8_t>((nal[0] >> 1) & 0x3Fu);
    const uint8_t ph0 = static_cast<uint8_t>((nal[0] & 0x81u) | (49u << 1));
    const uint8_t ph1 = nal[1];

    const size_t hdr_sz = 3; // 2B PayloadHdr + 1B FU header
    const size_t max_frag = kMaxRtpPayload - hdr_sz;
    const uint8_t* body = nal + 2;
    size_t rem = nal_len - 2;
    if (rem == 0) {
        emit_rtp_packet(nal, nal_len, marker, fec_recovered);
        return;
    }

    std::vector<uint8_t> pkt(hdr_sz + max_frag);
    size_t off = 0;
    bool first = true;
    while (off < rem) {
        size_t chunk = std::min(rem - off, max_frag);
        bool last = (off + chunk == rem);
        pkt[0] = ph0;
        pkt[1] = ph1;
        pkt[2] = static_cast<uint8_t>((first ? 0x80u : 0x00u) |
                                      ((last && !truncated_tail) ? 0x40u : 0x00u) |
                                      nal_type);
        std::memcpy(pkt.data() + hdr_sz, body + off, chunk);
        emit_rtp_packet(pkt.data(), hdr_sz + chunk, last && marker, fec_recovered);
        first = false;
        off += chunk;
    }
    if (truncated_tail) {
        // Advance seq to signal trailing fragment loss to SalvageDepay
        rtp_seq_++;
    }
}

void SalvageBridge::feed_slice(const uint8_t* annexb, size_t len, bool /*is_idr*/,
                               bool fec_recovered, uint32_t lost_blocks_before,
                               bool truncated_tail)
{
    if (!annexb || len == 0) return;
    std::lock_guard<std::mutex> lk(mu_);

    // Walk Annex-B NALs in this slice buffer
    struct NalSpan { size_t off; size_t len; uint8_t type; bool first_slice; };
    std::vector<NalSpan> nals;

    size_t sc_len = 0;
    int pos = find_sc(annexb, len, 0, sc_len);
    if (pos < 0) {
        // No start code (raw NAL?) — ignore safely
        return;
    }
    while (pos >= 0) {
        const size_t nal_start = static_cast<size_t>(pos) + sc_len;
        size_t next_sc = 0;
        int next = find_sc(annexb, len, nal_start, next_sc);
        const size_t nal_end = (next >= 0) ? static_cast<size_t>(next) : len;
        if (nal_end > nal_start + 1) {
            const uint8_t ntype = static_cast<uint8_t>((annexb[nal_start] >> 1) & 0x3Fu);
            const bool is_vcl = (ntype <= 31);
            const bool first_sl = is_vcl && (nal_end > nal_start + 2) &&
                                  ((annexb[nal_start + 2] & 0x80u) != 0);
            nals.push_back({nal_start, nal_end - nal_start, ntype, first_sl});
        }
        if (next < 0) break;
        pos = next;
        sc_len = next_sc;
    }

    if (nals.empty()) return;

    // Detect if this slice begins a brand-new picture (handles missing slice 0 via POC change!)
    if (rbsp_scratch_.size() < 512) rbsp_scratch_.resize(512);
    bool starts_new_pic = false;
    bool next_have_poc = false;
    uint32_t next_poc_lsb = 0;

    for (const auto& n : nals) {
        const size_t probe_len = std::min<size_t>(n.len, 256);
        const size_t rbsp_len = rbsp_unescape(annexb + n.off, probe_len,
                                              rbsp_scratch_.data(), rbsp_scratch_.size());
        if (n.type == 33 && rbsp_len > 0) {
            salvage_sps_h265(rbsp_scratch_.data(), rbsp_len, &sps_);
        } else if (n.type == 34 && rbsp_len > 0) {
            salvage_pps_h265(rbsp_scratch_.data(), rbsp_len, &pps_);
        }
        if (n.type >= 32 && n.type <= 34) {
            if (au_has_vcl_) {
                starts_new_pic = true;
            }
        } else if (n.type <= 31) {
            SalvageSliceHeader sh{};
            bool got_sh = (rbsp_len > 0) && salvage_slice_h265(
                rbsp_scratch_.data(), rbsp_len, &sps_, &pps_, &sh);
            if (got_sh) {
                next_have_poc = true;
                next_poc_lsb = sh.has_poc ? sh.poc_lsb : 0;
            }
            if (au_has_vcl_) {
                if (n.first_slice) {
                    starts_new_pic = true;
                } else if (got_sh && have_current_poc_ && next_poc_lsb != current_poc_lsb_) {
                    starts_new_pic = true;
                }
            }
            break;
        }
    }

    if (starts_new_pic) {
        rtp_ts_ += 1500; // 60 fps @ 90kHz -> flushes previous AU inside SalvageDepay
        au_has_vcl_ = false;
        have_current_poc_ = false;
    }

    if (next_have_poc) {
        have_current_poc_ = true;
        current_poc_lsb_ = next_poc_lsb;
    }

    if (lost_blocks_before > 0) {
        rtp_seq_ = static_cast<uint16_t>(rtp_seq_ + lost_blocks_before);
    }

    for (size_t i = 0; i < nals.size(); ++i) {
        const auto& n = nals[i];
        if (n.type <= 31) {
            au_has_vcl_ = true;
        }
        const bool is_last = (i + 1 == nals.size());
        send_nal_rtp(annexb + n.off, n.len, fec_recovered, false, is_last && truncated_tail);
    }
}

void SalvageBridge::flush()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (depay_) {
        salvage_depay_flush(depay_);
    }
    au_has_vcl_ = false;
}

} // namespace falcon
