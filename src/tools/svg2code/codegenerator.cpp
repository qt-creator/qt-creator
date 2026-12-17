// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "codegenerator.h"

#include <QByteArray>
#include <QList>
#include <QLocale>
#include <QMetaEnum>
#include <QPaintDevice>
#include <QPaintEngine>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSet>
#include <QSvgRenderer>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

using namespace Qt::StringLiterals;

struct Element
{
    QString id;
    QRectF bounds;
    QString code; // The statements that draw the element
};

// Records what QtSvg paints as QPainter statements, element by element. The statements draw an
// element relative to the top left corner of its bounds. Records only the drawing calls and the
// painter states that the statements draw like QtSvg, and refuses the element for anything else.
class CodePaintEngine final : public QPaintEngine
{
public:
    // The functions of the generated code that draw stroked shapes
    enum Helper {
        StrokedPath = 0x1,
        StrokedRect = 0x2,
        StrokedEllipse = 0x4,
    };
    Q_DECLARE_FLAGS(Helpers, Helper)

    CodePaintEngine();

    // Returns false, after refusing the element, if svg2code cannot draw it
    bool startElement(const QString &id, const QRectF &bounds);
    // Refuses the element if it draws nothing
    void endElement();
    QList<Element> elements() const { return m_elements; }
    // The helpers that the statements of the elements call
    Helpers usedHelpers() const { return m_usedHelpers; }
    // Says which elements use features that svg2code does not support
    QStringList errors() const { return m_errors; }

private:
    bool begin(QPaintDevice *) final { return true; }
    bool end() final { return true; }
    // The drawing functions read the state from painter(), all of it in one place
    void updateState(const QPaintEngineState &) final {}
    // The QPoint, QLine and QRect overloads convert to these
    using QPaintEngine::drawEllipse;
    using QPaintEngine::drawLines;
    using QPaintEngine::drawPoints;
    using QPaintEngine::drawPolygon;
    using QPaintEngine::drawRects;
    void drawPath(const QPainterPath &path) final;
    // QtSvg draws rect elements as rectangles, and circle and ellipse elements as ellipses
    void drawRects(const QRectF *rects, int rectCount) final;
    void drawEllipse(const QRectF &rect) final;
    // Refuse what QtSvg draws with the other functions: line, polyline and polygon elements, text
    // and images
    void drawLines(const QLineF *, int) final;
    void drawPolygon(const QPointF *, int, PolygonDrawMode) final;
    void drawPoints(const QPointF *, int) final;
    void drawTextItem(const QPointF &, const QTextItem &) final;
    void drawPixmap(const QRectF &, const QPixmap &, const QRectF &) final;
    void drawImage(const QRectF &, const QImage &, const QRectF &, Qt::ImageConversionFlags) final;
    void drawTiledPixmap(const QRectF &, const QPixmap &, const QPointF &) final;
    Type type() const final { return User; }

    void addDrawingStatements(const std::function<QString(const QTransform &transform)> &shape);
    void addStatement(const QString &statement);
    QString initialization(const QString &type, const QString &variable,
                           const QString &arguments);
    void addPathStatements(const QPainterPath &path, bool filled);
    void addPenStatements(const QPen &pen);
    // The pen of the painter, with Qt::NoPen if it draws no stroke
    QPen currentPen() const;
    bool isStroked() const { return currentPen().style() != Qt::NoPen; }
    // Refuses to convert the current element, and reports why after its id
    void refuseElement(const QString &reason);
    // Refuses to convert the current element, because it uses feature. The hint follows the
    // error, after a space.
    void refuse(const QString &feature, const QString &hint = {});
    // QPainter also passes gradients and patterns on as images, or as brushes with a texture
    void refuseImages();
    void refuseLines();

    QList<Element> m_elements;
    Helpers m_usedHelpers;
    QStringList m_errors;
    bool m_refused = false; // The current element

    // What the statements of the current element have set on the painter
    QPen m_codePen{Qt::NoPen};
    QBrush m_codeBrush;
    qreal m_codeOpacity = 1;
    QSet<QString> m_variables; // Declared in the statements of the current element
};

Q_DECLARE_OPERATORS_FOR_FLAGS(CodePaintEngine::Helpers)

class CodePaintDevice final : public QPaintDevice
{
public:
    explicit CodePaintDevice(CodePaintEngine *engine)
        : m_engine(engine)
    {}

