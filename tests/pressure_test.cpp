// Renders pressure strokes to a PNG to check the variable-width outline.
//   pressure_test <out.png>
// Security mode (PL-3):
//   pressure_test --security
// Item #29 pen shaping + text background radius:
//   pressure_test --pen [out.png]
#include "model/AnnotationPainter.h"
#include "model/PenShaping.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJsonObject>
#include <QPainter>
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>

static int g_fail = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

static bool isMagenta(const QImage& img)
{
    const QColor c = img.pixelColor(img.width() / 2, img.height() / 2);
    return c.red() > 180 && c.green() < 80 && c.blue() > 180;
}

static QByteArray pngBytes(const QImage& img)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    img.save(&buffer, "PNG");
    return bytes;
}

static void paintImage(const QString& src, QImage& canvas)
{
    canvas.fill(Qt::black);
    QPainter p(&canvas);
    Annotation a;
    a.type = QStringLiteral("image");
    a.src = src;
    a.x = 0;
    a.y = 0;
    a.w = 1;
    a.h = 1;
    a.opacity = 1.0;
    AnnotationPainter::paint(p, a, QSizeF(canvas.width(), canvas.height()), 1.0, false);
    p.end();
}


// Ink coverage of one column of the image (alpha > 0 rows), used to measure stroke width.
static int columnInk(const QImage& img, int x)
{
    int n = 0;
    for (int y = 0; y < img.height(); ++y)
        if (qAlpha(img.pixel(x, y)) > 128) ++n;
    return n;
}

