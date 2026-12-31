#include "VideoEncoder.h"
#include "Lang.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/buffer.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <QDebug>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QVector>

#include <algorithm>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstring>

namespace {

QString avError(int code)
{
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, buf, sizeof buf);
    return QString::fromUtf8(buf);
}

AVRational rateFor(double fps)
{
    const AVRational ntsc[] = { { 24000, 1001 }, { 30000, 1001 }, { 48000, 1001 }, { 60000, 1001 } };
    for (const AVRational& r : ntsc)
        if (std::abs(fps - av_q2d(r)) < 0.005) return r;
    if (std::abs(fps - std::round(fps)) < 0.001) return { int(std::round(fps)), 1 };
    return av_d2q(fps, 1000000);
}

using Enc = VideoEncoder::Codec;

bool isHardware(Enc c)
{
    switch (c) {
    case Enc::H264Nvenc: case Enc::H264Qsv: case Enc::H264Amf:
    case Enc::HevcNvenc: case Enc::HevcQsv: case Enc::HevcAmf:
    case Enc::Av1Nvenc: case Enc::Av1Qsv: case Enc::Av1Amf:
        return true;
    default:
        return false;
    }
}

// 0 = Auto/family, 1 = AV1, 2 = HEVC, 3 = H.264, 4 = ProRes.
int family(Enc c)
{
    switch (c) {
    case Enc::Av1Auto: case Enc::Av1Nvenc: case Enc::Av1Qsv: case Enc::Av1Amf: case Enc::Av1Svt: return 1;
    case Enc::HevcAuto: case Enc::HevcNvenc: case Enc::HevcQsv: case Enc::HevcAmf: case Enc::HevcSw: return 2;
    case Enc::H264Auto: case Enc::H264: case Enc::H264Nvenc: case Enc::H264Qsv: case Enc::H264Amf: return 3;
    case Enc::ProRes422HQ: return 4;
    default: return 0;
    }
}

const char* encoderName(Enc c)
{
    switch (c) {
    case Enc::H264: return "libx264";
    case Enc::H264Nvenc: return "h264_nvenc";
    case Enc::H264Qsv: return "h264_qsv";
    case Enc::H264Amf: return "h264_amf";
    case Enc::HevcNvenc: return "hevc_nvenc";
    case Enc::HevcQsv: return "hevc_qsv";
    case Enc::HevcAmf: return "hevc_amf";
    case Enc::HevcSw: return "libx265";
    case Enc::Av1Nvenc: return "av1_nvenc";
    case Enc::Av1Qsv: return "av1_qsv";
    case Enc::Av1Amf: return "av1_amf";
    case Enc::Av1Svt: return "libsvtav1";
    case Enc::ProRes422HQ: return "prores_ks";
    default: return nullptr;
    }
}

AVPixelFormat pixelFormat(Enc c)
{
    if (c == Enc::ProRes422HQ) return AV_PIX_FMT_YUV422P10LE;
    if (c == Enc::H264Qsv || c == Enc::HevcQsv || c == Enc::Av1Qsv) return AV_PIX_FMT_NV12;
    return AV_PIX_FMT_YUV420P;
}

bool isQsv(Enc c) { return c == Enc::H264Qsv || c == Enc::HevcQsv || c == Enc::Av1Qsv; }