    QPaintEngine *paintEngine() const final { return m_engine; }

private:
    // Any size and resolution: the engine records drawing calls, it does not rasterize them
    int metric(PaintDeviceMetric metric) const final
    {
        switch (metric) {
        case PdmDevicePixelRatio:
        case PdmDevicePixelRatioScaled:
            return QPaintDevice::metric(metric); // Device pixel ratio of 1
        default:
            return 100;
        }
    }

    CodePaintEngine *m_engine;
};

// Rounded to 9 decimals, which removes the error of the arithmetic of translating the coordinates,
// like 17.054629999999975 for 391.43698 - 374.38235, but keeps them exact enough to draw like
// QtSvg
static QString number(qreal value)
{
    const qreal rounded = std::round(value * 1e9) / 1e9;
    return QString::number(rounded == 0 ? 0 : rounded, 'g', // No "-0"
                           QLocale::FloatingPointShortest);
}

// Shortest representation that converts back to the same value
static QString exactNumber(qreal value)
{
    return QString::number(value, 'g', QLocale::FloatingPointShortest);
}

static QString point(const QPointF &point)
{
    return number(point.x()) + u", "_s + number(point.y());
}

static QString rectCode(const QRectF &rect)
{
    return u"QRectF(%1, %2, %3, %4)"_s.arg(number(rect.x()), number(rect.y()),
                                          number(rect.width()), number(rect.height()));
}

// The name of a value of an enum in the Qt namespace, like Qt::RoundCap
template<typename Enum>
static QString enumName(Enum value)
{
    return u"Qt::"_s + QLatin1StringView(QMetaEnum::fromType<Enum>().valueToKey(value));
}

static QString colorCode(const QColor &color)
{
    const QRgb rgba = color.rgba();
    if (qAlpha(rgba) == 255)
        return u"QColor::fromRgb(0x%1)"_s.arg(rgba & RGB_MASK, 6, 16, QChar(u'0'));
    return u"QColor::fromRgba(0x%1)"_s.arg(rgba, 8, 16, QChar(u'0'));
}

static bool isSolid(const QBrush &brush)
{
    return brush.style() == Qt::NoBrush || brush.style() == Qt::SolidPattern;
}

// The pen and brush as the generated code sets them, to compare them with the ones it has set
static QPen generatedPen(QPen pen)
{
    if (pen.style() == Qt::NoPen)
        return QPen(Qt::NoPen);
    pen.setBrush(pen.color());
    return pen;
}

static QBrush generatedBrush(const QBrush &brush)
{
    return brush.style() == Qt::NoBrush ? QBrush() : QBrush(brush.color());
}

CodePaintEngine::CodePaintEngine()
    // With the gradient and pattern features, QPainter passes what QtSvg draws with gradients and
    // patterns on to the engine, which refuses it, instead of drawing it as an image. That
    // includes gradients in the bounding box units of SVG, and the translucent textures of SVG
    // patterns under a transform. With the composition mode features, it passes the composition
    // modes of QtSvg on, instead of drawing with the default mode.
    : QPaintEngine(
          PainterPaths | PrimitiveTransform | ConstantOpacity | BrushStroke | LinearGradientFill
          | RadialGradientFill | ConicalGradientFill | ObjectBoundingModeGradients | PatternBrush
          | PatternTransform | MaskedBrush | PorterDuff | BlendModes)
{}

bool CodePaintEngine::startElement(const QString &id, const QRectF &bounds)
{
    m_elements.append({id, bounds, {}});
    m_refused = false;
    m_variables.clear();
    // As the generated paint() sets them before calling the drawing code
    m_codePen = QPen(Qt::NoPen);
    m_codeBrush = QBrush();
    m_codeOpacity = 1;

    // The generated code has the ids in string literals, and the source of Qt Creator is ASCII
    static const QRegularExpression supportedId(
        QRegularExpression::anchoredPattern(u"[A-Za-z0-9_-]+"_s));
    if (!supportedId.match(id).hasMatch()) {
        refuseElement(u"has an id with characters other than ASCII letters, digits, '_' and '-',"
                      " which svg2code does not support."_s);
    } else if (bounds.isEmpty()) {
        refuseElement(u"has no width or no height, which svg2code does not support."_s);
    }
    return !m_refused;
}

