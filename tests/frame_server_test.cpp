// Phase-3 I7/I19: FrameServer must not stall forever on a bad frame, and resizing a mutable
// source must not race with its worker threads.
#include "media/FrameCache.h"
#include "media/FrameServer.h"
#include "media/FrameSource.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QImage>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

static int g_fail = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

struct FailingSource : FrameSource {
    MediaInfo m_info;
    int failAt = 5;
    std::atomic<int> attempts{ 0 };

    explicit FailingSource(int fail) : failAt(fail)
    {
        m_info.width = 64;
        m_info.height = 64;
        m_info.fps = 24;
        m_info.frameCount = 10;
    }
    const MediaInfo& info() const override { return m_info; }
    bool decode(int64_t index, QImage& out, QString* error) override
    {
        if (index == failAt) {
            ++attempts;
            if (error) *error = QStringLiteral("stub failure");
            return false;
        }
        out = QImage(64, 64, QImage::Format_RGB32);
        out.fill(Qt::red);
        return true;
    }
    bool supportsParallelDecode() const override { return false; }
};

struct ResizableSource : FrameSource {
    MediaInfo m_info;
    std::mutex mutex;
    ResizableSource()
    {
        m_info.width = m_info.height = 64;
        m_info.fps = 24;
        m_info.frameCount = 32;
    }
    const MediaInfo& info() const override { return m_info; }
    bool decode(int64_t, QImage& out, QString*) override
    {
        std::lock_guard lock(mutex);
        out = QImage(64, 64, QImage::Format_RGB32);
        out.fill(Qt::blue);
        return true;
    }
    bool setFrameCount(int64_t count) override
    {
        std::lock_guard lock(mutex);
        m_info.frameCount = count;
        return true;
    }
    bool supportsParallelDecode() const override { return false; }
};

static bool waitFor(const std::function<bool()>& done, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // I7: a permanently failing frame is retried a bounded number of times, then replaced by a
    // cached placeholder so playback advances instead of waiting forever.
    {
        auto cache = std::make_shared<FrameCache>();
        cache->setBudget(64LL << 20);
        auto source = std::make_unique<FailingSource>(5);
        FailingSource* stub = source.get();
        FrameServer server(std::move(source), cache, 0);
        std::atomic<int> failures{ 0 };
        QObject::connect(&server, &FrameServer::decodeFailed, &app, [&](qint64, QString) { ++failures; },
                         Qt::DirectConnection);
        server.request(5, false, 0, 9);
        const bool cached = waitFor([&] { return server.isCached(5); }, 6000);
        CHECK(cached);
        CHECK(failures.load() >= 1);
        CHECK(stub->attempts.load() <= 3);
        const auto frame = server.frame(5);
        CHECK(frame && !frame->isNull());
        server.request(6, false, 0, 9);
        CHECK(waitFor([&] { return server.isCached(6); }, 3000));
        std::printf("I7: failures=%d attempts=%d cached=%d\n", failures.load(), stub->attempts.load(), int(cached));
    }

    // I19 smoke: resize a mutable source while its worker runs. A true data-race check needs
    // TSan; without it this only proves the lock discipline does not deadlock/crash.
    {
        auto cache = std::make_shared<FrameCache>();
        cache->setBudget(64LL << 20);
        auto source = std::make_unique<ResizableSource>();
        FrameServer server(std::move(source), cache, int64_t(1) << 32);
        for (int i = 0; i < 3000; ++i) {
            server.setFrameCount(1 + i % 64);
            server.request(i % 64, false, 0, 63);
            if ((i % 50) == 0) QCoreApplication::processEvents();
        }
        QCoreApplication::processEvents();
        const auto count = server.frameCount();
        CHECK(count >= 1);
        std::printf("I19: resize/request smoke done (count=%lld)\n", (long long)count);
    }

    std::printf("frame_server_test: %s (%d failure(s))\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
