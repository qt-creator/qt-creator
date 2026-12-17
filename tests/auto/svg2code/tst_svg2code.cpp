// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "codegenerator.h"
#include "drawingfeatures.h" // Written by svg2code at build time, from SVG_FILE

#include <QDir>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>
#include <QTest>

#include <functional>

using namespace Qt::StringLiterals;

// Paints with antialiasing on a transparent image of size, in device independent pixels
static QImage paintImage(QSize size, const std::function<void(QPainter *)> &draw,
                         qreal devicePixelRatio = 1)
{
    QImage image(size * devicePixelRatio, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(devicePixelRatio);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    draw(&painter);
    painter.end();
    return image;
}

// Counts the pixels of which a color channel differs by more than tolerance
static qsizetype countDifferentPixels(const QImage &a, const QImage &b, int tolerance)
{
    qsizetype count = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb pa = a.pixel(x, y);
            const QRgb pb = b.pixel(x, y);
            if (qAbs(qRed(pa) - qRed(pb)) > tolerance || qAbs(qGreen(pa) - qGreen(pb)) > tolerance
                || qAbs(qBlue(pa) - qBlue(pb)) > tolerance
                || qAbs(qAlpha(pa) - qAlpha(pb)) > tolerance) {
                ++count;
            }
        }
    }
    return count;
}

// Returns an empty string if no color channel of any pixel differs by more than tolerance.
// Otherwise returns how many pixels differ and the full paths of the images, after saving them
// as <name>-actual.png and <name>-expected.png in the working directory for inspection.
static QString compareImages(const QImage &actual, const QImage &expected, int tolerance,
                             const QString &name)
{
    if (actual.size() != expected.size())
        return u"The images differ in size."_s;

    // Guards against passing because neither image shows anything
    if (expected == paintImage(expected.size(), [](QPainter *) {}))
        return u"The expected image is blank."_s;

    const qsizetype differentPixels = countDifferentPixels(actual, expected, tolerance);
    if (differentPixels == 0)
        return {};

    const QString actualPath = QDir::current().absoluteFilePath(name + u"-actual.png"_s);
    const QString expectedPath = QDir::current().absoluteFilePath(name + u"-expected.png"_s);
    actual.save(actualPath);
    expected.save(expectedPath);
    return u"%1 of %2 pixels differ. Compare `%3` with `%4`."_s
        .arg(differentPixels)
        .arg(qsizetype(expected.width()) * expected.height())
        .arg(QDir::toNativeSeparators(actualPath), QDir::toNativeSeparators(expectedPath));
}

// Paints SVG elements with the code that svg2code generated, and compares the result with
// QtSvg's rendering of the same elements
class tst_Svg2Code : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void ids();
    void size_data();
    void size();
    void unknownId();
    void paint_data();
    void paint();
    void paintTinted_data();
    void paintTinted();
    void emptyTarget_data();
    void emptyTarget();
    void thinStrokes_data();
    void thinStrokes();
    void unsupportedFeatures_data();
    void unsupportedFeatures();
    void unsupportedIds_data();
    void unsupportedIds();
    void licenseLines_data();
    void licenseLines();

private:
    QSvgRenderer m_svg;
};

void tst_Svg2Code::initTestCase()
{
    QVERIFY(m_svg.load(QString::fromUtf8(SVG_FILE)));
    // Like the generated paint(), scale elements to the target without keeping the aspect ratio
    m_svg.setAspectRatioMode(Qt::IgnoreAspectRatio);
}

void tst_Svg2Code::ids()
{
    // Sorted
    const QStringList ids
        = u"fillrules mask mirrored opacity rotated stretched strokes thinstrokes"_s.split(u' ');
    QCOMPARE(DrawingFeatures::ids(), ids);
}

void tst_Svg2Code::size_data()
{
    QTest::addColumn<QString>("id");
    for (const QString &id : DrawingFeatures::ids())
        QTest::newRow(qPrintable(id)) << id;
}