void CodePaintEngine::endElement()
{
    if (!m_refused && m_elements.last().code.isEmpty())
        refuseElement(u"draws nothing, which svg2code does not support."_s);
}

void CodePaintEngine::drawPath(const QPainterPath &path)
{
    addDrawingStatements([&](const QTransform &transform) {
        addPathStatements(transform.map(path), painter()->brush().style() != Qt::NoBrush);
        if (!isStroked())
            return u"painter->drawPath(path)"_s;
        m_usedHelpers |= StrokedPath;
        return u"drawStrokedPath(painter, path)"_s;
    });
}

// Like QtSvg. QPainter rasterizes a rectangle slightly differently than its path. Also used by
// the default implementations of the QRect overloads.
void CodePaintEngine::drawRects(const QRectF *rects, int rectCount)
{
    for (int i = 0; i < rectCount; ++i) {
        addDrawingStatements([&](const QTransform &transform) {
            const QString code = rectCode(transform.mapRect(rects[i]));
            if (!isStroked())
                return u"painter->drawRect(%1)"_s.arg(code);
            m_usedHelpers |= StrokedRect;
            return u"drawStrokedRect(painter, %1)"_s.arg(code);
        });
    }
}

void CodePaintEngine::drawEllipse(const QRectF &rect)
{
    addDrawingStatements([&](const QTransform &transform) {
        const QString code = rectCode(transform.mapRect(rect));
        if (!isStroked())
            return u"painter->drawEllipse(%1)"_s.arg(code);
        m_usedHelpers |= StrokedEllipse;
        return u"drawStrokedEllipse(painter, %1)"_s.arg(code);
    });
}

void CodePaintEngine::drawLines(const QLineF *, int)
{
    refuseLines();
}

void CodePaintEngine::drawPolygon(const QPointF *, int, PolygonDrawMode)
{
    refuseLines();
}

// QPainter draws the ends of lines of no length as points
void CodePaintEngine::drawPoints(const QPointF *, int)
{
    refuseLines();
}

void CodePaintEngine::drawTextItem(const QPointF &, const QTextItem &)
{
    refuse(u"text"_s, u"Convert it to paths."_s);
}

void CodePaintEngine::drawPixmap(const QRectF &, const QPixmap &, const QRectF &)
{
    refuseImages();
}

void CodePaintEngine::drawImage(const QRectF &, const QImage &, const QRectF &,
                                Qt::ImageConversionFlags)
{
    refuseImages();
}

void CodePaintEngine::drawTiledPixmap(const QRectF &, const QPixmap &, const QPointF &)
{
    refuseImages();
}

// Adds the statements that draw a shape with the pen, brush, opacity and transform of the
// painter. shape() adds the statements that the shape needs, in the coordinates that transform
// maps them to, and returns the statement that draws it.
void CodePaintEngine::addDrawingStatements(
    const std::function<QString(const QTransform &transform)> &shape)
{
    const QPen pen = currentPen();
    const QBrush brush = painter()->brush();
    const bool stroked = pen.style() != Qt::NoPen;
    if (!stroked && brush.style() == Qt::NoBrush)
        return;
    // QPainter passes images on as shapes with a texture, like patterns, or draws them as pixmaps
    if ((stroked && !isSolid(pen.brush())) || !isSolid(brush)) {
        refuseImages();
        return;
    }
    if (stroked && pen.style() != Qt::SolidLine) {
        refuse(u"dashes"_s);
        return;
    }
    if (stroked && pen.isCosmetic()) {
        refuse(u"a stroke that does not scale"_s);
        return;
    }
    if (painter()->compositionMode() != QPainter::CompositionMode_SourceOver) {
        refuse(u"a composition mode"_s);
        return;
    }
    if (painter()->hasClipping()) {
        refuse(u"clipping"_s, u"QtSvg clips for example the contents of symbols and markers with"
                              " a viewBox."_s);
        return;
    }

    const QRectF bounds = m_elements.last().bounds;
    const QTransform transform = painter()->combinedTransform()
                                 * QTransform::fromTranslate(-bounds.x(), -bounds.y());

    // The code translates the shape, and sets other transforms on the painter, like QtSvg does:
    // QPainter strokes a transformed path slightly differently than it transforms the stroke, for
    // example at round joins, even for transforms that keep angles
    const bool setsTransform = transform.type() > QTransform::TxTranslate;
    const QPen codePen = generatedPen(pen);
    const QBrush codeBrush = generatedBrush(brush);
    const qreal opacity = painter()->opacity();
    const QString drawing = shape(setsTransform ? QTransform() : transform);

    if (opacity != m_codeOpacity) {
        m_codeOpacity = opacity;
        addStatement(u"painter->setOpacity(%1)"_s.arg(exactNumber(opacity)));
    }
    if (codePen != m_codePen) {
        m_codePen = codePen;
        addPenStatements(codePen);
    }
    if (codeBrush != m_codeBrush) {
        m_codeBrush = codeBrush;
        addStatement(codeBrush.style() == Qt::NoBrush
                         ? u"painter->setBrush(Qt::NoBrush)"_s
                         : u"painter->setBrush(%1)"_s.arg(colorCode(codeBrush.color())));
    }

    if (setsTransform) {
        addStatement(u"painter->save()"_s);
        addStatement(u"painter->setTransform(QTransform(%1, %2, %3, %4, %5, %6), true)"_s.arg(
            exactNumber(transform.m11()), exactNumber(transform.m12()),
            exactNumber(transform.m21()), exactNumber(transform.m22()),
            exactNumber(transform.dx()), exactNumber(transform.dy())));
    }
    addStatement(drawing);
    if (setsTransform)
        addStatement(u"painter->restore()"_s);
}