static int runPenChecks(const QString& out)
{
    // --- pressure curve / floor -----------------------------------------------------------------
    PenSettings lin;
    CHECK(PenSettings() == lin.normalized());                      // defaults are already valid
    CHECK(std::abs(PenShaping::shapePressure(0.5f, lin) - 0.5f) < 1e-6);  // default = unchanged
    CHECK(PenShaping::shapePressure(0.0f, lin) == 0.0f);
    PenSettings soft = lin; soft.pressureCurve = PenSettings::Soft;
    PenSettings firm = lin; firm.pressureCurve = PenSettings::Firm;
    CHECK(PenShaping::shapePressure(0.3f, soft) > 0.3f);
    CHECK(PenShaping::shapePressure(0.3f, firm) < 0.3f);
    CHECK(std::abs(PenShaping::shapePressure(1.0f, soft) - 1.0f) < 1e-6);
    CHECK(std::abs(PenShaping::shapePressure(1.0f, firm) - 1.0f) < 1e-6);
    PenSettings floor = lin; floor.minPressure = 40;
    CHECK(std::abs(PenShaping::shapePressure(0.0f, floor) - 0.4f) < 1e-6);
    CHECK(std::abs(PenShaping::shapePressure(1.0f, floor) - 1.0f) < 1e-6);
    PenSettings off = lin; off.usePressure = false;
    CHECK(PenShaping::shapePressure(0.1f, off) == 1.0f);
    CHECK(PenShaping::shapePressure(std::nanf(""), lin) == 1.0f);
    PenSettings wild; wild.minPressure = 900; wild.stabilizer = -5; wild.taper = 77; wild.taperLength = 0; wild.pressureCurve = 9;
    const PenSettings n = wild.normalized();
    CHECK(n.minPressure == 100 && n.stabilizer == 0 && n.taper == PenSettings::TaperEnd && n.taperLength == 1 && n.pressureCurve == PenSettings::Firm);

    // --- stabilizer -------------------------------------------------------------------------------
    CHECK(PenShaping::stabilize(QPointF(0, 0), QPointF(3, 4), 0.0) == QPointF(3, 4));   // off: follows
    CHECK(PenShaping::stabilize(QPointF(0, 0), QPointF(3, 4), 6.0) == QPointF(0, 0));   // inside the string
    {
        const QPointF ink = PenShaping::stabilize(QPointF(0, 0), QPointF(10, 0), 4.0);
        CHECK(std::abs(ink.x() - 6.0) < 1e-9 && std::abs(ink.y()) < 1e-9);               // string stays taut
    }
    CHECK(PenShaping::stringLengthPx(0) == 0.0 && PenShaping::stringLengthPx(100) > 20.0);
    {
        // A jittery horizontal mouse line: with the stabilizer its vertical spread collapses.
        QPointF ink(0, 0);
        double spreadRaw = 0, spreadInk = 0;
        for (int i = 1; i <= 400; ++i) {
            const QPointF raw(i * 1.5, (i % 2 ? 3.0 : -3.0));
            ink = PenShaping::stabilize(ink, raw, PenShaping::stringLengthPx(50));
            if (i > 40) { spreadRaw = std::max(spreadRaw, std::abs(raw.y())); spreadInk = std::max(spreadInk, std::abs(ink.y())); }
        }
        std::printf("stabilizer: raw jitter %.2f px -> ink %.2f px\n", spreadRaw, spreadInk);
        CHECK(spreadInk < spreadRaw * 0.25);
    }

    // --- taper ------------------------------------------------------------------------------------
    const QSizeF media(800, 400);
    auto line = [](const QString& style) {
        Annotation a;
        a.type = QStringLiteral("stroke");
        a.penStyle = style;
        a.color = QColor(255, 255, 255);
        a.size = 16;
        for (int i = 0; i <= 200; ++i) a.points.append(QPointF(0.1 + 0.8 * i / 200.0, 0.5));
        return a;
    };
    PenSettings taper = lin; taper.taper = PenSettings::TaperBoth; taper.taperLength = 6;
    {
        Annotation a = line(QStringLiteral("pen"));
        PenShaping::applyTaper(a, media, lin);
        CHECK(a.pressures.isEmpty());                               // taper off: mouse stroke untouched
        PenShaping::applyTaper(a, media, taper);
        CHECK(a.pressures.size() == a.points.size());
        CHECK(a.pressures.first() < 0.05f && a.pressures.last() < 0.05f);
        CHECK(a.pressures[100] == 1.0f);
        CHECK(a.pressures[10] < a.pressures[20]);                  // grows monotonically into the stroke
        Annotation h = line(QStringLiteral("highlighter"));
        PenShaping::applyTaper(h, media, taper);
        CHECK(h.pressures.isEmpty());                               // highlighter keeps flat tips
        PenSettings startOnly = taper; startOnly.taper = PenSettings::TaperStart;
        Annotation st = line(QStringLiteral("pencil"));
        PenShaping::applyTaper(st, media, startOnly);
        CHECK(st.pressures.first() < 0.05f && st.pressures.last() == 1.0f);
        Annotation dot = line(QStringLiteral("pen"));
        dot.points = { QPointF(0.5, 0.5), QPointF(0.501, 0.5), QPointF(0.502, 0.5) };
        PenShaping::applyTaper(dot, media, taper);
        CHECK(dot.pressures.isEmpty());                             // tiny tick: left alone
        Annotation tablet = line(QStringLiteral("pen"));
        tablet.pressures = QVector<float>(tablet.points.size(), 0.5f);
        PenShaping::applyTaper(tablet, media, taper);
        CHECK(std::abs(tablet.pressures[100] - 0.5f) < 1e-6 && tablet.pressures.first() < 0.03f);
    }
    // Rendered: the tapered end is much thinner than the middle; the untapered one is not.
    QImage img(media.toSize(), QImage::Format_ARGB32_Premultiplied);
    {
        img.fill(Qt::transparent);
        QPainter p(&img);
        Annotation a = line(QStringLiteral("pen"));
        PenShaping::applyTaper(a, media, taper);
        AnnotationPainter::paint(p, a, media, 1.0, false);
        p.end();
        const int mid = columnInk(img, 400), tip = columnInk(img, 84);
        std::printf("taper: middle %d px, near tip %d px\n", mid, tip);
        CHECK(mid >= 14 && tip <= mid / 2);
        img.fill(Qt::transparent);
        QPainter q(&img);
        AnnotationPainter::paint(q, line(QStringLiteral("pen")), media, 1.0, false);
        q.end();
        CHECK(columnInk(img, 84) >= 14);
    }

    // --- text background radius (Item #29 (2)) ----------------------------------------------------
    {
        Annotation t;
        t.type = QStringLiteral("text");
        t.text = QStringLiteral("Radius");
        t.fontSize = 40;
        t.useBg = true;
        t.bgColor = QStringLiteral("#ffffff");
        CHECK(t.bgRadius < 0);                                      // default: automatic
        CHECK(!t.toJson().contains(QStringLiteral("bgRadius")));    // older files stay identical
        CHECK(std::abs(AnnotationPainter::textBackgroundRadius(t, QSizeF(300, 60)) - 5.6) < 1e-9);  // 40 * 0.14
        t.bgRadius = 0;
        CHECK(AnnotationPainter::textBackgroundRadius(t, QSizeF(300, 60)) == 0.0);
        t.bgRadius = 12;
        t.scale = 2;
        CHECK(AnnotationPainter::textBackgroundRadius(t, QSizeF(300, 60)) == 24.0);   // scales with the text
        t.bgRadius = 500;
        CHECK(AnnotationPainter::textBackgroundRadius(t, QSizeF(300, 60)) == 30.0);   // pill at most
        t.scale = 1;
        t.bgRadius = 18;
        const QJsonObject o = t.toJson();
        CHECK(o.value(QStringLiteral("bgRadius")).toDouble() == 18.0);
        const Annotation back = Annotation::fromJson(o);
        CHECK(back.bgRadius == 18.0 && back.extra.isEmpty());
        QJsonObject bad = o;
        bad[QStringLiteral("bgRadius")] = -7;
        CHECK(Annotation::fromJson(bad).bgRadius < 0);
        bad[QStringLiteral("bgRadius")] = 1e30;
        CHECK(Annotation::fromJson(bad).bgRadius == 1000.0);
        bad.remove(QStringLiteral("bgRadius"));
        CHECK(Annotation::fromJson(bad).bgRadius < 0);
        // Rendered: square corners leave the corner pixel inked, a big radius clears it.
        QImage box(400, 200, QImage::Format_ARGB32_Premultiplied);
        auto cornerInked = [&](double radius) {
            box.fill(Qt::transparent);
            Annotation r = t;
            r.x = 0.1; r.y = 0.2;
            r.color = QColor(0, 0, 0, 0);
            r.bgRadius = radius;
            QPainter p(&box);
            AnnotationPainter::paint(p, r, QSizeF(box.size()), 1.0, false);
            p.end();
            const QRectF bg = AnnotationPainter::textBackgroundRect(r, QSizeF(box.size()));
            return qAlpha(box.pixel(int(bg.left()) + 1, int(bg.top()) + 1)) > 128;
        };
        CHECK(cornerInked(0));
        CHECK(!cornerInked(30));
    }

    if (!out.isEmpty()) {
        // Visual sheet: plain / soft / firm pressure, tapered pen, tapered pencil, highlighter.
        img.fill(QColor(40, 40, 38));
        QPainter p(&img);
        const QList<std::pair<PenSettings, QString>> rows = {
            { lin, QStringLiteral("pen") }, { soft, QStringLiteral("pen") }, { firm, QStringLiteral("pen") },
            { taper, QStringLiteral("pen") }, { taper, QStringLiteral("pencil") }, { taper, QStringLiteral("highlighter") } };
        for (int r = 0; r < rows.size(); ++r) {
            Annotation a;
            a.type = QStringLiteral("stroke");
            a.penStyle = rows[r].second;
            a.color = QColor(0xf0, 0xf0, 0xf0);
            a.size = 12;
            for (int i = 0; i <= 160; ++i) {
                const double t = i / 160.0;
                a.points.append(QPointF(0.06 + 0.88 * t, (r + 0.6) / (rows.size() + 0.4) + 0.03 * std::sin(t * 10)));
                a.pressures.append(PenShaping::shapePressure(float(0.15 + 0.85 * std::abs(std::sin(t * M_PI))), rows[r].first));
            }
            PenShaping::applyTaper(a, media, rows[r].first);
            AnnotationPainter::paint(p, a, media, 1.0, false);
        }
        p.end();
        CHECK(img.save(out));
    }
    std::printf("pressure_test pen: %s (%d failure(s))\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char* argv[])
{
    QGuiApplication app(argc, argv);

    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--pen"))
        return runPenChecks(argc >= 3 ? QString::fromLocal8Bit(argv[2]) : QString());

    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--security")) {
        QTemporaryDir tmp;
        CHECK(tmp.isValid());
        QImage magenta(64, 64, QImage::Format_ARGB32);
        magenta.fill(QColor(0xff, 0x00, 0xff));
        const QString outside = tmp.filePath(QStringLiteral("outside.png"));
        CHECK(magenta.save(outside));

        QImage canvas(64, 64, QImage::Format_ARGB32);

        // A filesystem path (outside any project) must never be loaded.
        paintImage(outside, canvas);
        CHECK(!isMagenta(canvas));

        // A small embedded data: URI still renders.
        const QString small = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngBytes(magenta).toBase64());
        paintImage(small, canvas);
        CHECK(isMagenta(canvas));

        // An oversized data: URI is refused (even if it starts with a valid PNG).
        const QString huge = QStringLiteral("data:image/png;base64,")
            + QString::fromLatin1((pngBytes(magenta) + QByteArray(12 * 1024 * 1024, '\0')).toBase64());
        paintImage(huge, canvas);
        CHECK(!isMagenta(canvas));

        // The decoded-image cache is bounded: 300 distinct sources must not grow it forever.
        for (int i = 0; i < 300; ++i) {
            QImage tiny(2, 2, QImage::Format_ARGB32);
            tiny.fill(QColor(i % 256, (i * 7) % 256, (i * 13) % 256));
            paintImage(QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngBytes(tiny).toBase64()), canvas);
        }
        CHECK(AnnotationPainter::cachedImageCount() <= 64);
        std::printf("PL-3 image cache: %d entries\n", AnnotationPainter::cachedImageCount());

        std::printf("pressure_test security: %s (%d failure(s))\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
        return g_fail == 0 ? 0 : 1;
    }

    if (argc < 2) {
        std::printf("usage: pressure_test <out.png> | --security | --pen [out.png]\n");
        return 2;
    }

    const QSizeF media(800, 400);
    QImage img(media.toSize(), QImage::Format_ARGB32_Premultiplied);
    img.fill(QColor(40, 40, 38));
    QPainter p(&img);

    // 1) wave with pressure rising and falling, opaque
    Annotation a;
    a.type = "stroke";
    a.color = QColor(0xe5, 0x48, 0x3e);
    a.size = 18;
    for (int i = 0; i <= 120; ++i) {
        const double t = i / 120.0;
        a.points.append(QPointF(0.05 + 0.9 * t, 0.25 + 0.12 * std::sin(t * 12)));
        a.pressures.append(float(std::sin(t * M_PI)));
    }
    AnnotationPainter::paint(p, a, media, 1.0, false);

    // 2) self-overlapping loop, 50% opacity: overlaps must not get darker
    Annotation b;
    b.type = "stroke";
    b.color = QColor(0x3d, 0x8b, 0xfd);
    b.size = 22;
    b.opacity = 0.5;
    for (int i = 0; i <= 160; ++i) {
        const double t = i / 160.0 * 2 * M_PI;
        b.points.append(QPointF(0.5 + 0.18 * std::sin(t * 1.0), 0.7 + 0.2 * std::sin(t * 2.0)));
        b.pressures.append(float(0.4 + 0.6 * std::abs(std::sin(t * 1.5))));
    }
    AnnotationPainter::paint(p, b, media, 1.0, false);
    p.end();
    return img.save(QString::fromLocal8Bit(argv[1])) ? 0 : 1;
}