void tst_Svg2Code::size()
{
    QFETCH(QString, id);
    QVERIFY(DrawingFeatures::contains(id));
    QCOMPARE(DrawingFeatures::size(id), m_svg.boundsOnElement(id).size());
}

void tst_Svg2Code::unknownId()
{
    const QString id = u"unknown"_s;
    QVERIFY(!DrawingFeatures::contains(id));
    QVERIFY(!DrawingFeatures::size(id).isValid());
    const QSize imageSize(10, 10);
    const QRectF target(QPointF(), imageSize);
    const QImage blank = paintImage(imageSize, [](QPainter *) {});
    QCOMPARE(paintImage(imageSize, [&](QPainter *p) { DrawingFeatures::paint(p, id, target); }),
             blank);
    QCOMPARE(paintImage(imageSize,
                        [&](QPainter *p) { DrawingFeatures::paint(p, id, target, Qt::black); }),
             blank);
}

// Like size_data(), and with the opacity of the painter and the device pixel ratio of the image
void tst_Svg2Code::paint_data()
{
    QTest::addColumn<QString>("id");
    QTest::addColumn<qreal>("opacity");
    QTest::addColumn<qreal>("devicePixelRatio");
    for (const QString &id : DrawingFeatures::ids())
        QTest::newRow(qPrintable(id)) << id << 1.0 << 1.0;
    // The generated code keeps the painter's opacity, or multiplies it by its own. With a
    // translucent painter, it paints on a layer.
    QTest::newRow("opacity-at-half-opacity") << u"opacity"_s << 0.5 << 1.0;
    QTest::newRow("mask-at-half-opacity") << u"mask"_s << 0.5 << 1.0;
    QTest::newRow("strokes-at-2x") << u"strokes"_s << 1.0 << 2.0;
    QTest::newRow("mask-at-half-opacity-at-2x") << u"mask"_s << 0.5 << 2.0;
}

void tst_Svg2Code::paint()
{
    QFETCH(QString, id);
    QFETCH(qreal, opacity);
    QFETCH(qreal, devicePixelRatio);

    // Offset and scaled non-uniformly, to also test the mapping to the target rectangle
    const QSize imageSize(220, 180);
    const QRectF target(10, 20, 200, 150);
    // The generated code draws exactly like QtSvg
    const int tolerance = 0;

    // QtSvg draws on layers at a device pixel ratio of 1. Like the generated code at higher
    // ratios, it draws on layers of device pixels when scaled by the ratio instead.
    const QTransform scale = QTransform::fromScale(devicePixelRatio, devicePixelRatio);
    const QImage expected = paintImage(imageSize * devicePixelRatio, [&](QPainter *p) {
        p->setOpacity(opacity);
        m_svg.render(p, id, scale.mapRect(target));
    });
    const QImage actual = paintImage(imageSize, [&](QPainter *p) {
        p->setOpacity(opacity);
        DrawingFeatures::paint(p, id, target);
    }, devicePixelRatio);

    const QString difference = compareImages(actual, expected, tolerance,
                                             QString::fromUtf8(QTest::currentDataTag()));
    QVERIFY2(difference.isEmpty(), qPrintable(difference));
}

// Like paint_data(), with the tint color
void tst_Svg2Code::paintTinted_data()
{
    QTest::addColumn<QString>("id");
    QTest::addColumn<QColor>("color");
    QTest::addColumn<qreal>("opacity");
    QTest::addColumn<qreal>("devicePixelRatio");
    const QColor color(0x21, 0x96, 0xf3);
    // Also elements in other colors than gray, which tint by how dark they are
    for (const QString &id : DrawingFeatures::ids())
        QTest::newRow(qPrintable(id)) << id << color << 1.0 << 1.0;
    // A translucent tint fades the icon as a whole, like a translucent painter
    const QColor translucentColor(0x21, 0x96, 0xf3, 0x80);
    const QString mask = u"mask"_s;
    QTest::newRow("mask-translucent") << mask << translucentColor << 1.0 << 1.0;
    QTest::newRow("mask-at-half-opacity") << mask << color << 0.5 << 1.0;
    QTest::newRow("mask-translucent-at-half-opacity") << mask << translucentColor << 0.5 << 1.0;
    QTest::newRow("mask-at-2x") << mask << color << 1.0 << 2.0;
    QTest::newRow("mask-translucent-at-2x") << mask << translucentColor << 1.0 << 2.0;
}