void CodePaintEngine::addStatement(const QString &statement)
{
    m_elements.last().code += u"        "_s + statement + u";\n"_s;
}

// Declares the variable on its first use in the drawing code of the element, and assigns it
// later on
QString CodePaintEngine::initialization(const QString &type, const QString &variable,
                                        const QString &arguments)
{
    if (m_variables.contains(variable))
        return u"%1 = %2(%3)"_s.arg(variable, type, arguments);
    m_variables.insert(variable);
    if (arguments.isEmpty())
        return u"%1 %2"_s.arg(type, variable);
    return u"%1 %2(%3)"_s.arg(type, variable, arguments);
}

// Builds the path in the variable 'path'. The fill rule only matters for filled paths.
void CodePaintEngine::addPathStatements(const QPainterPath &path, bool filled)
{
    addStatement(initialization(u"QPainterPath"_s, u"path"_s, {}));
    QPointF subpathStart;
    for (int i = 0; i < path.elementCount(); ++i) {
        const QPainterPath::Element &element = path.elementAt(i);
        switch (element.type) {
        case QPainterPath::MoveToElement:
            subpathStart = element;
            addStatement(u"path.moveTo(%1)"_s.arg(point(element)));
            break;
        case QPainterPath::LineToElement: {
            // closeSubpath() adds this line, unless the subpath already ends at its start
            const bool endsSubpath = i + 1 == path.elementCount()
                                     || path.elementAt(i + 1).isMoveTo();
            const bool closes = endsSubpath && QPointF(element) == subpathStart
                                && QPointF(path.elementAt(i - 1)) != subpathStart;
            addStatement(closes ? u"path.closeSubpath()"_s
                                : u"path.lineTo(%1)"_s.arg(point(element)));
            break;
        }
        case QPainterPath::CurveToElement: {
            const QPainterPath::Element &control2 = path.elementAt(++i);
            const QPainterPath::Element &end = path.elementAt(++i);
            addStatement(u"path.cubicTo(%1, %2, %3)"_s.arg(point(element), point(control2),
                                                           point(end)));
            break;
        }
        case QPainterPath::CurveToDataElement: // Handled with CurveToElement
            break;
        }
    }
    if (filled && path.fillRule() == Qt::WindingFill)
        addStatement(u"path.setFillRule(Qt::WindingFill)"_s);
}

void CodePaintEngine::addPenStatements(const QPen &pen)
{
    if (pen.style() == Qt::NoPen) {
        addStatement(u"painter->setPen(Qt::NoPen)"_s);
        return;
    }

    const QString arguments = u"%1, %2, %3, %4, %5"_s.arg(
        colorCode(pen.color()), exactNumber(pen.widthF()), enumName(pen.style()),
        enumName(pen.capStyle()), enumName(pen.joinStyle()));
    const bool mitered = pen.joinStyle() == Qt::MiterJoin || pen.joinStyle() == Qt::SvgMiterJoin;
    if (!mitered || pen.miterLimit() == QPen().miterLimit()) {
        addStatement(u"painter->setPen(QPen(%1))"_s.arg(arguments));
        return;
    }
    addStatement(initialization(u"QPen"_s, u"pen"_s, arguments));
    addStatement(u"pen.setMiterLimit(%1)"_s.arg(exactNumber(pen.miterLimit())));
    addStatement(u"painter->setPen(pen)"_s);
}