// Ordered encoders for a request. Auto follows the documented chain: AV1 hardware, HEVC
// hardware, H.264 hardware, then software AV1/HEVC/H.264. Explicit requests keep their family
// first and only fall back when the preferred encoder cannot be opened.
std::vector<Enc> candidates(Enc request, bool hardware)
{
    std::vector<Enc> out;
    auto add = [&out](Enc c) {
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    };
    const bool hwOk = hardware || isHardware(request);
    auto addHw = [&](std::initializer_list<Enc> list) {
        if (hwOk) for (Enc c : list) add(c);
    };
    switch (request) {
    case Enc::Auto:
        addHw({ Enc::Av1Nvenc, Enc::Av1Qsv, Enc::Av1Amf, Enc::HevcNvenc, Enc::HevcQsv, Enc::HevcAmf,
                Enc::H264Nvenc, Enc::H264Qsv, Enc::H264Amf });
        add(Enc::Av1Svt);
        add(Enc::HevcSw);
        add(Enc::H264);
        break;
    case Enc::Av1Auto:
        addHw({ Enc::Av1Nvenc, Enc::Av1Qsv, Enc::Av1Amf });
        add(Enc::Av1Svt);
        addHw({ Enc::HevcNvenc, Enc::HevcQsv, Enc::HevcAmf });
        add(Enc::HevcSw);
        addHw({ Enc::H264Nvenc, Enc::H264Qsv, Enc::H264Amf });
        add(Enc::H264);
        break;
    case Enc::HevcAuto:
        addHw({ Enc::HevcNvenc, Enc::HevcQsv, Enc::HevcAmf });
        add(Enc::HevcSw);
        addHw({ Enc::H264Nvenc, Enc::H264Qsv, Enc::H264Amf });
        add(Enc::H264);
        break;
    case Enc::H264Auto:
        addHw({ Enc::H264Nvenc, Enc::H264Qsv, Enc::H264Amf });
        add(Enc::H264);
        break;
    case Enc::ProRes422HQ:
        add(Enc::ProRes422HQ);
        break;
    default:
        add(request);
        if (family(request) == 1) {
            addHw({ Enc::Av1Nvenc, Enc::Av1Qsv, Enc::Av1Amf });
            add(Enc::Av1Svt);
            addHw({ Enc::HevcNvenc, Enc::HevcQsv, Enc::HevcAmf });
            add(Enc::HevcSw);
            addHw({ Enc::H264Nvenc, Enc::H264Qsv, Enc::H264Amf });
            add(Enc::H264);
        } else if (family(request) == 2) {
            addHw({ Enc::HevcNvenc, Enc::HevcQsv, Enc::HevcAmf });
            add(Enc::HevcSw);
            addHw({ Enc::H264Nvenc, Enc::H264Qsv, Enc::H264Amf });
            add(Enc::H264);
        } else if (family(request) == 3) {
            addHw({ Enc::H264Nvenc, Enc::H264Qsv, Enc::H264Amf });
            add(Enc::H264);
        }
        break;
    }
    return out;
}

// First working encoder per request (and hardware preference), so later exports skip the
// encoders that already failed on this machine.
QMutex chosenMutex;
QHash<int, Enc> chosenCache;

// Opening the encoder is the only reliable capability check: the library can contain
// av1_nvenc while the installed GPU/driver cannot create a session. Cached per process.
bool canOpen(Enc c)
{
    static QMutex mutex;
    static QHash<int, bool> cache;
    {
        QMutexLocker lock(&mutex);
        const auto it = cache.constFind(int(c));
        if (it != cache.constEnd()) return it.value();
    }
    // Software encoders only need to be compiled in; they do not depend on a GPU or driver.
    if (!isHardware(c)) {
        const char* name = encoderName(c);
        const bool ok = name && avcodec_find_encoder_by_name(name);
        {
            QMutexLocker lock(&mutex);
            cache.insert(int(c), ok);
        }
        return ok;
    }
    bool ok = false;
    const char* name = encoderName(c);
    const AVCodec* enc = name ? avcodec_find_encoder_by_name(name) : nullptr;
    if (enc) {
        AVCodecContext* ctx = avcodec_alloc_context3(enc);
        if (ctx) {
            ctx->width = 64;
            ctx->height = 64;
            ctx->time_base = { 1, 24 };
            ctx->framerate = { 24, 1 };
            ctx->pix_fmt = pixelFormat(c);
            ctx->gop_size = 24;
            if (isQsv(c)) av_hwdevice_ctx_create(&ctx->hw_device_ctx, AV_HWDEVICE_TYPE_QSV, nullptr, nullptr, 0);
            AVDictionary* opts = nullptr;
            ok = avcodec_open2(ctx, enc, &opts) >= 0;
            av_dict_free(&opts);
            av_buffer_unref(&ctx->hw_device_ctx);
            avcodec_free_context(&ctx);
        }
    }
    {
        QMutexLocker lock(&mutex);
        cache.insert(int(c), ok);
    }
    return ok;
}

} // namespace

VideoEncoder::~VideoEncoder() { cleanup(); }

void VideoEncoder::cleanup()
{
    if (m_sws) sws_freeContext(m_sws);
    m_sws = nullptr;
    av_frame_free(&m_frame);
    av_frame_free(&m_aframe);
    av_packet_free(&m_pkt);
    if (m_enc) av_buffer_unref(&m_enc->hw_device_ctx);
    avcodec_free_context(&m_enc);
    avcodec_free_context(&m_aenc);
    m_st = nullptr;
    m_ast = nullptr;
    m_apending.clear();
    m_apts = 0;
    if (m_oc) {
        if (m_oc->pb) avio_closep(&m_oc->pb);
        avformat_free_context(m_oc);
        m_oc = nullptr;
    }
    m_headerWritten = false;
    m_chosenName.clear();
    m_fallbackUsed = false;
}

