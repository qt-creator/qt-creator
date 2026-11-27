// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "simulator_test.h"

#include "devicechrome.h"
#include "simulatordevice.h"

#include <utils/filepath.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPdfWriter>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

using namespace Utils;

namespace Ios::Internal {

// A device chrome bundle written from scratch, with every part a plain colored PDF.
class ChromeBundle
{
public:
    ChromeBundle() { QVERIFY(m_dir.isValid()); }

    FilePath resources() const { return FilePath::fromString(m_dir.path()); }

    void addPart(const QString &name, const QSizeF &size, const QColor &color) const
    {
        QPdfWriter writer(m_dir.filePath(name + ".pdf"));
        writer.setPageSize(QPageSize(size, QPageSize::Point, {}, QPageSize::ExactMatch));
        writer.setPageMargins({}, QPageLayout::Point);
        QPainter painter(&writer);
        painter.fillRect(painter.window(), color);
    }

    // Edge slices are one point across, like the ones Xcode ships for phones.
    void addFrame(const QColor &color, qreal edgeThickness = 1) const
    {
        for (const char *corner : {"TL", "TR", "BL", "BR"})
            addPart(QString::fromLatin1(corner), {20, 20}, color);
        addPart("T", {edgeThickness, 20}, color);
        addPart("B", {edgeThickness, 20}, color);
        addPart("L", {20, edgeThickness}, color);
        addPart("R", {20, edgeThickness}, color);
    }