QPen CodePaintEngine::currentPen() const
{
    QPen pen = painter()->pen();
    // Qt 6's QtSvg disables strokes via a pen with Qt::NoBrush instead of Qt::NoPen
    if (pen.brush().style() == Qt::NoBrush)
        pen.setStyle(Qt::NoPen);
    return pen;
}

void CodePaintEngine::refuseElement(const QString &reason)
{
    m_refused = true;
    const QString error = u"'%1' %2"_s.arg(m_elements.last().id, reason);
    if (!m_errors.contains(error))
        m_errors.append(error);
}

void CodePaintEngine::refuse(const QString &feature, const QString &hint)
{
    QString reason = u"uses %1, which svg2code does not support."_s.arg(feature);
    if (!hint.isEmpty())
        reason += u' ' + hint;
    refuseElement(reason);
}

void CodePaintEngine::refuseImages()
{
    refuse(u"a gradient, pattern or image"_s,
           u"QtSvg also draws images for example for group opacity, filters and masks."_s);
}

void CodePaintEngine::refuseLines()
{
    refuse(u"lines, polylines or polygons"_s, u"Convert them to paths."_s);
}

// The license lines as line comments, followed by an empty line. Empty without license lines.
static QString licenseComment(const QStringList &licenseLines)
{
    QString comment;
    for (const QString &line : licenseLines)
        comment += "// "_L1 + line + u'\n';
    if (!comment.isEmpty())
        comment += u'\n';
    return comment;
}

static QString headerCode(const QString &nameSpace)
{
    return uR"cpp(// This file has been generated by svg2code

#pragma once

#include <QSizeF>
#include <QStringList>
#include <QStringView>

QT_BEGIN_NAMESPACE
class QColor;
class QPainter;
class QRectF;
QT_END_NAMESPACE

namespace %1 {

// The ids of the icons, sorted
QStringList ids();

bool contains(QStringView id);

// Returns an invalid size for unknown ids
QSizeF size(QStringView id);

// Paints the icon in its own colors, scaled into target. Paints nothing for unknown ids. Like
// QtSvg, fades the icon as a whole with a translucent painter.
void paint(QPainter *painter, QStringView id, const QRectF &target);

// Like paint(), but tints the icon with color by how dark it is over white: black becomes color,
// white transparent, also where it covers black, and gray and other colors translucent
void paint(QPainter *painter, QStringView id, const QRectF &target, const QColor &color);

} // namespace %1
)cpp"_s.arg(nameSpace);
}

// Defines the helpers, and what they call, each after an empty line. Without the ones that the
// statements do not call, which compilers would warn about as unused.
static QString helperCode(CodePaintEngine::Helpers helpers)
{
    if (!helpers)
        return {};
    QString code = uR"cpp(
// Whether the pen is at most one device pixel wide. QPainter strokes such a pen on a fast path,
// which draws lines of the same width differently, depending on their direction and position.
// Filling the outline of the stroke instead draws them alike.
static bool hasThinPen(const QPainter *painter)
{
    const qreal deviceWidth = painter->pen().widthF()
                              * std::sqrt(std::abs(painter->combinedTransform().determinant()));
    return deviceWidth < 1 || qFuzzyCompare(deviceWidth, 1);
}

// Fills the shape with fill(), without the pen, and then fills the outline of its stroke
template<typename Fill>
static void fillShapeAndStroke(QPainter *painter, const QPainterPath &shape, Fill fill)
{
    const QPen pen = painter->pen();
    painter->setPen(Qt::NoPen);
    fill();
    painter->fillPath(QPainterPathStroker(pen).createStroke(shape), pen.brush());
    painter->setPen(pen);
}
)cpp"_s;
    if (helpers & CodePaintEngine::StrokedPath)
        code += uR"cpp(
