#include "audio_decoder.h"
#include <iostream>
#include <algorithm>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
}

namespace fluxpp {

    class AudioDecoder::Impl {
    public:
        const int TARGET_SAMPLE_RATE = 48000;
        const int TARGET_CHANNELS = 1;
        const int FRAME_SIZE = 480;

        AVFormatContext* format_ctx = nullptr;
        AVCodecContext* codec_ctx = nullptr;
        SwrContext* swr_ctx = nullptr;
        int audio_stream_idx = -1;

        AVPacket* packet = nullptr;
        AVFrame* frame = nullptr;

        std::vector<int16_t> sample_fifo;

        Impl() {
            packet = av_packet_alloc();
            frame = av_frame_alloc();
        }

        ~Impl() {
            Cleanup();
            av_frame_free(&frame);
            av_packet_free(&packet);
        }

        void Cleanup() {
            if (swr_ctx) { swr_free(&swr_ctx); swr_ctx = nullptr; }
            if (codec_ctx) { avcodec_free_context(&codec_ctx); codec_ctx = nullptr; }
            if (format_ctx) { avformat_close_input(&format_ctx); format_ctx = nullptr; }
            audio_stream_idx = -1;
            sample_fifo.clear();
        }
    };

    AudioDecoder::AudioDecoder() : pimpl_(std::make_unique<Impl>()) {}
    AudioDecoder::~AudioDecoder() = default;
    AudioDecoder::AudioDecoder(AudioDecoder&&) noexcept = default;
    AudioDecoder& AudioDecoder::operator=(AudioDecoder&&) noexcept = default;

    bool AudioDecoder::OpenFile(const std::string& file_path) {
        pimpl_->Cleanup();

        if (avformat_open_input(&pimpl_->format_ctx, file_path.c_str(), nullptr, nullptr) < 0) {
            std::cerr << "[Fluxer Audio] Failed to open media file: " << file_path << "\n";
            return false;
        }

        if (avformat_find_stream_info(pimpl_->format_ctx, nullptr) < 0) {
            return false;
        }

        const AVCodec* codec = nullptr;
        pimpl_->audio_stream_idx = av_find_best_stream(pimpl_->format_ctx, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
        if (pimpl_->audio_stream_idx < 0) {
            return false;
        }

        pimpl_->codec_ctx = avcodec_alloc_context3(codec);
        if (!pimpl_->codec_ctx) return false;

        avcodec_parameters_to_context(pimpl_->codec_ctx, pimpl_->format_ctx->streams[pimpl_->audio_stream_idx]->codecpar);

        if (avcodec_open2(pimpl_->codec_ctx, codec, nullptr) < 0) {
            return false;
        }

        pimpl_->swr_ctx = swr_alloc();

        AVChannelLayout out_layout;
        av_channel_layout_default(&out_layout, pimpl_->TARGET_CHANNELS);

        av_opt_set_chlayout(pimpl_->swr_ctx, "in_chlayout", &pimpl_->codec_ctx->ch_layout, 0);
        av_opt_set_int(pimpl_->swr_ctx, "in_sample_rate", pimpl_->codec_ctx->sample_rate, 0);
        av_opt_set_sample_fmt(pimpl_->swr_ctx, "in_sample_fmt", pimpl_->codec_ctx->sample_fmt, 0);

        av_opt_set_chlayout(pimpl_->swr_ctx, "out_chlayout", &out_layout, 0);
        av_opt_set_int(pimpl_->swr_ctx, "out_sample_rate", pimpl_->TARGET_SAMPLE_RATE, 0);
        av_opt_set_sample_fmt(pimpl_->swr_ctx, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);

        if (swr_init(pimpl_->swr_ctx) < 0) {
            return false;
        }

        return true;
    }

    std::vector<int16_t> AudioDecoder::ReadNextPcmFrame() {
        while (pimpl_->sample_fifo.size() < static_cast<size_t>(pimpl_->FRAME_SIZE)) {
            if (av_read_frame(pimpl_->format_ctx, pimpl_->packet) < 0) {
                break;
            }

            if (pimpl_->packet->stream_index == pimpl_->audio_stream_idx) {
                if (avcodec_send_packet(pimpl_->codec_ctx, pimpl_->packet) >= 0) {
                    while (avcodec_receive_frame(pimpl_->codec_ctx, pimpl_->frame) >= 0) {
                        int max_out_samples = av_rescale_rnd(
                            swr_get_delay(pimpl_->swr_ctx, pimpl_->codec_ctx->sample_rate) + pimpl_->frame->nb_samples,
                            pimpl_->TARGET_SAMPLE_RATE, pimpl_->codec_ctx->sample_rate, AV_ROUND_UP
                        );

                        std::vector<int16_t> converted_buffer(max_out_samples * pimpl_->TARGET_CHANNELS);
                        uint8_t* out_data[1] = { reinterpret_cast<uint8_t*>(converted_buffer.data()) };

                        int out_samples = swr_convert(
                            pimpl_->swr_ctx,
                            out_data, max_out_samples,
                            const_cast<const uint8_t**>(pimpl_->frame->data), pimpl_->frame->nb_samples
                        );

                        if (out_samples > 0) {
                            pimpl_->sample_fifo.insert(pimpl_->sample_fifo.end(), converted_buffer.begin(), converted_buffer.begin() + out_samples);
                        }
                    }
                }
            }
            av_packet_unref(pimpl_->packet);
        }

        if (pimpl_->sample_fifo.empty()) {
            return {};
        }

        size_t chunk_size = std::min(static_cast<size_t>(pimpl_->FRAME_SIZE), pimpl_->sample_fifo.size());
        std::vector<int16_t> output_frame(pimpl_->sample_fifo.begin(), pimpl_->sample_fifo.begin() + chunk_size);
        pimpl_->sample_fifo.erase(pimpl_->sample_fifo.begin(), pimpl_->sample_fifo.begin() + chunk_size);

        if (output_frame.size() < static_cast<size_t>(pimpl_->FRAME_SIZE)) {
            output_frame.resize(pimpl_->FRAME_SIZE, 0);
        }

        return output_frame;
    }

    void AudioDecoder::Reset() {
        if (pimpl_->format_ctx) {
            av_seek_frame(pimpl_->format_ctx, pimpl_->audio_stream_idx, 0, AVSEEK_FLAG_BACKWARD);
            if (pimpl_->codec_ctx) avcodec_flush_buffers(pimpl_->codec_ctx);
        }
        pimpl_->sample_fifo.clear();
    }

} // namespace fluxpp