    void writeChrome(const QJsonObject &extraImages, const QJsonArray &inputs = {}) const
    {
        QJsonObject images{{"topLeft", "TL"}, {"top", "T"}, {"topRight", "TR"},
                           {"right", "R"}, {"bottomRight", "BR"}, {"bottom", "B"},
                           {"bottomLeft", "BL"}, {"left", "L"}};
        for (auto it = extraImages.begin(); it != extraImages.end(); ++it)
            images.insert(it.key(), it.value());
        const QJsonObject root{{"identifier", "test.chrome"}, {"images", images},
                               {"inputs", inputs}};
        QFile file(m_dir.filePath("chrome.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(root).toJson());
    }

private:
    QTemporaryDir m_dir;
};

static QJsonObject margins(int left, int top, int right, int bottom)
{
    return {{"left", left}, {"top", top}, {"right", right}, {"bottom", bottom}};
}

static QJsonObject sizing(int left, int top, int right, int bottom)
{
    return {{"leftWidth", left}, {"topHeight", top}, {"rightWidth", right},
            {"bottomHeight", bottom}};
}

static QJsonObject button(const QString &name, const QString &image, const QString &anchor,
                          const QString &align, int x, int y)
{
    return {{"name", name}, {"type", "button"}, {"image", image}, {"anchor", anchor},
            {"align", align}, {"usagePage", 12}, {"usage", 233},
            {"offsets", QJsonObject{{"normal", QJsonObject{{"x", x}, {"y", y}}}}}};
}

static bool isColor(const QImage &image, const QPoint &pos, Qt::GlobalColor expected)
{
    const QColor actual = image.pixelColor(pos);
    const QColor wanted(expected);
    return qAbs(actual.red() - wanted.red()) < 40 && qAbs(actual.green() - wanted.green()) < 40
           && qAbs(actual.blue() - wanted.blue()) < 40 && actual.alpha() > 200;
}

class SimulatorTest final : public QObject
{
    Q_OBJECT

private slots:
    void testOrientationFromInterface_data();
    void testOrientationFromInterface();

    void testChromeLayout();
    void testChromeAcceptsTwoPointEdges();
    void testChromeButtonPlacement();
    void testChromeDrawsCompositeForPlaceholderSlices();
    void testChromePrefersSlicesOverComposite();
    void testChromeWithoutUsableSlicesOrComposite();
};

void SimulatorTest::testOrientationFromInterface_data()
{
    QTest::addColumn<uint>("interfaceOrientation");
    QTest::addColumn<DeviceOrientation>("deviceOrientation");

    // A device turned to the left shows its interface turned to the right.
    QTest::newRow("unknown") << 0u << DeviceOrientation::Portrait;
    QTest::newRow("portrait") << 1u << DeviceOrientation::Portrait;
    QTest::newRow("upside down") << 2u << DeviceOrientation::PortraitUpsideDown;
    QTest::newRow("interface right") << 3u << DeviceOrientation::LandscapeRight;
    QTest::newRow("interface left") << 4u << DeviceOrientation::LandscapeLeft;
    QTest::newRow("out of range") << 9u << DeviceOrientation::Portrait;
}

void SimulatorTest::testOrientationFromInterface()
{
    QFETCH(uint, interfaceOrientation);
    QFETCH(DeviceOrientation, deviceOrientation);

    QCOMPARE(deviceOrientationForInterface(interfaceOrientation), deviceOrientation);
}

void SimulatorTest::testChromeLayout()
{
    ChromeBundle bundle;
    bundle.addFrame(Qt::blue);
    bundle.writeChrome({{"sizing", sizing(5, 6, 7, 8)}, {"devicePadding", margins(3, 1, 4, 2)}});

    const std::optional<DeviceChrome> chrome = DeviceChrome::load(bundle.resources());
    QVERIFY(chrome);
    // The body is the screen plus the sizing, the canvas the body plus the padding.
    QCOMPARE(chrome->canvasSize({100, 200}), QSizeF(3 + 5 + 100 + 7 + 4, 1 + 6 + 200 + 8 + 2));
    QCOMPARE(chrome->screenRect({100, 200}), QRectF(3 + 5, 1 + 6, 100, 200));
}

void SimulatorTest::testChromeAcceptsTwoPointEdges()
{
    // iPad bundles have edge slices two points across.
    ChromeBundle bundle;
    bundle.addFrame(Qt::blue, 2);
    bundle.writeChrome({{"sizing", sizing(5, 5, 5, 5)}});

    QVERIFY(DeviceChrome::load(bundle.resources()));
}

void SimulatorTest::testChromeButtonPlacement()
{
    ChromeBundle bundle;
    bundle.addFrame(Qt::blue);
    bundle.addPart("V", {6, 20}, Qt::green);
    bundle.addPart("P", {6, 40}, Qt::green);
    bundle.addPart("H", {30, 5}, Qt::green);
    bundle.writeChrome({{"sizing", sizing(5, 6, 7, 8)}, {"devicePadding", margins(3, 0, 4, 0)}},
                       {button("volume", "V", "left", "leading", 4, 30),
                        button("power", "P", "right", "trailing", -2, -10),
                        button("home", "H", "top", "center", 0, 2)});

    const std::optional<DeviceChrome> chrome = DeviceChrome::load(bundle.resources());
    QVERIFY(chrome);
    const QSizeF screen(100, 200);
    // The body spans x 3..115 and y 0..214.
    // Left, leading: x = 3 - 6 + 4 = 1, y = 0 + 30, so 1..7 by 30..50.
    const int volume = chrome->buttonIndex("volume");
    QCOMPARE(chrome->buttonAt(screen, {4, 40}), volume);
    QCOMPARE(chrome->buttonAt(screen, {4, 29}), -1);
    QCOMPARE(chrome->buttonAt(screen, {0.5, 40}), -1);
    // Right, trailing: x = 115 - 2 = 113, y = 214 - 40 - 10 = 164, so 113..119 by 164..204.
    const int power = chrome->buttonIndex("power");
    QCOMPARE(chrome->buttonAt(screen, {116, 184}), power);
    QCOMPARE(chrome->buttonAt(screen, {116, 205}), -1);
    // Top, centered: x = (3 + 115 - 30) / 2 = 44, y = 0 - 5 + 2 = -3, so 44..74 by -3..2.
    const int home = chrome->buttonIndex("home");
    QCOMPARE(chrome->buttonAt(screen, {59, 0}), home);
    QCOMPARE(chrome->buttonAt(screen, {43, 0}), -1);
    QVERIFY(volume >= 0 && power >= 0 && home >= 0);
}

void SimulatorTest::testChromeDrawsCompositeForPlaceholderSlices()
{
    // Like the foldable bundles: every slice is the same placeholder page.
    ChromeBundle bundle;
    for (const char *part : {"TL", "T", "TR", "R", "BR", "B", "BL", "L"})
        bundle.addPart(QString::fromLatin1(part), {118, 64}, Qt::blue);
    bundle.addPart("C", {110, 210}, Qt::red);
    bundle.writeChrome({{"composite", "C"}, {"sizing", sizing(5, 5, 5, 5)}});

    const std::optional<DeviceChrome> chrome = DeviceChrome::load(bundle.resources());
    QVERIFY(chrome);
    const QImage image = chrome->render({100, 200}, {220, 420}, {});
    // Inside the left border, halfway down.
    QVERIFY(isColor(image, {4, 210}, Qt::red));
}

void SimulatorTest::testChromePrefersSlicesOverComposite()
{
    ChromeBundle bundle;
    bundle.addFrame(Qt::blue);
    bundle.addPart("C", {110, 210}, Qt::red);
    bundle.writeChrome({{"composite", "C"}, {"sizing", sizing(5, 5, 5, 5)}});

    const std::optional<DeviceChrome> chrome = DeviceChrome::load(bundle.resources());
    QVERIFY(chrome);
    const QImage image = chrome->render({100, 200}, {220, 420}, {});
    QVERIFY(isColor(image, {4, 210}, Qt::blue));
}

void SimulatorTest::testChromeWithoutUsableSlicesOrComposite()
{
    ChromeBundle bundle;
    for (const char *part : {"TL", "T", "TR", "R", "BR", "B", "BL", "L"})
        bundle.addPart(QString::fromLatin1(part), {118, 64}, Qt::blue);
    bundle.writeChrome({{"sizing", sizing(5, 5, 5, 5)}});

    QVERIFY(!DeviceChrome::load(bundle.resources()));
}

QObject *createSimulatorTest()
{
    return new SimulatorTest;
}

} // Ios::Internal

#include "simulator_test.moc"