void tst_Svg2Code::paintTinted()
{
    QFETCH(QString, id);
    QFETCH(QColor, color);
    QFETCH(qreal, opacity);
    QFETCH(qreal, devicePixelRatio);

    const QSize imageSize(220, 180);
    const QRectF target(10, 20, 200, 150);
    const int tolerance = 0;

    // Tints QtSvg's rendering over white by its darkness
    const QSize deviceSize = imageSize * devicePixelRatio;
    const QRectF deviceTarget
        = QTransform::fromScale(devicePixelRatio, devicePixelRatio).mapRect(target);
    QImage mask(deviceSize, QImage::Format_RGB32);
    mask.fill(Qt::white);
    {
        QPainter p(&mask);
        p.setRenderHint(QPainter::Antialiasing);
        m_svg.render(&p, id, deviceTarget);
    }
    QImage tinted(deviceSize, QImage::Format_ARGB32);
    for (int y = 0; y < deviceSize.height(); ++y) {
        for (int x = 0; x < deviceSize.width(); ++x) {
            const int alpha = qRound((255 - qGray(mask.pixel(x, y))) * color.alphaF());
            tinted.setPixel(x, y, qRgba(color.red(), color.green(), color.blue(), alpha));
        }
    }
    const QImage expected = paintImage(deviceSize, [&](QPainter *p) {
        p->setOpacity(opacity);
        // Blends like the generated code
        p->setRenderHint(QPainter::SmoothPixmapTransform);
        p->drawImage(0, 0, tinted.convertToFormat(QImage::Format_ARGB32_Premultiplied));
    });

    const QImage actual = paintImage(imageSize, [&](QPainter *p) {
        p->setOpacity(opacity);
        DrawingFeatures::paint(p, id, target, color);
    }, devicePixelRatio);

    const QString name = u"tinted-"_s + QString::fromUtf8(QTest::currentDataTag());
    const QString difference = compareImages(actual, expected, tolerance, name);
    QVERIFY2(difference.isEmpty(), qPrintable(difference));
}

// The cases that paint on a layer, which is empty for an empty target
void tst_Svg2Code::emptyTarget_data()
{
    QTest::addColumn<QRectF>("target");
    QTest::addColumn<qreal>("opacity");
    QTest::addColumn<bool>("tinted");
    QTest::newRow("empty-at-half-opacity") << QRectF() << 0.5 << false;
    QTest::newRow("empty-tinted") << QRectF() << 1.0 << true;
    QTest::newRow("zero-width-tinted") << QRectF(10, 20, 0, 150) << 1.0 << true;
}

// Paints nothing, without warnings
void tst_Svg2Code::emptyTarget()
{
    QFETCH(QRectF, target);
    QFETCH(qreal, opacity);
    QFETCH(bool, tinted);

    QTest::failOnWarning();
    const QSize imageSize(220, 180);
    const QImage actual = paintImage(imageSize, [&](QPainter *p) {
        p->setOpacity(opacity);
        if (tinted)
            DrawingFeatures::paint(p, u"mask"_s, target, Qt::black);
        else
            DrawingFeatures::paint(p, u"mask"_s, target);
    });
    QCOMPARE(actual, paintImage(imageSize, [](QPainter *) {}));
}

// The cases in which the pen is at most one device pixel wide, on a layer or not
void tst_Svg2Code::thinStrokes_data()
{
    QTest::addColumn<QString>("id");
    QTest::addColumn<qreal>("scale");
    QTest::addColumn<qreal>("opacity");
    QTest::addColumn<bool>("tinted");
    const QString thin = u"thinstrokes"_s;
    QTest::newRow("own-size") << thin << 1.0 << 1.0 << false;
    QTest::newRow("own-size-at-half-opacity") << thin << 1.0 << 0.5 << false;
    QTest::newRow("own-size-tinted") << thin << 1.0 << 1.0 << true;
    QTest::newRow("half-size") << thin << 0.5 << 1.0 << false;
}

