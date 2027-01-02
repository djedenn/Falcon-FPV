#include "video/dvr_recorder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

#include <chrono>
#include <cstring>
#include <vector>

namespace falcon {

namespace {

int find_start_code(const uint8_t* buf, size_t len, size_t pos, size_t& sc_len)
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

bool extract_hevc_param_sets(const uint8_t* annexb, size_t len,
                             std::vector<uint8_t>& out_extradata, bool& has_idr)
{
    out_extradata.clear();
    has_idr = false;
    bool has_vps = false, has_sps = false, has_pps = false;

    size_t pos = 0;
    size_t sc_len = 0;
    int first = find_start_code(annexb, len, pos, sc_len);
    while (first >= 0) {
        const size_t nal_start = static_cast<size_t>(first) + sc_len;
        size_t next_sc = 0;
        int next = find_start_code(annexb, len, nal_start, next_sc);
        const size_t nal_end = (next >= 0) ? static_cast<size_t>(next) : len;
        if (nal_end > nal_start) {
            const uint8_t ntype = (annexb[nal_start] >> 1) & 0x3Fu;
            if (ntype == 32 || ntype == 33 || ntype == 34) {
                if (ntype == 32) has_vps = true;
                if (ntype == 33) has_sps = true;
                if (ntype == 34) has_pps = true;
                const uint8_t sc[4] = {0x00, 0x00, 0x00, 0x01};
                out_extradata.insert(out_extradata.end(), sc, sc + 4);
                out_extradata.insert(out_extradata.end(), annexb + nal_start, annexb + nal_end);
            }
            if (ntype >= 16 && ntype <= 21) {
                has_idr = true;
            }
        }
        if (next < 0) break;
        pos = static_cast<size_t>(next);
        sc_len = next_sc;
        first = next;
    }
    return has_vps && has_sps && has_pps;
}

} // namespace

DvrRecorder::DvrRecorder(AppState& state)
    : state_(state)
{
}

DvrRecorder::~DvrRecorder()
{
    stop();
}

bool DvrRecorder::start(const std::string& path, const std::string& format)
{
    stop();
    std::lock_guard<std::mutex> lk(mu_);
    path_ = path;
    format_ = (format == "mp4") ? "mp4" : "ts";
    header_written_ = false;
    pts_ = 0;
    start_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    active_.store(true);
    state_.dvr_recording.store(true);
    {
        std::lock_guard<std::mutex> dlk(state_.dvr_mu);
        state_.dvr_path = path_;
        state_.dvr_format = format_;
        state_.dvr_bytes = 0;
        state_.dvr_seconds = 0.0;
    }
    state_.log.info("dvr", "Recording armed (" + format_ + "): " + path_);
    return true;
}

bool DvrRecorder::open_muxer_with_extradata(const uint8_t* annexb, size_t len)
{
    std::vector<uint8_t> extradata;
    bool has_idr = false;
    if (!extract_hevc_param_sets(annexb, len, extradata, has_idr) || !has_idr) {
        return false; // Wait for clean VPS+SPS+PPS+IDR
    }

    const char* fmt_name = (format_ == "mp4") ? "mp4" : "mpegts";
    if (avformat_alloc_output_context2(&fmt_, nullptr, fmt_name, path_.c_str()) < 0 || !fmt_) {
        state_.log.error("dvr", "avformat_alloc_output_context2 failed");
        return false;
    }

    stream_ = avformat_new_stream(fmt_, nullptr);
    if (!stream_) {
        avformat_free_context(fmt_);
        fmt_ = nullptr;
        return false;
    }

    stream_->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    stream_->codecpar->codec_id = AV_CODEC_ID_HEVC;
    stream_->codecpar->width = 1280;
    stream_->codecpar->height = 720;
    if (!extradata.empty()) {
        stream_->codecpar->extradata = static_cast<uint8_t*>(
            av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (stream_->codecpar->extradata) {
            std::memcpy(stream_->codecpar->extradata, extradata.data(), extradata.size());
            stream_->codecpar->extradata_size = static_cast<int>(extradata.size());
        }
    }
    stream_->time_base = AVRational{1, 90000};

    if (!(fmt_->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&fmt_->pb, path_.c_str(), AVIO_FLAG_WRITE) < 0) {
            state_.log.error("dvr", "Failed to open DVR file: " + path_);
            avformat_free_context(fmt_);
            fmt_ = nullptr;
            stream_ = nullptr;
            return false;
        }
    }

    AVDictionary* opts = nullptr;
    if (format_ == "mp4") {
        av_dict_set(&opts, "movflags", "frag_keyframe+empty_moov+default_base_moof", 0);
    }
    int rc = avformat_write_header(fmt_, &opts);
    av_dict_free(&opts);
    if (rc < 0) {
        state_.log.error("dvr", "avformat_write_header failed");
        if (fmt_->pb) avio_closep(&fmt_->pb);
        avformat_free_context(fmt_);
        fmt_ = nullptr;
        stream_ = nullptr;
        return false;
    }

    header_written_ = true;
    state_.log.info("dvr", "Muxer started writing: " + path_);
    return true;
}

void DvrRecorder::write_au(const uint8_t* annexb, size_t len)
{
    if (!active_.load() || !annexb || len == 0) return;
    std::lock_guard<std::mutex> lk(mu_);
    if (!active_.load()) return;

    if (!header_written_) {
        if (!open_muxer_with_extradata(annexb, len)) {
            return;
        }
    }

    AVPacket* pkt = av_packet_alloc();
    if (!pkt) return;
    if (av_new_packet(pkt, static_cast<int>(len)) == 0) {
        std::memcpy(pkt->data, annexb, len);
        pkt->stream_index = stream_->index;
        pkt->pts = pts_;
        pkt->dts = pts_;
        pkt->duration = 1500; // 60 fps @ 90kHz
        pts_ += 1500;
        av_packet_rescale_ts(pkt, AVRational{1, 90000}, stream_->time_base);
        av_interleaved_write_frame(fmt_, pkt);
    }
    av_packet_free(&pkt);

    const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t file_pos = (fmt_ && fmt_->pb) ? avio_tell(fmt_->pb) : 0;

    std::lock_guard<std::mutex> dlk(state_.dvr_mu);
    state_.dvr_bytes = (file_pos > 0) ? static_cast<uint64_t>(file_pos) : (state_.dvr_bytes + len);
    state_.dvr_seconds = static_cast<double>(now_ms - start_ms_) * 0.001;
}

void DvrRecorder::stop()
{
    std::lock_guard<std::mutex> lk(mu_);
    if (!active_.exchange(false)) {
        state_.dvr_recording.store(false);
        return;
    }
    if (fmt_) {
        if (header_written_) {
            av_write_trailer(fmt_);
        }
        if (!(fmt_->oformat->flags & AVFMT_NOFILE) && fmt_->pb) {
            avio_closep(&fmt_->pb);
        }
        avformat_free_context(fmt_);
        fmt_ = nullptr;
        stream_ = nullptr;
    }
    header_written_ = false;
    state_.dvr_recording.store(false);
    state_.log.info("dvr", "Stopped DVR recording: " + path_);
}

} // namespace falcon