bool VideoEncoder::open(const QString& path, Codec codec, QSize size, double fps, bool withAudio, QString* error,
                        bool hardware)
{
    cleanup();
    std::vector<Enc> list = candidates(codec, hardware);
    const int cacheKey = int(codec) * 2 + (hardware ? 1 : 0);
    {
        QMutexLocker lock(&chosenMutex);
        const auto it = chosenCache.constFind(cacheKey);
        if (it != chosenCache.constEnd()) {
            const auto preferred = std::find(list.begin(), list.end(), it.value());
            if (preferred != list.end())
                std::rotate(list.begin(), preferred, preferred + 1);
            else
                list.insert(list.begin(), it.value());
        }
    }
    QString lastError;
    for (Enc candidate : list) {
        QString err;
        if (openOne(path, candidate, size, fps, withAudio, &err)) {
            {
                QMutexLocker lock(&chosenMutex);
                chosenCache.insert(cacheKey, candidate);
            }
            const int requestedFamily = family(codec);
            m_fallbackUsed = requestedFamily != 0 && family(candidate) != requestedFamily;
            qInfo().noquote() << QStringLiteral("Export: encoder %1").arg(m_chosenName);
            if (error) error->clear();
            return true;
        }
        if (!err.isEmpty()) lastError = err;
    }
    if (error)
        *error = lastError.isEmpty() ? L("No usable video encoder found.", "사용 가능한 비디오 인코더가 없습니다.") : lastError;
    return false;
}