// Unlike QtSvg, draws lines of the same width alike in every direction: the drawing of the
// symmetric element is symmetric
void tst_Svg2Code::thinStrokes()
{
    QFETCH(QString, id);
    QFETCH(qreal, scale);
    QFETCH(qreal, opacity);
    QFETCH(bool, tinted);

    const QSizeF size = DrawingFeatures::size(id) * scale;
    const QRectF target(QPointF(), size);
    const QImage actual = paintImage(size.toSize(), [&](QPainter *p) {
        p->setOpacity(opacity);
        if (tinted)
            DrawingFeatures::paint(p, id, target, Qt::black);
        else
            DrawingFeatures::paint(p, id, target);
    });

    QVERIFY(actual != paintImage(size.toSize(), [](QPainter *) {}));
    // QPainter rounds the two halves of the circle slightly differently
    const int tolerance = 1;
    const QString name = u"thin-"_s + QString::fromUtf8(QTest::currentDataTag());
    const QString difference = compareImages(actual, actual.flipped(Qt::Horizontal), tolerance,
                                             name);
    QVERIFY2(difference.isEmpty(), qPrintable(difference));
}

// The contents of an SVG document with the element 'icon', which uses defs, and how the error
// about 'icon' starts, empty if svg2code converts it
void tst_Svg2Code::unsupportedFeatures_data()
{
    QTest::addColumn<QByteArray>("defs");
    QTest::addColumn<QByteArray>("icon");
    QTest::addColumn<QString>("error");

    const QString paint = u"'icon' uses a gradient, pattern or image"_s;
    const QByteArray linearGradient = R"svg(<linearGradient id="gradient">
        <stop offset="0" stop-color="#cc0000"/><stop offset="1" stop-color="#0000cc"/>
        </linearGradient>)svg";
    // Guards against refusing everything
    QTest::newRow("solid") << QByteArray() << QByteArray(R"svg(<rect width="20" height="10"
        style="fill:#cc0000;stroke:#000000"/>)svg") << QString();
    QTest::newRow("gradient-in-bounding-box-units") << linearGradient << QByteArray(R"svg(<rect
        width="20" height="10" style="fill:url(#gradient)"/>)svg") << paint;
    QTest::newRow("gradient-in-user-space") << QByteArray(R"svg(<linearGradient id="gradient"
        gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="20" y2="0">
        <stop offset="0" stop-color="#cc0000"/><stop offset="1" stop-color="#0000cc"/>
        </linearGradient>)svg") << QByteArray(R"svg(<rect width="20" height="10"
        style="fill:url(#gradient)"/>)svg") << paint;
    QTest::newRow("gradient-stroke") << linearGradient << QByteArray(R"svg(<path d="M 0,5 H 20"
        style="fill:none;stroke:url(#gradient);stroke-width:2"/>)svg") << paint;
    QTest::newRow("pattern") << QByteArray(R"svg(<pattern id="pattern" width="4" height="4"
        patternUnits="userSpaceOnUse"><rect width="2" height="2" style="fill:#00cc00"/>
        </pattern>)svg") << QByteArray(R"svg(<rect width="20" height="10"
        style="fill:url(#pattern)"/>)svg") << paint;
    // A white pixel
    const QByteArray image = R"svg(<image width="20" height="10"
        xlink:href="data:image/png;base64,)svg"
                             "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4"
                             "//8/AAX+Av4N70a4AAAAAElFTkSuQmCC\"/>";
    QTest::newRow("image") << QByteArray() << image << paint;
    QTest::newRow("group-opacity") << QByteArray() << QByteArray(R"svg(<g style="opacity:0.5">
        <rect width="12" height="10" style="fill:#cc0000"/>
        <rect x="8" width="12" height="10" style="fill:#0000cc"/></g>)svg") << paint;
    // QtSvg clips the contents of a symbol to its viewBox, here the right half of the circle away
    QTest::newRow("clipped-symbol") << QByteArray(R"svg(<symbol id="symbol" viewBox="0 0 10 10">
        <circle cx="10" cy="5" r="5" style="fill:#cc0000"/></symbol>)svg")
        << QByteArray(R"svg(<use xlink:href="#symbol" width="10" height="10"/>)svg")
        << u"'icon' uses clipping"_s;
    const QString lines = u"'icon' uses lines, polylines or polygons"_s;
    QTest::newRow("line") << QByteArray() << QByteArray(R"svg(<line x1="0" y1="5" x2="20" y2="5"
        style="stroke:#000000"/>)svg") << lines;
    QTest::newRow("polyline") << QByteArray() << QByteArray(R"svg(<polyline
        points="0,0 10,10 20,0" style="fill:none;stroke:#000000"/>)svg") << lines;
    QTest::newRow("polygon") << QByteArray() << QByteArray(R"svg(<polygon
        points="0,0 10,10 20,0" style="fill:#000000"/>)svg") << lines;
    QTest::newRow("text") << QByteArray() << QByteArray(R"svg(<text x="0" y="8"
        style="font-size:8px;fill:#000000">A</text>)svg") << u"'icon' uses text"_s;
    QTest::newRow("dashes") << QByteArray() << QByteArray(R"svg(<path d="M 0,5 H 20"
        style="fill:none;stroke:#000000;stroke-dasharray:4,2"/>)svg") << u"'icon' uses dashes"_s;
    QTest::newRow("non-scaling-stroke") << QByteArray() << QByteArray(R"svg(<path d="M 0,0 L 20,10"
        style="fill:none;stroke:#000000" vector-effect="non-scaling-stroke"/>)svg")
        << u"'icon' uses a stroke that does not scale"_s;
    QTest::newRow("composition-mode") << QByteArray() << QByteArray(R"svg(<rect width="20"
        height="10" style="fill:#cc0000" comp-op="src-in"/>)svg")
        << u"'icon' uses a composition mode"_s;
    QTest::newRow("empty") << QByteArray() << QByteArray()
                           << u"'icon' has no width or no height"_s;
    QTest::newRow("invisible") << QByteArray() << QByteArray(R"svg(<rect width="20" height="10"
        style="fill:none"/>)svg") << u"'icon' draws nothing"_s;
}

