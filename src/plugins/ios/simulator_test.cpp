// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "simulator_test.h"

#include "devicechrome.h"
#include "iosconfigurations.h"
#include "simulatordevice.h"
#include "simulatorkeys.h"
#include "simulatorview.h"

#include <coreplugin/coreconstants.h>
#include <coreplugin/icore.h>
#include <coreplugin/inavigationwidgetfactory.h>
#include <coreplugin/modemanager.h>
#include <coreplugin/navigationwidget.h>

#include <debugger/debuggerconstants.h>

#include <utils/algorithm.h>
#include <utils/detachablewidget.h>
#include <utils/filepath.h>
#include <utils/qtdesignwidgets.h>

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMainWindow>
#include <QPainter>
#include <QPdfWriter>
#include <QPointer>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

using namespace Core;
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
    void testKeyStrokes_data();
    void testKeyStrokes();
    void testKeyStrokesCoverPrintableAscii();
    void testKeyStrokeRejectsOtherCharacters();
    void testKeyNames_data();
    void testKeyNames();

    void testOrientationFromInterface_data();
    void testOrientationFromInterface();
    void testDisplayToNative_data();
    void testDisplayToNative();
    void testTurningKeepsTheDeviceInBounds();

    void testChromeLayout();
    void testChromeAcceptsTwoPointEdges();
    void testChromeButtonPlacement();
    void testChromeDrawsCompositeForPlaceholderSlices();
    void testChromePrefersSlicesOverComposite();
    void testChromeWithoutUsableSlicesOrComposite();

    void testARunReusesTheViewInAWindowOfItsOwn();
    void testARunInAModeWithoutSideBarKeepsTheFocus();
    void testAnUnlistedSimulatorLeavesTheSelectionToTheUser();
    void testTheAppButtonNamesTheAppOfTheXcodeFoundLater();
};

void SimulatorTest::testKeyStrokes_data()
{
    QTest::addColumn<QChar>("character");
    QTest::addColumn<int>("keyCode");
    QTest::addColumn<bool>("shift");

    // Codes from HIToolbox's Events.h (kVK_ANSI_A = 0x00, ...).
    QTest::newRow("a") << QChar('a') << 0x00 << false;
    QTest::newRow("A") << QChar('A') << 0x00 << true;
    QTest::newRow("s") << QChar('s') << 0x01 << false;
    QTest::newRow("z") << QChar('z') << 0x06 << false;
    QTest::newRow("q") << QChar('q') << 0x0C << false;
    QTest::newRow("m") << QChar('m') << 0x2E << false;
    QTest::newRow("1") << QChar('1') << 0x12 << false;
    QTest::newRow("!") << QChar('!') << 0x12 << true;
    QTest::newRow("0") << QChar('0') << 0x1D << false;
    QTest::newRow(")") << QChar(')') << 0x1D << true;
    QTest::newRow("=") << QChar('=') << 0x18 << false;
    QTest::newRow("+") << QChar('+') << 0x18 << true;
    QTest::newRow("-") << QChar('-') << 0x1B << false;
    QTest::newRow("_") << QChar('_') << 0x1B << true;
    QTest::newRow("[") << QChar('[') << 0x21 << false;
    QTest::newRow("}") << QChar('}') << 0x1E << true;
    QTest::newRow("'") << QChar('\'') << 0x27 << false;
    QTest::newRow("\"") << QChar('"') << 0x27 << true;
    QTest::newRow(";") << QChar(';') << 0x29 << false;
    QTest::newRow(":") << QChar(':') << 0x29 << true;
    QTest::newRow("backslash") << QChar('\\') << 0x2A << false;
    QTest::newRow("|") << QChar('|') << 0x2A << true;
    QTest::newRow(",") << QChar(',') << 0x2B << false;
    QTest::newRow("<") << QChar('<') << 0x2B << true;
    QTest::newRow("/") << QChar('/') << 0x2C << false;
    QTest::newRow("?") << QChar('?') << 0x2C << true;
    QTest::newRow(".") << QChar('.') << 0x2F << false;
    QTest::newRow(">") << QChar('>') << 0x2F << true;
    QTest::newRow("`") << QChar('`') << 0x32 << false;
    QTest::newRow("~") << QChar('~') << 0x32 << true;
    QTest::newRow("space") << QChar(' ') << 0x31 << false;
    QTest::newRow("newline") << QChar('\n') << 0x24 << false;
    QTest::newRow("tab") << QChar('\t') << 0x30 << false;
}

void SimulatorTest::testKeyStrokes()
{
    QFETCH(QChar, character);
    QFETCH(int, keyCode);
    QFETCH(bool, shift);

    const std::optional<KeyStroke> stroke = keyStrokeForCharacter(character);
    QVERIFY(stroke);
    QCOMPARE(stroke->keyCode, ushort(keyCode));
    QCOMPARE(stroke->shift, shift);
}

