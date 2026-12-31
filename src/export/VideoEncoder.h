#pragma once

#include <QImage>
#include <QString>

#include <cstdint>
#include <vector>

struct AVFormatContext;
struct AVCodecContext;
struct AVStream;
struct AVFrame;
struct AVPacket;
struct SwsContext;

// Writes RGB32 QImages to a video file through libavcodec/libavformat.
class VideoEncoder {
public:
    // Auto/family values resolve at open() time (hardware first, then software); the explicit
    // values force one encoder and fall back only if it cannot be opened.
    enum class Codec {
        Auto,
        H264Auto,
        HevcAuto,
        Av1Auto,
        H264,
        H264Nvenc,
        H264Qsv,
        H264Amf,
        HevcNvenc,
        HevcQsv,
        HevcAmf,
        HevcSw,
        Av1Nvenc,
        Av1Qsv,
        Av1Amf,
        Av1Svt,
        ProRes422HQ
    };

    ~VideoEncoder();
    // withAudio adds a 48 kHz stereo track: AAC in MP4, 16-bit PCM in MOV (ProRes).
    // hardware=false keeps Auto/family requests on software encoders; explicit encoders are
    // still attempted as asked.
    bool open(const QString& path, Codec codec, QSize size, double fps, bool withAudio, QString* error,
              bool hardware = true);
    bool writeAudio(const int16_t* interleavedStereo, int frames, QString* error);
    bool write(const QImage& rgb32, QString* error);
    bool finish(QString* error);

    // True when this codec (or, for Auto/family, any of its candidates) can be opened on this
    // machine. Probed once per process and cached.
    static bool available(Codec codec);
    static QString name(Codec codec);

    // The concrete FFmpeg encoder chosen by the last successful open (e.g. "av1_nvenc").
    QString chosenName() const { return m_chosenName; }
    // True when the request was a specific family and the chosen encoder is a different family.
    bool fallbackUsed() const { return m_fallbackUsed; }

    // Even dimensions required by 4:2:0 encoders.
    static QSize alignedSize(QSize s) { return QSize(std::max(2, s.width() & ~1), std::max(2, s.height() & ~1)); }

private:
    bool openOne(const QString& path, Codec codec, QSize size, double fps, bool withAudio, QString* error);
    bool drain(AVCodecContext* enc, AVStream* st, QString* error);
    bool flush(AVCodecContext* enc, AVStream* st, QString* error);  // after end of stream: until EOF
    bool encodeAudio(bool flush, QString* error);
    void cleanup();

    AVFormatContext* m_oc = nullptr;
    AVCodecContext* m_enc = nullptr;
    AVStream* m_st = nullptr;
    AVFrame* m_frame = nullptr;
    AVPacket* m_pkt = nullptr;
    SwsContext* m_sws = nullptr;
    int64_t m_pts = 0;
    AVCodecContext* m_aenc = nullptr;
    AVStream* m_ast = nullptr;
    AVFrame* m_aframe = nullptr;
    std::vector<int16_t> m_apending;  // interleaved stereo waiting for a full codec frame
    int64_t m_apts = 0;
    bool m_headerWritten = false;
    QString m_chosenName;
    bool m_fallbackUsed = false;
};
