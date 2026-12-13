#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <aaudio/AAudio.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace WorickBPlayer {

struct TrackMetadata {
    std::string title;
    std::string artist;
};

class AudioEngine {
public:
    static constexpr int kOutSampleRate = 48000;
    static constexpr int kOutChannels = 2;

    std::atomic<bool> isPlaying{false};
    std::atomic<bool> hasTrack{false};
    std::atomic<bool> trackFinished{false};
    std::atomic<double> durationSec{0.0};
    std::atomic<double> positionSec{0.0};
    std::atomic<float> playbackSpeed{1.0f};
    std::atomic<float> volumeGain{1.0f};

    std::function<void()> onMetadataChanged;

    ~AudioEngine() { StopAndClose(); }

    TrackMetadata GetMetadataSnapshot() {
        std::lock_guard<std::mutex> lock(metaMutex);
        return currentMeta;
    }

    void SetSpeed(float newSpeed) {
        newSpeed = std::clamp(newSpeed, 0.5f, 2.0f);
        if (std::abs(playbackSpeed.load() - newSpeed) > 0.01f) {
            playbackSpeed.store(newSpeed);
            speedDirty.store(true);
        }
    }

    void SeekTo(double targetSec) {
        if (!hasTrack.load()) return;
        double dur = durationSec.load();
        targetSec = std::clamp(targetSec, 0.0, std::max(0.0, dur - 0.1));
        seekTargetSec.store(targetSec);
        seekRequested.store(true);
        positionSec.store(targetSec);
    }

    void SetPaused(bool pause) {
        if (!hasTrack.load()) return;
        isPlaying.store(!pause);
        if (onMetadataChanged) onMetadataChanged();
    }

    void TogglePlayPause() {
        if (!hasTrack.load()) return;
        bool next = !isPlaying.load();
        isPlaying.store(next);
        if (onMetadataChanged) onMetadataChanged();
    }

    bool LoadAndPlay(const fs::path& filePath) {
        StopAndClose();

        AVFormatContext* fmt = nullptr;
        if (avformat_open_input(&fmt, filePath.string().c_str(), nullptr, nullptr) < 0 || !fmt) {
            return false;
        }
        if (avformat_find_stream_info(fmt, nullptr) < 0) {
            avformat_close_input(&fmt);
            return false;
        }

        const AVCodec* dec = nullptr;
        int audioIdx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &dec, 0);
        if (audioIdx < 0 || !dec) {
            avformat_close_input(&fmt);
            return false;
        }

        AVCodecContext* decCtx = avcodec_alloc_context3(dec);
        if (!decCtx) {
            avformat_close_input(&fmt);
            return false;
        }
        AVStream* st = *(fmt->streams + audioIdx);
        avcodec_parameters_to_context(decCtx, st->codecpar);
        decCtx->thread_count = 2;
        if (avcodec_open2(decCtx, dec, nullptr) < 0) {
            avcodec_free_context(&decCtx);
            avformat_close_input(&fmt);
            return false;
        }

        TrackMetadata meta{};
        meta.title = filePath.stem().string();
        meta.artist = "Worick B. Audio Player";
        if (AVDictionaryEntry* t = av_dict_get(fmt->metadata, "title", nullptr, 0); t && t->value) {
            meta.title = t->value;
        }
        if (AVDictionaryEntry* a = av_dict_get(fmt->metadata, "artist", nullptr, 0); a && a->value) {
            meta.artist = a->value;
        }

        {
            std::lock_guard<std::mutex> lock(metaMutex);
            currentMeta = std::move(meta);
        }

        double dur = 0.0;
        if (st->duration != AV_NOPTS_VALUE) {
            dur = st->duration * av_q2d(st->time_base);
        } else if (fmt->duration != AV_NOPTS_VALUE) {
            dur = static_cast<double>(fmt->duration) / AV_TIME_BASE;
        }

        durationSec.store(std::max(0.0, dur));
        positionSec.store(0.0);
        trackFinished.store(false);
        stopRequested.store(false);
        seekRequested.store(false);
        speedDirty.store(false);
        hasTrack.store(true);
        isPlaying.store(true);

        if (onMetadataChanged) onMetadataChanged();