void SimulatorTest::testKeyStrokesCoverPrintableAscii()
{
    QHash<QPair<ushort, bool>, QChar> typedBy;
    for (char c = 0x20; c <= 0x7e; ++c) {
        const std::optional<KeyStroke> stroke = keyStrokeForCharacter(QChar::fromLatin1(c));
        QVERIFY2(stroke, qPrintable(QString("No key for \"%1\"").arg(c)));
        const QPair<ushort, bool> key(stroke->keyCode, stroke->shift);
        QVERIFY2(!typedBy.contains(key),
                 qPrintable(QString("\"%1\" and \"%2\" are typed the same way")
                                .arg(typedBy.value(key))
                                .arg(c)));
        typedBy.insert(key, QChar::fromLatin1(c));
    }
}

void SimulatorTest::testKeyStrokeRejectsOtherCharacters()
{
    QVERIFY(!keyStrokeForCharacter(QChar(0xe9)));  // e with acute accent
    QVERIFY(!keyStrokeForCharacter(QChar(0x20ac))); // euro sign
    QVERIFY(!keyStrokeForCharacter(QChar('\r')));
}

void SimulatorTest::testKeyNames_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<int>("keyCode");

    QTest::newRow("return") << "return" << 0x24;
    QTest::newRow("Return") << "Return" << 0x24;
    QTest::newRow("tab") << "tab" << 0x30;
    QTest::newRow("backspace") << "backspace" << 0x33;
    QTest::newRow("escape") << "escape" << 0x35;
    QTest::newRow("forwarddelete") << "forwarddelete" << 0x75;
    QTest::newRow("home") << "home" << 0x73;
    QTest::newRow("end") << "end" << 0x77;
    QTest::newRow("pageup") << "pageup" << 0x74;
    QTest::newRow("pagedown") << "pagedown" << 0x79;
    QTest::newRow("left") << "left" << 0x7B;
    QTest::newRow("right") << "right" << 0x7C;
    QTest::newRow("down") << "down" << 0x7D;
    QTest::newRow("up") << "up" << 0x7E;
    QTest::newRow("unknown") << "bogus" << -1;
}

void SimulatorTest::testKeyNames()
{
    QFETCH(QString, name);
    QFETCH(int, keyCode);

    const std::optional<ushort> code = keyCodeForName(name);
    if (keyCode < 0) {
        QVERIFY(!code);
        return;
    }
    QVERIFY(code);
    QCOMPARE(*code, ushort(keyCode));
}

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

void SimulatorTest::testDisplayToNative_data()
{
    QTest::addColumn<DeviceOrientation>("orientation");
    QTest::addColumn<QSize>("displaySize");
    QTest::addColumn<QPointF>("display");
    QTest::addColumn<QPointF>("native");

    // A 100 x 200 screen. Turned to the left, the native top right corner is shown
    // top left; turned to the right, the native bottom left corner is.
    QTest::newRow("portrait") << DeviceOrientation::Portrait << QSize(100, 200)
                              << QPointF(10, 20) << QPointF(10, 20);
    QTest::newRow("left, origin") << DeviceOrientation::LandscapeLeft << QSize(200, 100)
                                  << QPointF(0, 0) << QPointF(100, 0);
    QTest::newRow("left") << DeviceOrientation::LandscapeLeft << QSize(200, 100)
                          << QPointF(30, 10) << QPointF(90, 30);
    QTest::newRow("right, origin") << DeviceOrientation::LandscapeRight << QSize(200, 100)
                                   << QPointF(0, 0) << QPointF(0, 200);
    QTest::newRow("right") << DeviceOrientation::LandscapeRight << QSize(200, 100)
                           << QPointF(30, 10) << QPointF(10, 170);
    QTest::newRow("upside down") << DeviceOrientation::PortraitUpsideDown << QSize(100, 200)
                                 << QPointF(10, 20) << QPointF(90, 180);
}

void SimulatorTest::testDisplayToNative()
{
    QFETCH(DeviceOrientation, orientation);
    QFETCH(QSize, displaySize);
    QFETCH(QPointF, display);
    QFETCH(QPointF, native);

    const QTransform transform = displayTransformFor(QSize(100, 200), orientation);
    QCOMPARE(transform.mapRect(QRect(0, 0, 100, 200)).size(), displaySize);
    QCOMPARE(transform.inverted().map(display), native);
}

