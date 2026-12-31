// Phase-3 I9: trimming a clip must clamp its fades to the new length (no invalid std::clamp
// range and no over-100% audio envelope).
#include "model/TimelineModel.h"

#include <QCoreApplication>

#include <cstdio>

static int g_fail = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    tl::LengthFn len = [](const QString&) { return SourceTiming(10); };

    TimelineClip c;
    c.uid = QStringLiteral("clip");
    c.sourceId = QStringLiteral("source");
    c.kind = TimelineClip::Kind::Audio;
    c.track = 0;
    c.start = 0;
    c.in = 0;
    c.out = 9;
    c.fadeIn = 8;
    c.fadeOut = 8;
    TimelineDoc doc;
    doc.clips << c;

    tl::normalize(doc, len);
    CHECK(doc.clips.size() == 1);
    if (doc.clips.size() == 1) {
        const TimelineClip& x = doc.clips[0];
        std::printf("I9 normalize: in=%d out=%d fades=%d+%d (count %lld)\n", x.in, x.out, x.fadeIn, x.fadeOut,
                    (long long)tl::span(x, len).count);
        CHECK(x.fadeIn >= 0 && x.fadeOut >= 0);
        CHECK(int64_t(x.fadeIn) + x.fadeOut <= tl::span(x, len).count);
    }

    // Trim the tail down to 4 frames while both fades are 4: normalize must clamp.
    doc.clips[0].fadeIn = 4;
    doc.clips[0].fadeOut = 4;
    CHECK(tl::trim(doc, { doc.clips[0].uid }, +1, -6, false, len));
    tl::normalize(doc, len);
    if (doc.clips.size() == 1) {
        const TimelineClip& x = doc.clips[0];
        const int64_t count = tl::span(x, len).count;
        std::printf("I9 trim: count=%lld fades=%d+%d\n", (long long)count, x.fadeIn, x.fadeOut);
        CHECK(x.fadeIn >= 0 && x.fadeOut >= 0);
        CHECK(int64_t(x.fadeIn) + x.fadeOut <= count);
    }

    std::printf("timeline_fade_test: %s (%d failure(s))\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
