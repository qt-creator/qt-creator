// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "emulatorskin.h"

#include "androidtr.h"

#include <QPainter>

#ifdef WITH_TESTS
#include <QTest>
#endif

using namespace Utils;

namespace Android::Internal {

/*
    A skin's layout file is a tree of "name { ... }" blocks and "name value"
    entries, with "#" starting a comment:

        parts {
            device { display { width 1080  height 2400  x 0  y 0 } }
            portrait {
                background { image back.webp }
                foreground { mask mask.webp }
            }
        }
        layouts {
            portrait {
                width 1187  height 2513
                part1 { name portrait  x 0  y 0 }
                part2 { name device  x 49  y 55 }
            }
        }
*/
class LayoutNode
{
public:
    const LayoutNode *child(const QString &name) const
    {
        for (const auto &[key, node] : children) {
            if (key == name)
                return &node;
        }
        return nullptr;
    }

    QString value(const QString &name) const
    {
        const LayoutNode *node = child(name);
        return node ? node->text : QString();
    }

    int intValue(const QString &name) const { return value(name).toInt(); }

    QString text;
    QList<std::pair<QString, LayoutNode>> children;
};

static QStringList tokenize(const QString &contents)
{
    QStringList tokens;
    for (const QString &line : contents.split('\n')) {
        const QString code = line.left(line.indexOf('#') < 0 ? line.size() : line.indexOf('#'));
        QString token;
        for (const QChar c : code) {
            if (c.isSpace() || c == '{' || c == '}') {
                if (!token.isEmpty())
                    tokens.append(token);
                token.clear();
                if (!c.isSpace())
                    tokens.append(QString(c));
            } else {
                token.append(c);
            }
        }
        if (!token.isEmpty())
            tokens.append(token);
    }
    return tokens;
}

static Result<LayoutNode> parseBlock(const QStringList &tokens, qsizetype &pos, bool isTopLevel)
{
    LayoutNode node;
    while (pos < tokens.size()) {
        const QString key = tokens.at(pos++);
        if (key == "}") {
            if (isTopLevel)
                return ResultError(Tr::tr("Unexpected \"}\" in the skin layout."));
            return node;
        }
        if (key == "{" || pos >= tokens.size())
            return ResultError(Tr::tr("Unexpected \"%1\" in the skin layout.").arg(key));
        if (tokens.at(pos) == "{") {
            ++pos;
            const Result<LayoutNode> child = parseBlock(tokens, pos, false);
            if (!child)
                return child;
            node.children.append({key, *child});
        } else {
            LayoutNode leaf;
            leaf.text = tokens.at(pos++);
            node.children.append({key, leaf});
        }
    }
    if (!isTopLevel)
        return ResultError(Tr::tr("Missing \"}\" in the skin layout."));
    return node;
}

static QSize displaySize(const FilePath &directory)
{
    const Result<QByteArray> contents = (directory / "layout").fileContents();
    if (!contents)
        return {};
    qsizetype pos = 0;
    const Result<LayoutNode> root = parseBlock(tokenize(QString::fromUtf8(*contents)), pos, true);
    if (!root)
        return {};
    const LayoutNode *parts = root->child("parts");
    const LayoutNode *device = parts ? parts->child("device") : nullptr;
    const LayoutNode *display = device ? device->child("display") : nullptr;
    return display ? QSize(display->intValue("width"), display->intValue("height")) : QSize();
}

/*
    A foldable's skin has a subdirectory with a layout of its own for each
    state of the device, each for the screen that is visible in that state.
*/
static FilePath layoutDirectory(const FilePath &skinDirectory, const QSize &screenSize)
{
    if ((skinDirectory / "layout").isFile())
        return skinDirectory;
    const FilePaths variants = skinDirectory.dirEntries(DirFilterFlag::Dirs
                                                        | DirFilterFlag::NoDotAndDotDot);
    for (const FilePath &variant : variants) {
        const QSize size = displaySize(variant);
        if (size == screenSize || size.transposed() == screenSize)
            return variant;
    }
    if ((skinDirectory / "default/layout").isFile())
        return skinDirectory / "default";
    return {};
}

/*!
    \class Android::Internal::EmulatorSkin
    \internal

    The frame around an emulator's screen, as its AVD's skin describes it: the
    background images of the device, where the screen sits in them, and the
    mask that rounds its corners. The skin is drawn for the device held
    upright and turned as a whole, with the emulator's screen in it.
*/

/*!
    Loads the skin in \a skinDirectory for a screen of \a screenSize, which
    selects the state of a foldable.
*/
Result<EmulatorSkin> EmulatorSkin::load(const FilePath &skinDirectory, const QSize &screenSize)
{
    const FilePath directory = layoutDirectory(skinDirectory, screenSize);
    if (directory.isEmpty())
        return ResultError(Tr::tr("No skin layout in \"%1\".").arg(skinDirectory.toUserOutput()));
    const Result<QByteArray> contents = (directory / "layout").fileContents();
    if (!contents)
        return ResultError(contents.error());
    qsizetype pos = 0;
    const Result<LayoutNode> root = parseBlock(tokenize(QString::fromUtf8(*contents)), pos, true);
    if (!root)
        return ResultError(root.error());

    const LayoutNode *parts = root->child("parts");
    const LayoutNode *layouts = root->child("layouts");
    if (!parts || !layouts || layouts->children.isEmpty())
        return ResultError(Tr::tr("The skin layout has no parts or no layouts."));

    // The first layout shows the device as it is held naturally.
    const LayoutNode &layout = layouts->children.first().second;
    EmulatorSkin skin;
    skin.m_size = QSize(layout.intValue("width"), layout.intValue("height"));
    if (const QString color = layout.value("color"); !color.isEmpty())
        skin.m_color = QColor::fromRgb(color.toUInt(nullptr, 0));

    for (const auto &[key, placement] : layout.children) {
        if (!key.startsWith("part"))
            continue;
        const LayoutNode *part = parts->child(placement.value("name"));
        if (!part)
            continue;
        const QPoint position(placement.intValue("x"), placement.intValue("y"));
        if (const LayoutNode *display = part->child("display")) {
            QSize size(display->intValue("width"), display->intValue("height"));
            if (placement.intValue("rotation") % 2)
                size.transpose();
            skin.m_screenRect = QRect(position + QPoint(display->intValue("x"),
                                                        display->intValue("y")),
                                      size);
        }
        if (const LayoutNode *background = part->child("background")) {
            const QImage image((directory / background->value("image")).toFSPathString());
            if (!image.isNull())
                skin.m_backgrounds.append({image, position});
        }
        if (const LayoutNode *foreground = part->child("foreground")) {
            const QString mask = foreground->value("mask");
            if (!mask.isEmpty())
                skin.m_mask = QImage((directory / mask).toFSPathString());
        }
    }

    if (skin.m_size.isEmpty() || skin.m_screenRect.isEmpty())
        return ResultError(Tr::tr("The skin layout does not place the screen."));
    if (skin.m_backgrounds.isEmpty())
        return ResultError(Tr::tr("Cannot load the images of the skin in \"%1\".")
                               .arg(directory.toUserOutput()));
    return skin;
}

QSize EmulatorSkin::screenSize() const
{
    return m_screenRect.size();
}

QSize EmulatorSkin::size(EmulatorRotation rotation) const
{
    return int(rotation) % 2 ? m_size.transposed() : m_size;
}

/*!
    Returns the transformation from the skin, held upright, to the device
    turned to \a rotation and fitted into the middle of \a target.
*/
QTransform EmulatorSkin::transform(const QRectF &target, EmulatorRotation rotation) const
{
    const QSizeF turned = size(rotation);
    const qreal scale = qMin(target.width() / turned.width(), target.height() / turned.height());
    QTransform transform;
    transform.translate(target.center().x(), target.center().y());
    transform.scale(scale, scale);
    transform.rotate(-90.0 * int(rotation));
    transform.translate(-m_size.width() / 2.0, -m_size.height() / 2.0);
    return transform;
}

/*!
    Returns where the emulator's screen, turned to \a rotation, appears when
    the skin is drawn into \a target.
*/
QRectF EmulatorSkin::screenRect(const QRectF &target, EmulatorRotation rotation) const
{
    return transform(target, rotation).mapRect(QRectF(m_screenRect));
}

/*!
    Draws the device turned to \a rotation into \a target, with \a screen,
    the emulator's screen as it is turned, in it.
*/
void EmulatorSkin::paint(QPainter &painter, const QRectF &target, EmulatorRotation rotation,
                         const QImage &screen) const
{
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QTransform skinTransform = transform(target, rotation);
    painter.setTransform(skinTransform, true);
    painter.setClipRect(QRect({}, m_size));
    if (m_color.isValid())
        painter.fillRect(QRect({}, m_size), m_color);
    for (const Background &background : m_backgrounds)
        painter.drawImage(background.position, background.image);
    painter.restore();

    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    if (!screen.isNull())
        painter.drawImage(screenRect(target, rotation), screen);
    if (!m_mask.isNull()) {
        painter.setTransform(skinTransform, true);
        painter.drawImage(QRectF(m_screenRect), m_mask);
    }
    painter.restore();
}

#ifdef WITH_TESTS

static FilePath testSkin(const QString &name)
{
    return FilePath::fromString(":/android/testdata/emulatorskin/" + name);
}

class EmulatorSkinTest final : public QObject
{
    Q_OBJECT

private slots:
    void testParse_data();
    void testParse();
    void testScreenRect_data();
    void testScreenRect();
    void testLoad_data();
    void testLoad();
};

void EmulatorSkinTest::testParse_data()
{
    QTest::addColumn<QString>("contents");
    QTest::addColumn<bool>("valid");
    QTest::addColumn<QStringList>("keys");

    QTest::newRow("empty") << QString() << true << QStringList();
    QTest::newRow("entries") << QString("a 1\nb 2") << true << QStringList{"a", "b"};
    QTest::newRow("nested") << QString("a { b { c 1 } } d 2") << true << QStringList{"a", "d"};
    QTest::newRow("braces without blanks") << QString("a{b 1}c 2") << true
                                           << QStringList{"a", "c"};
    QTest::newRow("comments") << QString("# x {\na 1 # b {\n  # }\nc 2") << true
                              << QStringList{"a", "c"};
    QTest::newRow("crlf") << QString("a {\r\n b 1\r\n}\r\n") << true << QStringList{"a"};
    QTest::newRow("unmatched closing brace") << QString("a 1 }") << false << QStringList();
    QTest::newRow("missing closing brace") << QString("a { b 1") << false << QStringList();
    QTest::newRow("key without value") << QString("a 1 b") << false << QStringList();
    QTest::newRow("block without key") << QString("{ a 1 }") << false << QStringList();
}

void EmulatorSkinTest::testParse()
{
    QFETCH(QString, contents);
    QFETCH(bool, valid);
    QFETCH(QStringList, keys);

    qsizetype pos = 0;
    const Result<LayoutNode> root = parseBlock(tokenize(contents), pos, true);
    QCOMPARE(bool(root), valid);
    if (!root)
        return;
    QStringList actualKeys;
    for (const auto &[key, node] : root->children)
        actualKeys.append(key);
    QCOMPARE(actualKeys, keys);
}

void EmulatorSkinTest::testScreenRect_data()
{
    QTest::addColumn<QString>("skin");
    QTest::addColumn<int>("rotation");
    QTest::addColumn<QRectF>("target");
    QTest::addColumn<QSize>("size");
    QTest::addColumn<QRectF>("screenRect");

    const int portrait = int(EmulatorRotation::Portrait);
    const int landscape = int(EmulatorRotation::Landscape);
    const int reversePortrait = int(EmulatorRotation::ReversePortrait);
    const int reverseLandscape = int(EmulatorRotation::ReverseLandscape);

    // The skin is 120x230 with a 100x200 screen at 5,20.
    QTest::newRow("portrait") << "phone" << portrait << QRectF(0, 0, 120, 230)
                              << QSize(120, 230) << QRectF(5, 20, 100, 200);
    QTest::newRow("landscape") << "phone" << landscape << QRectF(0, 0, 230, 120)
                               << QSize(230, 120) << QRectF(20, 15, 200, 100);
    QTest::newRow("reverse portrait") << "phone" << reversePortrait << QRectF(0, 0, 120, 230)
                                      << QSize(120, 230) << QRectF(15, 10, 100, 200);
    QTest::newRow("reverse landscape") << "phone" << reverseLandscape << QRectF(0, 0, 230, 120)
                                       << QSize(230, 120) << QRectF(10, 5, 200, 100);
    QTest::newRow("scaled and centered") << "phone" << portrait << QRectF(0, 0, 240, 1000)
                                         << QSize(120, 230) << QRectF(10, 310, 200, 400);
    QTest::newRow("moved target") << "phone" << portrait << QRectF(100, 50, 120, 230)
                                  << QSize(120, 230) << QRectF(105, 70, 100, 200);
    // A 200x100 display, placed turned by a quarter.
    QTest::newRow("rotated part") << "rotated" << portrait << QRectF(0, 0, 120, 230)
                                  << QSize(120, 230) << QRectF(5, 20, 100, 200);
}

void EmulatorSkinTest::testScreenRect()
{
    QFETCH(QString, skin);
    QFETCH(int, rotation);
    QFETCH(QRectF, target);
    QFETCH(QSize, size);
    QFETCH(QRectF, screenRect);

    const Result<EmulatorSkin> loaded = EmulatorSkin::load(testSkin(skin), {});
    if (!loaded)
        QFAIL(qPrintable(loaded.error()));
    QCOMPARE(loaded->screenSize(), QSize(100, 200));
    QCOMPARE(loaded->size(EmulatorRotation(rotation)), size);
    QCOMPARE(loaded->screenRect(target, EmulatorRotation(rotation)), screenRect);
}

void EmulatorSkinTest::testLoad_data()
{
    QTest::addColumn<QString>("skin");
    QTest::addColumn<QSize>("screenSize");
    QTest::addColumn<bool>("valid");
    QTest::addColumn<QSize>("skinScreenSize");

    QTest::newRow("top-level layout") << "phone" << QSize(1, 1) << true << QSize(100, 200);
    QTest::newRow("foldable closed") << "foldable" << QSize(60, 80) << true << QSize(60, 80);
    QTest::newRow("foldable closed turned") << "foldable" << QSize(80, 60) << true
                                            << QSize(60, 80);
    QTest::newRow("foldable open") << "foldable" << QSize(100, 90) << true << QSize(100, 90);
    QTest::newRow("foldable default") << "foldable" << QSize(300, 300) << true
                                      << QSize(100, 200);
    QTest::newRow("malformed") << "malformed" << QSize() << false << QSize();
    QTest::newRow("missing images") << "noimages" << QSize() << false << QSize();
    QTest::newRow("no layout") << "nonexistent" << QSize() << false << QSize();
}

void EmulatorSkinTest::testLoad()
{
    QFETCH(QString, skin);
    QFETCH(QSize, screenSize);
    QFETCH(bool, valid);
    QFETCH(QSize, skinScreenSize);

    const Result<EmulatorSkin> loaded = EmulatorSkin::load(testSkin(skin), screenSize);
    QCOMPARE(bool(loaded), valid);
    if (loaded)
        QCOMPARE(loaded->screenSize(), skinScreenSize);
}

QObject *createEmulatorSkinTest()
{
    return new EmulatorSkinTest;
}

#endif // WITH_TESTS

} // Android::Internal

#include "emulatorskin.moc"