bool VideoEncoder::openOne(const QString& path, Codec codec, QSize size, double fps, bool withAudio, QString* error)
{
    auto fail = [&](const QString& msg) {
        if (error) *error = msg;
        cleanup();
        return false;
    };

    const char* name = encoderName(codec);
    const AVPixelFormat pix = pixelFormat(codec);
    size = alignedSize(size);

    const QByteArray utf8 = path.toUtf8();
    int r = avformat_alloc_output_context2(&m_oc, nullptr, nullptr, utf8.constData());
    if (r < 0 || !m_oc) return fail(L("Can't create output format: %1", "출력 형식을 만들 수 없습니다: %1").arg(avError(r)));

    const AVCodec* enc = name ? avcodec_find_encoder_by_name(name) : nullptr;
    // Builds without x264 (Android) write MPEG-4 Part 2, FFmpeg's own encoder: it plays in the
    // usual players and doesn't depend on the device's MediaCodec, which can stall.
    if (!enc && codec == Codec::H264) enc = avcodec_find_encoder_by_name("mpeg4");
    if (!enc) return fail(L("Encoder not found: %1", "인코더를 찾을 수 없습니다: %1").arg(QLatin1String(name ? name : "?")));
    const bool fallbackMpeg4 = enc->id == AV_CODEC_ID_MPEG4;

    m_st = avformat_new_stream(m_oc, nullptr);
    m_enc = avcodec_alloc_context3(enc);
    if (!m_enc) return fail(L("Can't allocate encoder context.", "인코더 컨텍스트를 만들 수 없습니다."));
    if (isQsv(codec)) {
        r = av_hwdevice_ctx_create(&m_enc->hw_device_ctx, AV_HWDEVICE_TYPE_QSV, nullptr, nullptr, 0);
        if (r < 0) return fail(L("QSV device unavailable: %1", "QSV 장치를 사용할 수 없습니다: %1").arg(avError(r)));
    }
    const AVRational rate = rateFor(fps);
    m_enc->width = size.width();
    m_enc->height = size.height();
    m_enc->time_base = av_inv_q(rate);
    m_enc->framerate = rate;
    m_enc->pix_fmt = pix;
    if (fallbackMpeg4) {
        m_enc->flags |= AV_CODEC_FLAG_QSCALE;
        m_enc->global_quality = FF_QP2LAMBDA * 3;
    }
    m_enc->gop_size = std::max(1, int(std::round(fps)));  // 1 s GOP: scrubs well in review tools
    m_enc->max_b_frames = codec == Codec::H264 ? 2 : 0;
    m_enc->thread_count = std::clamp(QThread::idealThreadCount(), 1, 16);  // prores_ks defaults to one thread
    m_enc->colorspace = AVCOL_SPC_BT709;
    m_enc->color_primaries = AVCOL_PRI_BT709;
    m_enc->color_trc = AVCOL_TRC_BT709;
    m_enc->color_range = AVCOL_RANGE_MPEG;
    if (m_oc->oformat->flags & AVFMT_GLOBALHEADER) m_enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary* opts = nullptr;
    switch (codec) {
    case Codec::H264:
        if (fallbackMpeg4) break;
        av_dict_set(&opts, "preset", "medium", 0);
        av_dict_set(&opts, "crf", "16", 0);
        break;
    case Codec::HevcSw:
        av_dict_set(&opts, "preset", "medium", 0);
        av_dict_set(&opts, "crf", "18", 0);
        av_dict_set(&opts, "x265-params", "log-level=error", 0);
        break;
    case Codec::Av1Svt:
        av_dict_set(&opts, "preset", "6", 0);
        av_dict_set(&opts, "crf", "30", 0);
        av_dict_set(&opts, "svtav1-params", "tune=0", 0);
        break;
    case Codec::H264Nvenc:
    case Codec::HevcNvenc:
        av_dict_set(&opts, "preset", "p5", 0);
        av_dict_set(&opts, "rc", "vbr", 0);
        av_dict_set(&opts, "cq", "18", 0);
        av_dict_set(&opts, "b", "0", 0);
        break;
    case Codec::Av1Nvenc:
        av_dict_set(&opts, "preset", "p5", 0);
        av_dict_set(&opts, "rc", "vbr", 0);
        av_dict_set(&opts, "cq", "30", 0);
        av_dict_set(&opts, "b", "0", 0);
        av_dict_set(&opts, "tune", "hq", 0);
        av_dict_set(&opts, "multipass", "qres", 0);
        break;
    case Codec::H264Qsv:
    case Codec::HevcQsv:
        av_dict_set(&opts, "preset", "medium", 0);
        av_dict_set(&opts, "global_quality", "18", 0);
        av_dict_set(&opts, "look_ahead", "0", 0);
        break;
    case Codec::Av1Qsv:
        av_dict_set(&opts, "preset", "medium", 0);
        av_dict_set(&opts, "global_quality", "30", 0);
        av_dict_set(&opts, "look_ahead", "0", 0);
        break;
    case Codec::H264Amf:
    case Codec::HevcAmf:
        av_dict_set(&opts, "quality", "balanced", 0);
        av_dict_set(&opts, "rc", "cqp", 0);
        av_dict_set(&opts, "qp_i", "18", 0);
        av_dict_set(&opts, "qp_p", "18", 0);
        av_dict_set(&opts, "usage", "transcoding", 0);
        break;
    case Codec::Av1Amf:
        av_dict_set(&opts, "quality", "balanced", 0);
        av_dict_set(&opts, "rc", "cqp", 0);
        av_dict_set(&opts, "qp_i", "30", 0);
        av_dict_set(&opts, "qp_p", "30", 0);
        av_dict_set(&opts, "usage", "transcoding", 0);
        break;
    case Codec::ProRes422HQ:
        av_dict_set(&opts, "profile", "3", 0);
        av_dict_set(&opts, "vendor", "apl0", 0);
        break;
    default:
        break;
    }
    r = avcodec_open2(m_enc, enc, &opts);
    av_dict_free(&opts);
    if (r < 0) {
        const QString hint = isHardware(codec)
                                 ? L("\nCheck that your GPU driver supports %1.", "\nGPU 드라이버가 %1을(를) 지원하는지 확인하세요.")
                                       .arg(QLatin1String(name ? name : "?"))
                                 : QString();
        return fail(L("Can't open encoder: %1%2", "인코더를 열 수 없습니다: %1%2").arg(avError(r), hint));
    }
    avcodec_parameters_from_context(m_st->codecpar, m_enc);
    m_st->time_base = m_enc->time_base;
    m_st->avg_frame_rate = rate;

    if (withAudio) {
        const bool pcm = codec == Codec::ProRes422HQ;  // MOV + ProRes: uncompressed audio is the norm
        const AVCodec* aenc = avcodec_find_encoder(pcm ? AV_CODEC_ID_PCM_S16LE : AV_CODEC_ID_AAC);
        if (!aenc) return fail(L("Audio encoder not found.", "오디오 인코더를 찾을 수 없습니다."));
        m_ast = avformat_new_stream(m_oc, nullptr);
        m_aenc = avcodec_alloc_context3(aenc);
        m_aenc->sample_rate = 48000;
        m_aenc->sample_fmt = pcm ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_FLTP;
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        av_channel_layout_copy(&m_aenc->ch_layout, &stereo);
        m_aenc->time_base = { 1, 48000 };
        if (!pcm) m_aenc->bit_rate = 256000;
        if (m_oc->oformat->flags & AVFMT_GLOBALHEADER) m_aenc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        r = avcodec_open2(m_aenc, aenc, nullptr);
        if (r < 0) return fail(L("Can't open audio encoder: %1", "오디오 인코더를 열 수 없습니다: %1").arg(avError(r)));
        avcodec_parameters_from_context(m_ast->codecpar, m_aenc);
        m_ast->time_base = m_aenc->time_base;
        m_aframe = av_frame_alloc();
        m_aframe->format = m_aenc->sample_fmt;
        av_channel_layout_copy(&m_aframe->ch_layout, &stereo);
        m_aframe->sample_rate = 48000;
        m_aframe->nb_samples = m_aenc->frame_size > 0 ? m_aenc->frame_size : 1024;
        av_frame_get_buffer(m_aframe, 0);
    }

    r = avio_open(&m_oc->pb, utf8.constData(), AVIO_FLAG_WRITE);
    if (r < 0) return fail(L("Can't write file: %1", "파일을 쓸 수 없습니다: %1").arg(avError(r)));
    AVDictionary* fmtOpts = nullptr;
    av_dict_set(&fmtOpts, "movflags", "+faststart", 0);
    r = avformat_write_header(m_oc, &fmtOpts);
    av_dict_free(&fmtOpts);
    if (r < 0) return fail(L("Can't write header: %1", "헤더를 쓸 수 없습니다: %1").arg(avError(r)));
    m_headerWritten = true;

    m_frame = av_frame_alloc();
    m_frame->format = m_enc->pix_fmt;
    m_frame->width = size.width();
    m_frame->height = size.height();
    m_frame->colorspace = AVCOL_SPC_BT709;
    m_frame->color_range = AVCOL_RANGE_MPEG;
    av_frame_get_buffer(m_frame, 0);
    m_pkt = av_packet_alloc();

    m_sws = sws_getContext(size.width(), size.height(), AV_PIX_FMT_BGRA, size.width(), size.height(), m_enc->pix_fmt,
                           SWS_BICUBIC | SWS_ACCURATE_RND, nullptr, nullptr, nullptr);
    if (!m_sws) return fail(L("Can't create the color converter.", "색 변환기를 만들 수 없습니다."));
    const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(m_sws, coeffs, 1, coeffs, 0, 0, 1 << 16, 1 << 16);
    m_chosenName = QString::fromLatin1(enc->name);
    return true;
}

