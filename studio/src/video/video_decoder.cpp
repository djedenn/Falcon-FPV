#include "video/video_decoder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

namespace falcon {

namespace {

enum AVPixelFormat negotiate_hw_fmt(AVCodecContext* ctx, const enum AVPixelFormat* pix_fmts)
{
    const auto desired = static_cast<enum AVPixelFormat>(
        reinterpret_cast<intptr_t>(ctx->opaque));
    for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == desired) {
            return *p;
        }
    }
    // Fall back to software pixel format if HW format isn't offered
    for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == AV_PIX_FMT_YUV420P || *p == AV_PIX_FMT_NV12) {
            return *p;
        }
    }
    return pix_fmts[0];
}

const char* hw_type_label(AVHWDeviceType t)
{
    switch (t) {
    case AV_HWDEVICE_TYPE_D3D11VA: return "D3D11VA";
    case AV_HWDEVICE_TYPE_CUDA:    return "CUDA";
    case AV_HWDEVICE_TYPE_VAAPI:   return "VAAPI";
    case AV_HWDEVICE_TYPE_VDPAU:   return "VDPAU";
    default:                       return "HW";
    }
}

bool contains_hevc_irap(const uint8_t* buf, size_t len)
{
    for (size_t i = 0; i + 4 < len; ++i) {
        if (buf[i] == 0x00 && buf[i + 1] == 0x00) {
            size_t off = 0;
            if (buf[i + 2] == 0x01) {
                off = i + 3;
            } else if (i + 5 <= len && buf[i + 2] == 0x00 && buf[i + 3] == 0x01) {
                off = i + 4;
            }
            if (off > 0 && off < len) {
                const uint8_t nal_type = (buf[off] >> 1) & 0x3Fu;
                if (nal_type >= 16 && nal_type <= 21) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool contains_hevc_key_nal(const uint8_t* buf, size_t len)
{
    for (size_t i = 0; i + 4 < len; ++i) {
        if (buf[i] == 0x00 && buf[i + 1] == 0x00) {
            size_t off = 0;
            if (buf[i + 2] == 0x01) {
                off = i + 3;
            } else if (i + 5 <= len && buf[i + 2] == 0x00 && buf[i + 3] == 0x01) {
                off = i + 4;
            }
            if (off > 0 && off < len) {
                const uint8_t nal_type = (buf[off] >> 1) & 0x3Fu;
                if ((nal_type >= 16 && nal_type <= 21) || nal_type == 32 || nal_type == 33) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

VideoDecoder::VideoDecoder(AppState& state)
    : state_(state)
{
}

VideoDecoder::~VideoDecoder()
{
    shutdown();
}

bool VideoDecoder::init(bool allow_hw)
{
    return init(allow_hw ? HwDecoderMode::Auto : HwDecoderMode::Software);
}

bool VideoDecoder::init(HwDecoderMode mode)
{
    std::lock_guard<std::mutex> lk(mu_);
    hw_fallback_attempted_ = false;
    return init_internal(mode);
}

bool VideoDecoder::init(const std::string& mode_name)
{
    HwDecoderMode mode = HwDecoderMode::Auto;
    if (mode_name == "D3D11VA") mode = HwDecoderMode::D3D11VA;
    else if (mode_name == "CUDA") mode = HwDecoderMode::CUDA;
    else if (mode_name == "Software") mode = HwDecoderMode::Software;
    return init(mode);
}

void VideoDecoder::reset_diagnostics()
{
    std::lock_guard<std::mutex> lk(diag_mu_);
    diag_start_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    first_frame_ns_ = 0;
    prev_frame_ns_ = 0;
    decode_ms_samples_.clear();
    interval_ms_samples_.clear();
    decode_errors_.store(0);
    std::lock_guard<std::mutex> mlk(mu_);
    waiting_for_keyframe_ = true;
}

DecoderDiagStats VideoDecoder::diag_stats() const
{
    DecoderDiagStats st{};
    st.frames_decoded = decoded_count_.load();
    st.decode_errors = decode_errors_.load();

    std::vector<double> dms;
    std::vector<double> ims;
    {
        std::lock_guard<std::mutex> lk(diag_mu_);
        if (first_frame_ns_ > diag_start_ns_ && diag_start_ns_ > 0) {
            st.first_frame_ms = static_cast<double>(first_frame_ns_ - diag_start_ns_) * 1e-6;
        }
        dms = decode_ms_samples_;
        ims = interval_ms_samples_;
    }

    auto pct = [](std::vector<double>& v, double p) -> double {
        if (v.empty()) return 0.0;
        std::sort(v.begin(), v.end());
        const size_t idx = std::min<size_t>(
            v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1)));
        return v[idx];
    };
    if (!dms.empty()) {
        double sum = 0.0;
        for (double x : dms) sum += x;
        st.mean_decode_ms = sum / static_cast<double>(dms.size());
        st.p95_decode_ms = pct(dms, 0.95);
    }
    if (!ims.empty()) {
        st.p50_interval_ms = pct(ims, 0.50);
        st.p95_interval_ms = pct(ims, 0.95);
        st.max_interval_ms = ims.back();
    }
    return st;
}

void VideoDecoder::shutdown()
{
    stop_async();
    std::lock_guard<std::mutex> lk(mu_);
    if (sws_) {
        sws_freeContext(sws_);
        sws_ = nullptr;
    }
    if (pkt_) {
        av_packet_free(&pkt_);
    }
    if (sw_frame_) {
        av_frame_free(&sw_frame_);
    }
    if (frame_) {
        av_frame_free(&frame_);
    }
    if (ctx_) {
        avcodec_free_context(&ctx_);
    }
    if (hw_ctx_) {
        av_buffer_unref(&hw_ctx_);
    }
    hw_pix_fmt_ = -1;
    using_hw_ = false;
    waiting_for_keyframe_ = true;
}

bool VideoDecoder::init_internal(HwDecoderMode mode)
{
    if (sws_) { sws_freeContext(sws_); sws_ = nullptr; }
    if (pkt_) { av_packet_free(&pkt_); }
    if (sw_frame_) { av_frame_free(&sw_frame_); }
    if (frame_) { av_frame_free(&frame_); }
    if (ctx_) { avcodec_free_context(&ctx_); }
    if (hw_ctx_) { av_buffer_unref(&hw_ctx_); }
    hw_pix_fmt_ = -1;
    using_hw_ = false;
    waiting_for_keyframe_ = true;

    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    if (!codec) {
        state_.log.error("dec", "FFmpeg HEVC decoder not found");
        return false;
    }

    auto setup_ctx = [&](AVHWDeviceType hw_type, enum AVPixelFormat hw_fmt) -> bool {
        AVCodecContext* c = avcodec_alloc_context3(codec);
        if (!c) return false;

        // Zero-reordering / ultra-low-latency flags per FALCON-SPEC
        c->flags |= AV_CODEC_FLAG_LOW_DELAY;
        c->flags2 |= AV_CODEC_FLAG2_FAST;
        c->has_b_frames = 0;
        c->max_b_frames = 0;
        c->thread_count = (hw_type == AV_HWDEVICE_TYPE_NONE) ? 4 : 1;
        c->thread_type = FF_THREAD_SLICE;
        c->err_recognition = 0;

        AVBufferRef* dev_ref = nullptr;
        if (hw_type != AV_HWDEVICE_TYPE_NONE) {
            if (av_hwdevice_ctx_create(&dev_ref, hw_type, nullptr, nullptr, 0) < 0) {
                avcodec_free_context(&c);
                return false;
            }
            c->hw_device_ctx = av_buffer_ref(dev_ref);
            c->opaque = reinterpret_cast<void*>(static_cast<intptr_t>(hw_fmt));
            c->get_format = negotiate_hw_fmt;
        }

        if (avcodec_open2(c, codec, nullptr) < 0) {
            if (dev_ref) av_buffer_unref(&dev_ref);
            avcodec_free_context(&c);
            return false;
        }

        ctx_ = c;
        hw_ctx_ = dev_ref;
        hw_pix_fmt_ = static_cast<int>(hw_fmt);
        using_hw_ = (hw_type != AV_HWDEVICE_TYPE_NONE);
        backend_name_ = using_hw_ ? hw_type_label(hw_type) : "SW (HEVC)";
        return true;
    };

    bool opened = false;
    if (mode != HwDecoderMode::Software) {
        std::vector<AVHWDeviceType> order;
        if (mode == HwDecoderMode::D3D11VA) {
            order = {AV_HWDEVICE_TYPE_D3D11VA};
        } else if (mode == HwDecoderMode::CUDA) {
            order = {AV_HWDEVICE_TYPE_CUDA};
        } else {
#ifdef _WIN32
            order = {AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_CUDA};
#else
            order = {AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_CUDA};
#endif
        }
        for (AVHWDeviceType t : order) {
            enum AVPixelFormat found_fmt = AV_PIX_FMT_NONE;
            for (int i = 0;; ++i) {
                const AVCodecHWConfig* cfg = avcodec_get_hw_config(codec, i);
                if (!cfg) break;
                if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
                    cfg->device_type == t) {
                    found_fmt = cfg->pix_fmt;
                    break;
                }
            }
            if (found_fmt != AV_PIX_FMT_NONE && setup_ctx(t, found_fmt)) {
                opened = true;
                break;
            }
        }
    }

    if (!opened) {
        opened = setup_ctx(AV_HWDEVICE_TYPE_NONE, AV_PIX_FMT_NONE);
    }
    if (!opened) {
        state_.log.error("dec", "Failed to open HEVC decoder (HW or SW)");
        return false;
    }

    frame_ = av_frame_alloc();
    sw_frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    fps_window_start_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    fps_window_frames_ = 0;

    {
        std::lock_guard<std::mutex> mlk(state_.metrics_mu);
        state_.hud.decode_backend = backend_name_;
    }
    state_.log.info("dec", "Initialized HEVC decoder: " + backend_name_);
    return true;
}

std::string VideoDecoder::active_backend() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return backend_name_;
}

void VideoDecoder::start_async()
{
    if (async_running_.exchange(true)) return;
    worker_ = std::thread(&VideoDecoder::worker_loop, this);
}

void VideoDecoder::stop_async()
{
    if (!async_running_.exchange(false)) return;
    au_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    std::lock_guard<std::mutex> lk(au_mu_);
    au_pending_ = QueuedAu{};
    au_pending_valid_ = false;
}

void VideoDecoder::enqueue_au(const uint8_t* annexb, size_t len)
{
    if (!annexb || len == 0) return;
    if (!async_running_.load(std::memory_order_acquire)) {
        decode_au(annexb, len);
        return;
    }

    const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    uint64_t dropped = 0;
    {
        std::lock_guard<std::mutex> lk(au_mu_);
        // Drop-to-latest: only one pending AU is kept; a newly arrived frame always
        // replaces any stale frame not yet picked up by the decode worker.
        if (au_pending_valid_) {
            dropped = 1;
        }
        au_pending_.data.assign(annexb, annexb + len);
        au_pending_.is_key = contains_hevc_key_nal(annexb, len);
        au_pending_.enqueue_ns = now_ns;
        au_pending_valid_ = true;
    }
    if (dropped > 0) {
        au_queue_drops_.fetch_add(dropped, std::memory_order_relaxed);
    }
    au_cv_.notify_one();
}

void VideoDecoder::worker_loop()
{
    while (async_running_.load(std::memory_order_acquire)) {
        QueuedAu work;
        {
            std::unique_lock<std::mutex> lk(au_mu_);
            au_cv_.wait(lk, [this] {
                return !async_running_.load(std::memory_order_acquire) || au_pending_valid_;
            });
            if (!async_running_.load(std::memory_order_acquire)) break;
            if (!au_pending_valid_) continue;
            work = std::move(au_pending_);
            au_pending_ = QueuedAu{};
            au_pending_valid_ = false;
        }
        if (!work.data.empty()) {
            decode_au(work.data.data(), work.data.size(), work.enqueue_ns);
        }
    }
}

bool VideoDecoder::decode_au(const uint8_t* annexb, size_t len, int64_t enqueue_ns)
{
    if (!annexb || len == 0) return false;
    std::lock_guard<std::mutex> lk(mu_);
    if (!ctx_ || !frame_ || !pkt_) return false;

    if (waiting_for_keyframe_) {
        if (!contains_hevc_irap(annexb, len)) {
            return false;
        }
        waiting_for_keyframe_ = false;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const int64_t t0_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        t0.time_since_epoch()).count();
    const int64_t au_arrival_ns = enqueue_ns > 0 ? enqueue_ns : t0_ns;

    av_packet_unref(pkt_);
    pkt_->data = const_cast<uint8_t*>(annexb);
    pkt_->size = static_cast<int>(len);

    int rc = avcodec_send_packet(ctx_, pkt_);
    if (rc < 0) {
        decode_errors_.fetch_add(1, std::memory_order_relaxed);
        if (using_hw_ && !hw_fallback_attempted_) {
            hw_fallback_attempted_ = true;
            state_.log.warn("dec", "HW send_packet failed; falling back to SW HEVC decoder");
            if (init_internal(HwDecoderMode::Software)) {
                waiting_for_keyframe_ = true;
                if (!contains_hevc_irap(annexb, len)) {
                    return false;
                }
                waiting_for_keyframe_ = false;
                pkt_->data = const_cast<uint8_t*>(annexb);
                pkt_->size = static_cast<int>(len);
                rc = avcodec_send_packet(ctx_, pkt_);
            }
        }
        if (rc < 0) {
            std::lock_guard<std::mutex> mlk(state_.metrics_mu);
            state_.hud.decode_errors = decode_errors_.load(std::memory_order_relaxed);
            return false;
        }
    }

    bool got_any = false;
    for (;;) {
        rc = avcodec_receive_frame(ctx_, frame_);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
            break;
        }
        if (rc < 0) {
            decode_errors_.fetch_add(1, std::memory_order_relaxed);
            if (using_hw_ && !hw_fallback_attempted_) {
                hw_fallback_attempted_ = true;
                state_.log.warn("dec", "HW receive_frame failed; falling back to SW HEVC decoder");
                if (init_internal(HwDecoderMode::Software)) {
                    waiting_for_keyframe_ = true;
                }
            }
            break;
        }
        if (frame_->decode_error_flags != 0 || (frame_->flags & AV_FRAME_FLAG_CORRUPT) != 0) {
            decode_errors_.fetch_add(1, std::memory_order_relaxed);
        }

        const AVFrame* out_frame = frame_;
        if (using_hw_ && frame_->format == hw_pix_fmt_) {
            av_frame_unref(sw_frame_);
            sw_frame_->format = AV_PIX_FMT_NV12;
            if (av_hwframe_transfer_data(sw_frame_, frame_, 0) < 0) {
                av_frame_unref(frame_);
                continue;
            }
            out_frame = sw_frame_;
        }

        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const int64_t t1_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            t1.time_since_epoch()).count();
        const double pipeline_ms = t1_ns >= au_arrival_ns
            ? static_cast<double>(t1_ns - au_arrival_ns) * 1e-6 : 0.0;
        publish_frame(out_frame, ms, pipeline_ms);
        got_any = true;
        av_frame_unref(frame_);
    }

    return got_any;
}

void VideoDecoder::publish_frame(const AVFrame* f, double decode_ms, double pipeline_ms)
{
    if (!f || f->width <= 0 || f->height <= 0) return;

    const int w = f->width;
    const int h = f->height;

    DecodedVideoFrame& out = staging_frame_;
    out.frame_id = decoded_count_.fetch_add(1) + 1;
    out.width = w;
    out.height = h;

    if (f->format == AV_PIX_FMT_NV12) {
        out.is_nv12 = true;
        out.y_stride = w;
        out.uv_stride = w;
        out.y_plane.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        out.u_plane.resize(static_cast<size_t>(w) * static_cast<size_t>(h / 2));
        for (int y = 0; y < h; ++y) {
            std::memcpy(out.y_plane.data() + static_cast<size_t>(y) * w,
                        f->data[0] + static_cast<size_t>(y) * f->linesize[0],
                        static_cast<size_t>(w));
        }
        for (int y = 0; y < h / 2; ++y) {
            std::memcpy(out.u_plane.data() + static_cast<size_t>(y) * w,
                        f->data[1] + static_cast<size_t>(y) * f->linesize[1],
                        static_cast<size_t>(w));
        }
    } else if (f->format == AV_PIX_FMT_YUV420P) {
        out.is_nv12 = false;
        out.y_stride = w;
        out.uv_stride = w / 2;
        out.y_plane.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        out.u_plane.resize(static_cast<size_t>(w / 2) * static_cast<size_t>(h / 2));
        out.v_plane.resize(static_cast<size_t>(w / 2) * static_cast<size_t>(h / 2));
        for (int y = 0; y < h; ++y) {
            std::memcpy(out.y_plane.data() + static_cast<size_t>(y) * w,
                        f->data[0] + static_cast<size_t>(y) * f->linesize[0],
                        static_cast<size_t>(w));
        }
        for (int y = 0; y < h / 2; ++y) {
            std::memcpy(out.u_plane.data() + static_cast<size_t>(y) * (w / 2),
                        f->data[1] + static_cast<size_t>(y) * f->linesize[1],
                        static_cast<size_t>(w / 2));
            std::memcpy(out.v_plane.data() + static_cast<size_t>(y) * (w / 2),
                        f->data[2] + static_cast<size_t>(y) * f->linesize[2],
                        static_cast<size_t>(w / 2));
        }
    } else {
        sws_ = sws_getCachedContext(sws_, w, h, static_cast<enum AVPixelFormat>(f->format),
                                    w, h, AV_PIX_FMT_NV12, SWS_FAST_BILINEAR,
                                    nullptr, nullptr, nullptr);
        if (!sws_) return;
        out.is_nv12 = true;
        out.y_stride = w;
        out.uv_stride = w;
        out.y_plane.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        out.u_plane.resize(static_cast<size_t>(w) * static_cast<size_t>(h / 2));
        uint8_t* dst[4] = {out.y_plane.data(), out.u_plane.data(), nullptr, nullptr};
        int dst_stride[4] = {w, w, 0, 0};
        sws_scale(sws_, f->data, f->linesize, 0, h, dst, dst_stride);
    }

    {
        std::lock_guard<std::mutex> flk(state_.frame_mu);
        std::swap(state_.latest_frame, out);
    }

    if (decode_ms_ema_ == 0.0) decode_ms_ema_ = decode_ms;
    else decode_ms_ema_ = decode_ms_ema_ * 0.85 + decode_ms * 0.15;
    if (pipeline_ms_ema_ == 0.0) pipeline_ms_ema_ = pipeline_ms;
    else pipeline_ms_ema_ = pipeline_ms_ema_ * 0.85 + pipeline_ms * 0.15;

    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    {
        std::lock_guard<std::mutex> dlk(diag_mu_);
        if (first_frame_ns_ == 0) {
            first_frame_ns_ = now_ns;
        }
        if (prev_frame_ns_ > 0 && now_ns >= prev_frame_ns_) {
            const double dt_ms = static_cast<double>(now_ns - prev_frame_ns_) * 1e-6;
            if (interval_ms_samples_.size() < 4096) {
                interval_ms_samples_.push_back(dt_ms);
            }
        }
        prev_frame_ns_ = now_ns;
        if (decode_ms_samples_.size() < 4096) {
            decode_ms_samples_.push_back(decode_ms);
        }
    }

    ++fps_window_frames_;
    const double dt = static_cast<double>(now_ns - fps_window_start_ns_) * 1e-9;

    std::lock_guard<std::mutex> mlk(state_.metrics_mu);
    state_.hud.frames_decoded = decoded_count_.load();
    state_.hud.decode_errors = decode_errors_.load(std::memory_order_relaxed);
    state_.hud.au_queue_drops = au_queue_drops_.load(std::memory_order_relaxed);
    state_.hud.decode_ms = static_cast<float>(decode_ms_ema_);
    state_.hud.pipeline_ms = static_cast<float>(pipeline_ms_ema_);
    state_.hud.video_width = w;
    state_.hud.video_height = h;
    state_.hud.decode_backend = backend_name_;
    if (dt >= 0.5) {
        state_.hud.fps = static_cast<float>(static_cast<double>(fps_window_frames_) / dt);
        fps_window_frames_ = 0;
        fps_window_start_ns_ = now_ns;
    }
}

} // namespace falcon