// svg2code refuses elements that it cannot draw like QtSvg
void tst_Svg2Code::unsupportedFeatures()
{
    QFETCH(QByteArray, defs);
    QFETCH(QByteArray, icon);
    QFETCH(QString, error);

    const QByteArray document = R"svg(<svg xmlns="http://www.w3.org/2000/svg"
        xmlns:xlink="http://www.w3.org/1999/xlink" width="20" height="10" viewBox="0 0 20 10">
        <defs>)svg" + defs + R"svg(</defs><g id="icon">)svg" + icon + R"svg(</g></svg>)svg";
    QSvgRenderer svg;
    QVERIFY(svg.load(document));
    QVERIFY(svg.elementExists(u"icon"_s));

    const QStringList errors = generateCode(svg, {u"icon"_s}, u"Icons"_s, u"icons.h"_s, {}).errors;
    if (error.isEmpty()) {
        QCOMPARE(errors, QStringList());
    } else {
        QCOMPARE(errors.size(), 1);
        QVERIFY2(errors.constFirst().startsWith(error), qPrintable(errors.constFirst()));
    }
}

// The id as XML attribute value, and as QtSvg reads it
void tst_Svg2Code::unsupportedIds_data()
{
    QTest::addColumn<QByteArray>("xmlId");
    QTest::addColumn<QString>("id");
    QTest::addColumn<bool>("supported");

    // Guards against refusing everything
    QTest::newRow("supported") << QByteArray("Icon_1-a") << u"Icon_1-a"_s << true;
    QTest::newRow("space") << QByteArray("an icon") << u"an icon"_s << false;
    QTest::newRow("quote") << QByteArray("an&quot;icon") << u"an\"icon"_s << false;
    QTest::newRow("non-ascii") << QByteArray("ic&#xF4;ne") << u"ic\u00f4ne"_s << false;
}