// A device that turns from landscape to portrait starts at its landscape size, ends at
// its portrait size, and stays within the bounds on the way.
void SimulatorTest::testTurningKeepsTheDeviceInBounds()
{
    const QSizeF bounds(300, 400);
    const QSizeF portrait(200, 400);
    QCOMPARE(turningScale(portrait, bounds, 0), 1.0);
    QCOMPARE(turningScale(portrait, bounds, 90), 0.75);
    QCOMPARE(turningScale(portrait, bounds, -90), 0.75);
    for (qreal degrees = -180; degrees <= 180; degrees += 15) {
        const qreal scale = turningScale(portrait, bounds, degrees);
        const QRectF turned = QTransform().rotate(degrees).scale(scale, scale)
                                  .mapRect(QRectF(QPointF(), portrait));
        QVERIFY2(turned.width() <= bounds.width() + 1e-9
                     && turned.height() <= bounds.height() + 1e-9,
                 qPrintable(QString::number(degrees)));
        QVERIFY(qFuzzyCompare(turned.width(), bounds.width())
                || qFuzzyCompare(turned.height(), bounds.height()));
    }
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

class TestNavigationWidgetFactory final : public INavigationWidgetFactory
{
public:
    TestNavigationWidgetFactory()
    {
        setDisplayName("Test");
        setId("Ios.Test.NavigationView");
    }

private:
    NavigationView createWidget() final { return {new QWidget, {}}; }
};

static QList<SimulatorView *> simulatorViews()
{
    QList<SimulatorView *> views;
    for (QWidget *widget : QApplication::allWidgets()) {
        if (auto view = qobject_cast<SimulatorView *>(widget))
            views.append(view);
    }
    return views;
}

void SimulatorTest::testARunReusesTheViewInAWindowOfItsOwn()
{
    ModeManager::activateMode(Core::Constants::MODE_EDIT);
    const QList<SimulatorView *> before = simulatorViews();
    const auto added = [&before] {
        return Utils::filtered(simulatorViews(),
                               [&before](SimulatorView *v) { return !before.contains(v); });
    };
    const QString udid = "Test.Simulator";

    showIosSimulator(udid);
    QCOMPARE(added().size(), 1);
    const QPointer<SimulatorView> view = added().first();
    QCOMPARE(view->window(), ICore::mainWindow());
    const QPointer<DetachableWidget> sideBarWidget
        = qobject_cast<DetachableWidget *>(view->parentWidget());
    QVERIFY(sideBarWidget);
    const auto closeWindow = qScopeGuard([view] {
        if (view)
            view->window()->close();
    });

    view->popOutButton()->click();
    QVERIFY(view->window() != ICore::mainWindow());

    // The side bar shows another view in place of the one that was popped out.
    const TestNavigationWidgetFactory factory;
    QTRY_VERIFY(NavigationWidget::activateSubWidget(factory.id(), Side::Right));
    QTRY_VERIFY(!sideBarWidget);
    QVERIFY(view);

    showIosSimulator(udid);
    QCOMPARE(added(), QList<SimulatorView *>{view});
}

void SimulatorTest::testARunInAModeWithoutSideBarKeepsTheFocus()
{
    ModeManager::activateMode(Debugger::Constants::MODE_DEBUG);
    QWidget *mainWindow = ICore::mainWindow();
    mainWindow->activateWindow();
    QTRY_COMPARE(QApplication::activeWindow(), mainWindow);
    const QList<SimulatorView *> before = simulatorViews();
    const auto added = [&before] {
        return Utils::filtered(simulatorViews(),
                               [&before](SimulatorView *v) { return !before.contains(v); });
    };
    const QString udid = "Test.Simulator";

    showIosSimulator(udid);
    QCOMPARE(added().size(), 1);
    const QPointer<SimulatorView> view = added().first();
    const auto closeWindow = qScopeGuard([view] {
        if (view)
            view->window()->close();
    });
    QVERIFY(view->window() != mainWindow);
    QVERIFY(QTest::qWaitForWindowExposed(view->window()));
    const bool mainWindowStayedActive = QApplication::activeWindow() == mainWindow;

    showIosSimulator(udid);
    QCOMPARE(added(), QList<SimulatorView *>{view});

    view->window()->close();
    QTRY_VERIFY(!view);

    if (QGuiApplication::platformName() == "offscreen")
        QSKIP("The offscreen platform activates every window that it shows.");
    QVERIFY(mainWindowStayedActive);
}

void SimulatorTest::testAnUnlistedSimulatorLeavesTheSelectionToTheUser()
{
    SimulatorView view;
    view.selectDevice("Test.Simulator");
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_updatingDevices, 30000);
    if (view.m_deviceBox->count() < 2)
        QSKIP("This needs two or more simulators.");

    const int chosen = view.m_deviceBox->currentIndex() == 0 ? 1 : 0;
    view.m_deviceBox->setCurrentIndex(chosen);
    view.updateDevices();
    QVERIFY(view.m_updatingDevices);
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_updatingDevices, 30000);
    QCOMPARE(view.m_deviceBox->currentIndex(), chosen);
}

void SimulatorTest::testTheAppButtonNamesTheAppOfTheXcodeFoundLater()
{
    IosConfigurations *configurations = IosConfigurations::instance();
    const FilePath developerPath = configurations->m_developerPath;
    const auto restoreDeveloperPath = qScopeGuard(
        [configurations, developerPath] { configurations->m_developerPath = developerPath; });

    QTemporaryDir xcode;
    QVERIFY(xcode.isValid());
    const FilePath xcodeDeveloperPath = FilePath::fromString(xcode.path()) / "Contents/Developer";
    QVERIFY((xcodeDeveloperPath / "Applications/Simulator.app").createDir());

    configurations->m_developerPath.clear();
    SimulatorView view;
    configurations->m_developerPath = xcodeDeveloperPath;
    view.show();
    QCOMPARE(view.m_simulatorAppButton->text(), QString("Simulator"));
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_updatingDevices, 30000);
}

QObject *createSimulatorTest()
{
    return new SimulatorTest;
}

} // Ios::Internal

#include "simulator_test.moc"
