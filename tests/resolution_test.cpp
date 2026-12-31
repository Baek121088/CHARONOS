// Regression checks for the playback resolution selector: only genuine downsample steps are
// offered, and the output picture keeps the source aspect ratio at every supported height.
#include "ui/PlaybackResolution.h"

#include <QCoreApplication>
#include <QList>
#include <QString>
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

    CHECK(PlaybackResolution::available(2160) == QList<int>({ 1440, 1080, 720, 480, 360 }));
    CHECK(PlaybackResolution::available(1080) == QList<int>({ 720, 480, 360 }));
    CHECK(PlaybackResolution::available(720) == QList<int>({ 480, 360 }));
    CHECK(PlaybackResolution::available(360).isEmpty());
    CHECK(PlaybackResolution::available(0).isEmpty());

    // Toolbar label comes from the original media height, never from the viewport or the
    // selected downsample step. Unusual aspect ratios keep their exact height.
    CHECK(PlaybackResolution::sourceLabel(QSize(1280, 720)) == QStringLiteral("720p"));
    CHECK(PlaybackResolution::sourceLabel(QSize(1920, 1080)) == QStringLiteral("1080p"));
    CHECK(PlaybackResolution::sourceLabel(QSize(2560, 1440)) == QStringLiteral("1440p"));
    CHECK(PlaybackResolution::sourceLabel(QSize(3840, 2160)) == QStringLiteral("2160p"));
    CHECK(PlaybackResolution::sourceLabel(QSize(2560, 1600)) == QStringLiteral("1600p"));
    CHECK(PlaybackResolution::sourceLabel(QSize(1080, 1920)) == QStringLiteral("1920p"));
    CHECK(PlaybackResolution::sourceLabel(QSize(1440, 1088)) == QStringLiteral("1088p"));
    CHECK(PlaybackResolution::sourceLabel(QSize()) == QStringLiteral("Unknown"));
    CHECK(PlaybackResolution::sourceLabel(QSize(1920, 0)) == QStringLiteral("Unknown"));
    CHECK(PlaybackResolution::stepLabel(720) == QStringLiteral("720p"));

    // Switching videos: an unsupported selection falls back to Source, and Source is restored
    // explicitly by choosing 0 (as the menu's "Original / Source" action does).
    int selected = 720;
    CHECK(PlaybackResolution::clampSelection(selected, 1080) == 720);
    selected = PlaybackResolution::clampSelection(selected, 480);
    CHECK(selected == 0);
    selected = PlaybackResolution::clampSelection(selected, 1080);
    CHECK(selected == 0);
    CHECK(PlaybackResolution::clampSelection(720, 0) == 0);

    // Original / Source and unsupported (upscaling) heights keep the native picture.
    CHECK(PlaybackResolution::outputSize(QSize(1920, 1080), 0) == QSize(1920, 1080));
    CHECK(PlaybackResolution::outputSize(QSize(1920, 1080), 1080) == QSize(1920, 1080));
    CHECK(PlaybackResolution::outputSize(QSize(1920, 1080), 2160) == QSize(1920, 1080));

    // Landscape: 16:9 and 4:3.
    CHECK(PlaybackResolution::outputSize(QSize(1920, 1080), 720) == QSize(1280, 720));
    CHECK(PlaybackResolution::outputSize(QSize(1440, 1080), 720) == QSize(960, 720));
    CHECK(PlaybackResolution::outputSize(QSize(1280, 720), 480) == QSize(852, 480));

    // Portrait and unusual aspect ratios: aspect is preserved, width stays even.
    CHECK(PlaybackResolution::outputSize(QSize(1080, 1920), 720) == QSize(404, 720));
    CHECK(PlaybackResolution::outputSize(QSize(600, 480), 360) == QSize(450, 360));

    std::printf("resolution_test: %s (%d failure(s))\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