bool VideoEncoder::available(Codec codec)
{
    if (codec == Codec::Auto) return true;  // always has a software fallback
    if (codec == Codec::H264Auto || codec == Codec::HevcAuto || codec == Codec::Av1Auto) {
        for (Enc c : candidates(codec, true))
            if (canOpen(c)) return true;
        return false;
    }
    return canOpen(codec);
}

QString VideoEncoder::name(Codec codec)
{
    switch (codec) {
    case Codec::Auto: return QStringLiteral("Auto");
    case Codec::H264Auto: return QStringLiteral("H.264 (auto)");
    case Codec::HevcAuto: return QStringLiteral("H.265 / HEVC (auto)");
    case Codec::Av1Auto: return QStringLiteral("AV1 (auto)");
    default: {
        const char* n = encoderName(codec);
        return n ? QString::fromLatin1(n) : QString();
    }
    }
}

bool VideoEncoder::write(const QImage& image, QString* error)
{
    QImage img = image;
    if (img.format() != QImage::Format_RGB32 && img.format() != QImage::Format_ARGB32)
        img = img.convertToFormat(QImage::Format_RGB32);
    if (img.size() != QSize(m_enc->width, m_enc->height))
        img = img.scaled(m_enc->width, m_enc->height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    av_frame_make_writable(m_frame);
    const uint8_t* src[4] = { img.constBits(), nullptr, nullptr, nullptr };
    const int srcStride[4] = { int(img.bytesPerLine()), 0, 0, 0 };
    sws_scale(m_sws, src, srcStride, 0, img.height(), m_frame->data, m_frame->linesize);
    m_frame->pts = m_pts++;

    int r = avcodec_send_frame(m_enc, m_frame);
    for (int tries = 0; r == AVERROR(EAGAIN) && tries < 5000; ++tries) {
        // Asynchronous encoders (Android MediaCodec) take new input only after output was collected.
        if (!drain(m_enc, m_st, error)) return false;
        r = avcodec_send_frame(m_enc, m_frame);
        if (r == AVERROR(EAGAIN)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (r < 0) {
        if (error) *error = L("Encoding failed: %1", "인코딩 실패: %1").arg(avError(r));
        return false;
    }
    return drain(m_enc, m_st, error);
}

bool VideoEncoder::drain(AVCodecContext* enc, AVStream* st, QString* error)
{
    for (;;) {
        const int r = avcodec_receive_packet(enc, m_pkt);
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
        if (r < 0) {
            if (error) *error = L("Encoding failed: %1", "인코딩 실패: %1").arg(avError(r));
            return false;
        }
        av_packet_rescale_ts(m_pkt, enc->time_base, st->time_base);
        m_pkt->stream_index = st->index;
        const int w = av_interleaved_write_frame(m_oc, m_pkt);
        if (w < 0) {
            if (error) *error = L("Write failed: %1", "파일 쓰기 실패: %1").arg(avError(w));
            return false;
        }
    }
}

bool VideoEncoder::flush(AVCodecContext* enc, AVStream* st, QString* error)
{
    // After the end-of-stream frame every packet comes out, then EOF. An asynchronous encoder
    // may answer "not yet" (EAGAIN) in between, so wait for it instead of dropping the tail.
    for (int tries = 0; tries < 5000; ++tries) {
        const int r = avcodec_receive_packet(enc, m_pkt);
        if (r == AVERROR_EOF) return true;
        if (r == AVERROR(EAGAIN)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        if (r < 0) {
            if (error) *error = L("Encoding failed: %1", "인코딩 실패: %1").arg(avError(r));
            return false;
        }
        av_packet_rescale_ts(m_pkt, enc->time_base, st->time_base);
        m_pkt->stream_index = st->index;
        const int w = av_interleaved_write_frame(m_oc, m_pkt);
        if (w < 0) {
            if (error) *error = L("Write failed: %1", "파일 쓰기 실패: %1").arg(avError(w));
            return false;
        }
    }
    return true;
}

bool VideoEncoder::writeAudio(const int16_t* data, int frames, QString* error)
{
    if (!m_aenc) return true;
    m_apending.insert(m_apending.end(), data, data + size_t(frames) * 2);
    return encodeAudio(false, error);
}

bool VideoEncoder::encodeAudio(bool flush, QString* error)
{
    const int n = m_aframe->nb_samples;
    while (m_apending.size() >= size_t(n) * 2 || (flush && !m_apending.empty())) {
        if (m_apending.size() < size_t(n) * 2) m_apending.resize(size_t(n) * 2, 0);  // pad the last frame with silence
        av_frame_make_writable(m_aframe);
        const int16_t* s = m_apending.data();
        if (m_aenc->sample_fmt == AV_SAMPLE_FMT_FLTP) {
            auto* l = reinterpret_cast<float*>(m_aframe->data[0]);
            auto* r = reinterpret_cast<float*>(m_aframe->data[1]);
            for (int i = 0; i < n; ++i) {
                l[i] = s[i * 2] / 32768.0f;
                r[i] = s[i * 2 + 1] / 32768.0f;
            }
        } else {
            std::memcpy(m_aframe->data[0], s, size_t(n) * 4);
        }
        m_aframe->pts = m_apts;
        m_apts += n;
        m_apending.erase(m_apending.begin(), m_apending.begin() + size_t(n) * 2);
        const int r = avcodec_send_frame(m_aenc, m_aframe);
        if (r < 0) {
            if (error) *error = L("Audio encoding failed: %1", "오디오 인코딩 실패: %1").arg(avError(r));
            return false;
        }
        if (!drain(m_aenc, m_ast, error)) return false;
    }
    return true;
}

bool VideoEncoder::finish(QString* error)
{
    if (!m_enc) return false;
    avcodec_send_frame(m_enc, nullptr);
    bool ok = flush(m_enc, m_st, error);
    if (m_aenc) {
        ok = encodeAudio(true, error) && ok;
        avcodec_send_frame(m_aenc, nullptr);
        ok = flush(m_aenc, m_ast, error) && ok;
    }
    if (m_headerWritten) av_write_trailer(m_oc);
    cleanup();
    return ok;
}