static void drawStrokedPath(QPainter *painter, const QPainterPath &path)
{
    if (!hasThinPen(painter))
        painter->drawPath(path);
    else
        fillShapeAndStroke(painter, path, [&] { painter->drawPath(path); });
}
)cpp"_s;
    if (helpers & CodePaintEngine::StrokedRect)
        code += uR"cpp(
static void drawStrokedRect(QPainter *painter, const QRectF &rect)
{
    if (!hasThinPen(painter)) {
        painter->drawRect(rect);
        return;
    }
    QPainterPath shape;
    shape.addRect(rect);
    fillShapeAndStroke(painter, shape, [&] { painter->drawRect(rect); });
}
)cpp"_s;
    if (helpers & CodePaintEngine::StrokedEllipse)
        code += uR"cpp(
static void drawStrokedEllipse(QPainter *painter, const QRectF &rect)
{
    if (!hasThinPen(painter)) {
        painter->drawEllipse(rect);
        return;
    }
    QPainterPath shape;
    shape.addEllipse(rect);
    fillShapeAndStroke(painter, shape, [&] { painter->drawEllipse(rect); });
}
)cpp"_s;
    return code;
}

static QString sourceCode(const QString &nameSpace, const QString &headerFileName,
                          QList<Element> elements, CodePaintEngine::Helpers helpers)
{
    std::sort(elements.begin(), elements.end(),
              [](const Element &a, const Element &b) { return a.id < b.id; });

    QStringList icons;
    icons.reserve(elements.size());
    for (const Element &element : std::as_const(elements)) {
        icons.append(u"    {u\"%1\", QSizeF(%2, %3), [](QPainter *painter) {\n%4    }}"_s.arg(
            element.id, exactNumber(element.bounds.width()), exactNumber(element.bounds.height()),
            element.code));
    }

    return uR"cpp(// This file has been generated by svg2code

#include "%2"

#include <QImage>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace %1 {

namespace {

struct Icon
{
    QStringView id;
    QSizeF size;
    // Paints at the size of the icon, with the painter's opacity at 1
    void (*paint)(QPainter *painter);
};

} // namespace
%4
// Sorted by id, for findIcon()
static constexpr Icon icons[] = {
%3
};

static const Icon *findIcon(QStringView id)
{
    const auto icon = std::lower_bound(std::begin(icons), std::end(icons), id,
                                       [](const Icon &icon, QStringView id) {
                                           return icon.id < id;
                                       });
    return icon != std::end(icons) && icon->id == id ? icon : nullptr;
}

static void paintIcon(QPainter *painter, const Icon &icon, const QRectF &target)
{
    painter->save();
    painter->translate(target.topLeft());
    painter->scale(target.width() / icon.size.width(), target.height() / icon.size.height());
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(Qt::NoBrush);
    icon.paint(painter);
    painter->restore();
}

// A picture of the icon in device pixels, with a margin for strokes beyond the bounds of the icon.
// QPainter has no layers, but tinting needs the pixels of the whole icon, and fading the icon
// shape by shape would let its shapes show through each other. In device pixels, drawing the
// picture scales nothing.
namespace {

struct Layer
{
    QImage image;
    QPoint position;
};

} // namespace

static Layer paintLayer(QPainter *painter, const Icon &icon, const QRectF &target,
                        const QColor &background)
{
    const QTransform transform = painter->combinedTransform(); // To device pixels
    const QRectF deviceTarget = transform.mapRect(target);
    const qreal marginX = deviceTarget.width() * 0.1;
    const qreal marginY = deviceTarget.height() * 0.1;
    const QRect rect = deviceTarget.adjusted(-marginX, -marginY, marginX, marginY).toAlignedRect();
    if (rect.isEmpty()) // QPainter cannot paint on an empty image, and warns
        return {};
    QImage image(rect.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(background);
    QPainter layerPainter(&image);
    layerPainter.setRenderHints(painter->renderHints());
    layerPainter.translate(-rect.topLeft());
    layerPainter.setTransform(transform, true);
    paintIcon(&layerPainter, icon, target);
    layerPainter.end();
    return {image, rect.topLeft()};
}

static void drawLayer(QPainter *painter, const Layer &layer, qreal opacity)
{
    painter->save();
    painter->resetTransform();
    // Also undoes the scaling by the device pixel ratio, which resetTransform() keeps
    painter->setTransform(painter->combinedTransform().inverted());
    painter->setOpacity(opacity);
    // Blends like QtSvg, which sets this hint. QPainter blends faster without it, but rounds
    // differently on some processors.
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(layer.position, layer.image);
    painter->restore();
}

QStringList ids()
{
    QStringList ids;
    ids.reserve(std::size(icons));
    for (const Icon &icon : icons)
        ids.append(icon.id.toString());
    return ids;
}

bool contains(QStringView id)
{
    return findIcon(id) != nullptr;
}

QSizeF size(QStringView id)
{
    const Icon *icon = findIcon(id);
    return icon ? icon->size : QSizeF();
}

void paint(QPainter *painter, QStringView id, const QRectF &target)
{
    const Icon *icon = findIcon(id);
    if (!icon)
        return;
    const qreal opacity = painter->opacity();
    // Like QtSvg, fades the icon as a whole, so that its shapes do not show through each other
    if (opacity >= 1)
        paintIcon(painter, *icon, target);
    else
        drawLayer(painter, paintLayer(painter, *icon, target, Qt::transparent), opacity);
}

void paint(QPainter *painter, QStringView id, const QRectF &target, const QColor &color)
{
    const Icon *icon = findIcon(id);
    if (!icon)
        return;
    // Paints the icon over white and takes the alpha from its darkness
    Layer layer = paintLayer(painter, *icon, target, Qt::white);
    // The alpha of the color fades the icon as a whole, like the opacity of the painter. Unlike
    // that opacity, it is rounded alike on all processors.
    const int colorAlpha = color.alpha();
    for (int y = 0; y < layer.image.height(); ++y) {
        QRgb *pixel = reinterpret_cast<QRgb *>(layer.image.scanLine(y));
        for (int x = 0; x < layer.image.width(); ++x) {
            const int alpha = qRound((255 - qGray(pixel[x])) * colorAlpha / 255.0);
            pixel[x] = qPremultiply(qRgba(color.red(), color.green(), color.blue(), alpha));
        }
    }
    drawLayer(painter, layer, painter->opacity());
}

} // namespace %1
)cpp"_s.arg(nameSpace, headerFileName, icons.join(u",\n"), helperCode(helpers));
}