        workerThread = std::thread([this, fmt, decCtx, audioIdx]() {
            PlaybackLoop(fmt, decCtx, audioIdx);
        });
        return true;
    }

    void StopAndClose() {
        stopRequested.store(true);
        isPlaying.store(false);
        if (workerThread.joinable()) {
            if (workerThread.get_id() == std::this_thread::get_id()) {
                workerThread.detach();
            } else {
                workerThread.join();
            }
        }
        hasTrack.store(false);
        positionSec.store(0.0);
        durationSec.store(0.0);
    }

private:
    std::mutex metaMutex;
    TrackMetadata currentMeta;
    std::thread workerThread;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> seekRequested{false};
    std::atomic<double> seekTargetSec{0.0};
    std::atomic<bool> speedDirty{false};

    struct TempoGraph {
        AVFilterGraph* graph = nullptr;
        AVFilterContext* src = nullptr;
        AVFilterContext* sink = nullptr;

        void Reset() {
            if (graph) {
                avfilter_graph_free(&graph);
                graph = nullptr;
            }
            src = nullptr;
            sink = nullptr;
        }
        ~TempoGraph() { Reset(); }

        bool Init(int sampleRate, AVSampleFormat fmt, const AVChannelLayout& chLayout, float speed) {
            Reset();
            graph = avfilter_graph_alloc();
            if (!graph) return false;

            std::array<char, 64> chDesc{};
            av_channel_layout_describe(&chLayout, chDesc.data(), chDesc.size());
            const char* fmtName = av_get_sample_fmt_name(fmt);
            std::string args = "time_base=1/" + std::to_string(sampleRate) +
                               ":sample_rate=" + std::to_string(sampleRate) +
                               ":sample_fmt=" + std::string(fmtName ? fmtName : "fltp") +
                               ":channel_layout=" + std::string(chDesc.data());

            const AVFilter* abuf = avfilter_get_by_name("abuffer");
            const AVFilter* abufSink = avfilter_get_by_name("abuffersink");
            if (!abuf || !abufSink) return false;

            if (avfilter_graph_create_filter(&src, abuf, "in", args.c_str(), nullptr, graph) < 0) {
                return false;
            }
            if (avfilter_graph_create_filter(&sink, abufSink, "out", nullptr, nullptr, graph) < 0) {
                return false;
            }

            std::string fSpec = "atempo=" + std::to_string(std::clamp(speed, 0.5f, 2.0f));
            AVFilterInOut* outputs = avfilter_inout_alloc();
            AVFilterInOut* inputs = avfilter_inout_alloc();
            if (!outputs || !inputs) {
                avfilter_inout_free(&inputs);
                avfilter_inout_free(&outputs);
                return false;
            }
            outputs->name = av_strdup("in");
            outputs->filter_ctx = src;
            outputs->pad_idx = 0;
            outputs->next = nullptr;
            inputs->name = av_strdup("out");
            inputs->filter_ctx = sink;
            inputs->pad_idx = 0;
            inputs->next = nullptr;

            int ret = avfilter_graph_parse_ptr(graph, fSpec.c_str(), &inputs, &outputs, nullptr);
            avfilter_inout_free(&inputs);
            avfilter_inout_free(&outputs);
            return (ret >= 0 && avfilter_graph_config(graph, nullptr) >= 0);
        }
    };

    void PlaybackLoop(AVFormatContext* fmt, AVCodecContext* decCtx, int audioIdx) {
        AAudioStreamBuilder* builder = nullptr;
        AAudioStream* stream = nullptr;
        AAudio_createStreamBuilder(&builder);
        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
        AAudioStreamBuilder_setSampleRate(builder, kOutSampleRate);
        AAudioStreamBuilder_setChannelCount(builder, kOutChannels);
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_POWER_SAVING);
        AAudioStreamBuilder_openStream(builder, &stream);
        AAudioStreamBuilder_delete(builder);

        if (!stream) {
            avcodec_free_context(&decCtx);
            avformat_close_input(&fmt);
            return;
        }
        AAudioStream_requestStart(stream);

        AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
        SwrContext* swr = nullptr;
        swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, kOutSampleRate,
                            &decCtx->ch_layout, decCtx->sample_fmt, decCtx->sample_rate, 0, nullptr);
        if (swr && swr_init(swr) < 0) swr_free(&swr);

        TempoGraph tempo;
        bool useTempo = std::abs(playbackSpeed.load() - 1.0f) > 0.01f;
        if (useTempo) {
            tempo.Init(decCtx->sample_rate, decCtx->sample_fmt, decCtx->ch_layout, playbackSpeed.load());
        }

        AVPacket* pkt = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        AVFrame* filtFrame = av_frame_alloc();
        AVStream* st = *(fmt->streams + audioIdx);
        std::vector<int16_t> pcmOut;

        auto WriteResampled = [&](AVFrame* f) {
            if (!swr || !f) return;
            int outSamples = swr_get_out_samples(swr, f->nb_samples);
            if (outSamples <= 0) return;
            pcmOut.resize(static_cast<size_t>(outSamples) * kOutChannels);
            uint8_t* outPtr = reinterpret_cast<uint8_t*>(pcmOut.data());
            const uint8_t* const* inData = const_cast<const uint8_t* const*>(f->extended_data);
            int conv = swr_convert(swr, &outPtr, outSamples, inData, f->nb_samples);
            if (conv > 0) {
                float gain = volumeGain.load();
                if (std::abs(gain - 1.0f) > 0.01f) {
                    size_t total = static_cast<size_t>(conv) * kOutChannels;
                    for (size_t i = 0; i < total; ++i) {
                        float v = pcmOut.at(i) * gain;
                        pcmOut.at(i) = static_cast<int16_t>(std::clamp(v, -32768.0f, 32767.0f));
                    }
                }
                AAudioStream_write(stream, pcmOut.data(), conv, 100000000LL);
            }
        };

        while (!stopRequested.load()) {
            if (!isPlaying.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                continue;
            }
            if (seekRequested.exchange(false)) {
                double target = seekTargetSec.load();
                int64_t ts = static_cast<int64_t>(target / av_q2d(st->time_base));
                if (av_seek_frame(fmt, audioIdx, ts, AVSEEK_FLAG_BACKWARD) < 0) {
                    avformat_seek_file(fmt, audioIdx, INT64_MIN, ts, INT64_MAX, 0);
                }
                avcodec_flush_buffers(decCtx);
                if (swr) swr_init(swr);
                AAudioStream_requestFlush(stream);
                AAudioStream_requestStart(stream);
                if (useTempo) {
                    tempo.Init(decCtx->sample_rate, decCtx->sample_fmt, decCtx->ch_layout, playbackSpeed.load());
                }
            }
            if (speedDirty.exchange(false)) {
                float sp = playbackSpeed.load();
                useTempo = std::abs(sp - 1.0f) > 0.01f;
                if (useTempo) {
                    tempo.Init(decCtx->sample_rate, decCtx->sample_fmt, decCtx->ch_layout, sp);
                } else {
                    tempo.Reset();
                }
            }
            if (av_read_frame(fmt, pkt) < 0) {
                if (!stopRequested.load()) {
                    isPlaying.store(false);
                    trackFinished.store(true);
                }
                break;
            }
            if (pkt->stream_index == audioIdx && avcodec_send_packet(decCtx, pkt) >= 0) {
                while (!stopRequested.load() && avcodec_receive_frame(decCtx, frame) >= 0) {
                    if (!seekRequested.load() && frame->pts != AV_NOPTS_VALUE) {
                        positionSec.store(frame->pts * av_q2d(st->time_base));
                    }
                    if (useTempo && tempo.src && tempo.sink) {
                        if (av_buffersrc_add_frame_flags(tempo.src, frame, AV_BUFFERSRC_FLAG_KEEP_REF) >= 0) {
                            while (av_buffersink_get_frame(tempo.sink, filtFrame) >= 0) {
                                WriteResampled(filtFrame);
                                av_frame_unref(filtFrame);
                            }
                        }
                    } else {
                        WriteResampled(frame);
                    }
                    av_frame_unref(frame);
                }
            }
            av_packet_unref(pkt);
        }

        AAudioStream_requestStop(stream);
        AAudioStream_close(stream);
        av_frame_free(&filtFrame);
        av_frame_free(&frame);
        av_packet_free(&pkt);
        if (swr) swr_free(&swr);
        avcodec_free_context(&decCtx);
        avformat_close_input(&fmt);

        if (trackFinished.load() && onMetadataChanged) {
            onMetadataChanged();
        }
    }
};

} // namespace WorickBPlayer