// svg2code refuses ids that the generated code cannot have as plain ASCII string literals
void tst_Svg2Code::unsupportedIds()
{
    QFETCH(QByteArray, xmlId);
    QFETCH(QString, id);
    QFETCH(bool, supported);

    const QByteArray document = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="20"
        height="10" viewBox="0 0 20 10"><rect id=")svg" + xmlId + R"svg(" width="20" height="10"
        style="fill:#cc0000"/></svg>)svg";
    QSvgRenderer svg;
    QVERIFY(svg.load(document));
    QVERIFY(svg.elementExists(id));

    const QStringList errors = generateCode(svg, {id}, u"Icons"_s, u"icons.h"_s, {}).errors;
    if (supported) {
        QCOMPARE(errors, QStringList());
    } else {
        QCOMPARE(errors.size(), 1);
        const QString error = u"'%1' has an id with characters other than"_s.arg(id);
        QVERIFY2(errors.constFirst().startsWith(error), qPrintable(errors.constFirst()));
    }
}

void tst_Svg2Code::licenseLines_data()
{
    QTest::addColumn<QByteArray>("document");
    QTest::addColumn<bool>("isXml");
    QTest::addColumn<QStringList>("lines");

    QTest::newRow("none") << QByteArray(R"svg(<?xml version="1.0"?>
        <svg xmlns="http://www.w3.org/2000/svg"/>)svg") << true << QStringList();
    QTest::newRow("copyright-and-spdx") << QByteArray(R"svg(<?xml version="1.0"?>
        <!-- Copyright (C) 2026 Someone
             SPDX-License-Identifier: MIT -->
        <svg xmlns="http://www.w3.org/2000/svg"/>)svg")
        << true
        << QStringList{u"Copyright (C) 2026 Someone"_s, u"SPDX-License-Identifier: MIT"_s};
    QTest::newRow("other-comments") << QByteArray(R"svg(<!-- Created with an editor -->
        <!--
          A drawing.
          Copyright (C) 2026 Someone
        -->
        <svg xmlns="http://www.w3.org/2000/svg"/>)svg")
        << true << QStringList{u"Copyright (C) 2026 Someone"_s};
    QTest::newRow("after-root-element") << QByteArray(R"svg(<svg
        xmlns="http://www.w3.org/2000/svg"><!-- Copyright (C) 2026 Someone --></svg>
        <!-- SPDX-License-Identifier: MIT -->)svg") << true << QStringList();
    // Like QtSvg, ignores namespaces, which editors can leave undeclared
    QTest::newRow("undeclared-prefix") << QByteArray(R"svg(<!-- Copyright (C) 2026 Someone -->
        <svg xmlns="http://www.w3.org/2000/svg" inkscape:version="1.3"/>)svg")
        << true << QStringList{u"Copyright (C) 2026 Someone"_s};
    // The first line of "copyright-and-spdx", gzip-compressed
    QTest::newRow("compressed")
        << QByteArray::fromBase64("H4sIAAAAAAAA/7NR1NVVcM4vqCzKTM8oUdBw1lQwMjAyUwjOz03Nz0tV0NW1"
                                  "47IpLktXqMjNySu2VcooKSmw0tcvLy/XKzfWyy9K1zcyMDDQLy5LV9K34wIA"
                                  "0tmXYU4AAAA=")
        << false << QStringList();
}

// The generated code starts with the license lines of the SVG document
void tst_Svg2Code::licenseLines()
{
    QFETCH(QByteArray, document);
    QFETCH(bool, isXml);
    QFETCH(QStringList, lines);

    QString errorString;
    const std::optional<QStringList> result = ::licenseLines(document, &errorString);
    QCOMPARE(result.has_value(), isXml);
    if (result)
        QCOMPARE(*result, lines);
    else
        QVERIFY(!errorString.isEmpty());
}

QTEST_MAIN(tst_Svg2Code)

#include "tst_svg2code.moc"