// Generates a C++ header and source file. The header declares functions in the namespace
// nameSpace that enumerate the elements, query their sizes and paint them by id, in their own
// colors or tinted like masks. The source file includes the header as headerFileName and
// implements them, with the drawing code of each element. Both files start with the license
// lines as line comments.
GeneratedCode generateCode(QSvgRenderer &svg, const QStringList &elementIds,
                           const QString &nameSpace, const QString &headerFileName,
                           const QStringList &licenseLines)
{
    CodePaintEngine engine;
    CodePaintDevice device(&engine);
    QPainter painter(&device);
    for (const QString &id : elementIds) {
        const QRectF bounds = svg.boundsOnElement(id);
        if (engine.startElement(id, bounds)) {
            svg.render(&painter, id, bounds);
            engine.endElement();
        }
    }
    painter.end();

    const QString license = licenseComment(licenseLines);
    return {license + headerCode(nameSpace),
            license + sourceCode(nameSpace, headerFileName, engine.elements(),
                                 engine.usedHelpers()),
            engine.errors()};
}

// Returns the lines of the comments before the root element of an SVG document that start with
// "Copyright" or "SPDX-", like "SPDX-License-Identifier: MIT". The generated code starts with
// them, because it carries the license of the drawing. Returns nullopt and sets errorString if svg
// is not XML, which QtSvg accepts for compressed files.
std::optional<QStringList> licenseLines(const QByteArray &svg, QString *errorString)
{
    QStringList lines;
    QXmlStreamReader reader(svg);
    reader.setNamespaceProcessing(false); // Like QtSvg. Editors can leave prefixes undeclared.
    while (!reader.atEnd()) { // Also at an error
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartElement)
            break;
        if (token != QXmlStreamReader::Comment)
            continue;
        const QStringList commentLines = reader.text().toString().split(u'\n');
        for (const QString &commentLine : commentLines) {
            const QString line = commentLine.trimmed();
            if (line.startsWith("Copyright"_L1) || line.startsWith("SPDX-"_L1))
                lines.append(line);
        }
    }
    if (reader.hasError()) {
        *errorString = reader.errorString();
        return std::nullopt;
    }
    return lines;
}
