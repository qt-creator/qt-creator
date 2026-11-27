// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "devicechrome.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtMath>

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

using namespace Qt::StringLiterals;
using namespace Utils;

namespace Ios::Internal {

static QSizeF pdfSize(const FilePath &pdf)
{
    @autoreleasepool {
        CGPDFDocumentRef document = CGPDFDocumentCreateWithURL(
            (CFURLRef)[NSURL fileURLWithPath:pdf.path().toNSString()]);
        if (!document)
            return {};
        QSizeF size;
        if (CGPDFPageRef page = CGPDFDocumentGetPage(document, 1)) {
            size = QSizeF::fromCGSize(CGPDFPageGetBoxRect(page, kCGPDFMediaBox).size);
            if (CGPDFPageGetRotationAngle(page) % 180 != 0)
                size.transpose();
        }
        CGPDFDocumentRelease(document);
        return size;
    }
}

// The PDF slices of the frame draw beyond their media box, so each one is clipped.
static void drawPdf(CGContextRef context, const FilePath &pdf, const QRectF &target)
{
    @autoreleasepool {
        CGPDFDocumentRef document = CGPDFDocumentCreateWithURL(
            (CFURLRef)[NSURL fileURLWithPath:pdf.path().toNSString()]);
        if (!document)
            return;
        if (CGPDFPageRef page = CGPDFDocumentGetPage(document, 1)) {
            const CGRect box = CGPDFPageGetBoxRect(page, kCGPDFMediaBox);
            const int rotation = CGPDFPageGetRotationAngle(page);
            const bool sideways = rotation % 180 != 0;
            CGContextSaveGState(context);
            CGContextClipToRect(context, target.toCGRect());
            // Into a y-up space around the target's center, where the page's clockwise
            // rotation is undone before its box is scaled onto the target.
            CGContextTranslateCTM(context, target.center().x(), target.center().y());
            CGContextScaleCTM(context, 1, -1);
            CGContextRotateCTM(context, qDegreesToRadians(qreal(-rotation)));
            CGContextScaleCTM(context,
                              (sideways ? target.height() : target.width()) / box.size.width,
                              (sideways ? target.width() : target.height()) / box.size.height);
            CGContextTranslateCTM(context, -box.origin.x - box.size.width / 2,
                                  -box.origin.y - box.size.height / 2);
            CGContextDrawPDFPage(context, page);
            CGContextRestoreGState(context);
        }
        CGPDFDocumentRelease(document);
    }
}

std::optional<DeviceChrome> DeviceChrome::find(const QString &identifier)
{
    static QHash<QString, std::optional<DeviceChrome>> cache;
    if (const auto it = cache.constFind(identifier); it != cache.constEnd())
        return *it;

    std::optional<DeviceChrome> result;
    const FilePath chromeDir = FilePath::fromString("/Library/Developer/DeviceKit/Chrome");
    for (const FilePath &bundle : chromeDir.dirEntries({{"*.devicechrome"}, DirFilterFlag::Dirs})) {
        const FilePath resources = bundle / "Contents/Resources";
        const Result<QByteArray> contents = (resources / "chrome.json").fileContents();
        if (!contents)
            continue;
        const QJsonObject root = QJsonDocument::fromJson(*contents).object();
        if (root.value("identifier").toString() == identifier) {
            result = load(resources);
            break;
        }
    }
    cache.insert(identifier, result);
    return result;
}

std::optional<DeviceChrome> DeviceChrome::load(const FilePath &resources)
{
    const Result<QByteArray> contents = (resources / "chrome.json").fileContents();
    if (!contents)
        return {};
    const QJsonObject root = QJsonDocument::fromJson(*contents).object();
    const QJsonObject images = root.value("images").toObject();

    const auto piece = [&resources](const QString &name) -> std::optional<Piece> {
        if (name.isEmpty())
            return {};
        const FilePath pdf = resources / (name + ".pdf");
        const QSizeF size = pdfSize(pdf);
        if (size.isEmpty())
            return {};
        return Piece{pdf, size};
    };
    const auto margins = [](const QJsonObject &object, QLatin1StringView left,
                            QLatin1StringView top, QLatin1StringView right,
                            QLatin1StringView bottom) {
        return QMarginsF(object.value(left).toDouble(), object.value(top).toDouble(),
                         object.value(right).toDouble(), object.value(bottom).toDouble());
    };

    DeviceChrome chrome;
    const std::pair<Piece *, QLatin1StringView> frame[] = {
        {&chrome.m_topLeft, "topLeft"_L1},         {&chrome.m_top, "top"_L1},
        {&chrome.m_topRight, "topRight"_L1},       {&chrome.m_right, "right"_L1},
        {&chrome.m_bottomRight, "bottomRight"_L1}, {&chrome.m_bottom, "bottom"_L1},
        {&chrome.m_bottomLeft, "bottomLeft"_L1},   {&chrome.m_left, "left"_L1},
    };
    bool slicesUsable = true;
    for (const auto &[target, key] : frame) {
        const std::optional<Piece> loaded = piece(images.value(key).toString());
        if (loaded)
            *target = *loaded;
        else
            slicesUsable = false;
    }
    // Some bundles ship placeholder slices and draw the device from the composite only.
    // Real edge slices are thin strips across the edge they stretch along.
    slicesUsable = slicesUsable
                   && chrome.m_top.size.width() < chrome.m_top.size.height()
                   && chrome.m_bottom.size.width() < chrome.m_bottom.size.height()
                   && chrome.m_left.size.height() < chrome.m_left.size.width()
                   && chrome.m_right.size.height() < chrome.m_right.size.width();
    if (!slicesUsable) {
        chrome.m_composite = piece(images.value("composite").toString());
        if (!chrome.m_composite)
            return {};
    }
    chrome.m_sizing = margins(images.value("sizing").toObject(),
                              "leftWidth"_L1, "topHeight"_L1, "rightWidth"_L1, "bottomHeight"_L1);
    chrome.m_padding = margins(images.value("devicePadding").toObject(),
                               "left"_L1, "top"_L1, "right"_L1, "bottom"_L1);

    for (const QJsonValue &value : root.value("inputs").toArray()) {
        const QJsonObject input = value.toObject();
        const QString type = input.value("type").toString();
        if (type != "button" && type != "switch")
            continue;
        const std::optional<Piece> image = piece(input.value("image").toString());
        if (!image)
            continue;
        const QJsonObject offset = input.value("offsets").toObject().value("normal").toObject();
        chrome.m_inputs.append({*image,
                                piece(input.value("imageDown").toString()),
                                input.value("imageDownDrawMode").toString(),
                                input.value("anchor").toString(),
                                input.value("align").toString(),
                                QPointF(offset.value("x").toDouble(), offset.value("y").toDouble()),
                                input.value("onTop").toBool(),
                                {input.value("name").toString(),
                                 uint32_t(input.value("usagePage").toInt()),
                                 uint32_t(input.value("usage").toInt()),
                                 type == "switch"}});
    }
    return chrome;
}

QRectF DeviceChrome::bodyRect(const QSizeF &screen) const
{
    return QRectF(QPointF(m_padding.left(), m_padding.top()),
                  QSizeF(screen.width() + m_sizing.left() + m_sizing.right(),
                         screen.height() + m_sizing.top() + m_sizing.bottom()));
}

QSizeF DeviceChrome::canvasSize(const QSizeF &screen) const
{
    return bodyRect(screen).marginsAdded(m_padding).size();
}

QRectF DeviceChrome::screenRect(const QSizeF &screen) const
{
    return bodyRect(screen).marginsRemoved(m_sizing);
}

QRectF DeviceChrome::inputRect(const Input &input, const QSizeF &size, const QRectF &body) const
{
    const bool vertical = input.anchor == "left" || input.anchor == "right";
    const qreal start = vertical ? body.top() : body.left();
    const qreal end = vertical ? body.bottom() : body.right();
    const qreal length = vertical ? size.height() : size.width();
    const qreal along = vertical ? input.offset.y() : input.offset.x();

    qreal position = start + along;
    if (input.align == "trailing")
        position = end - length + along;
    else if (input.align == "center")
        position = (start + end - length) / 2 + along;

    if (input.anchor == "left")
        return {QPointF(body.left() - size.width() + input.offset.x(), position), size};
    if (input.anchor == "right")
        return {QPointF(body.right() + input.offset.x(), position), size};
    if (input.anchor == "top")
        return {QPointF(position, body.top() - size.height() + input.offset.y()), size};
    return {QPointF(position, body.bottom() + input.offset.y()), size};
}

void DeviceChrome::appendInput(QList<std::pair<Piece, QRectF>> &pieces, const Input &input,
                               bool pressed, const QRectF &body) const
{
    if (pressed && input.pressedPiece) {
        const Piece &down = *input.pressedPiece;
        if (input.pressedMode == "replace") {
            pieces.append({down, inputRect(input, down.size, body)});
            return;
        }
        if (input.pressedMode == "compositeUnder")
            pieces.append({down, inputRect(input, down.size, body)});
    }
    pieces.append({input.piece, inputRect(input, input.piece.size, body)});
}

QList<std::pair<DeviceChrome::Piece, QRectF>> DeviceChrome::pieces(const QSizeF &screen,
                                                                     const QSet<int> &pressed) const
{
    const QRectF body = bodyRect(screen);
    QList<std::pair<Piece, QRectF>> result;
    for (int i = 0; i < m_inputs.size(); ++i) {
        if (!m_inputs.at(i).onTop)
            appendInput(result, m_inputs.at(i), pressed.contains(i), body);
    }
    if (m_composite) {
        result.append({*m_composite, body});
        for (int i = 0; i < m_inputs.size(); ++i) {
            if (m_inputs.at(i).onTop)
                appendInput(result, m_inputs.at(i), pressed.contains(i), body);
        }
        return result;
    }
    result.append({m_top, QRectF(body.left() + m_topLeft.size.width(), body.top(),
                                 body.width() - m_topLeft.size.width() - m_topRight.size.width(),
                                 m_top.size.height())});
    result.append({m_bottom,
                   QRectF(body.left() + m_bottomLeft.size.width(),
                          body.bottom() - m_bottom.size.height(),
                          body.width() - m_bottomLeft.size.width() - m_bottomRight.size.width(),
                          m_bottom.size.height())});
    result.append({m_left, QRectF(body.left(), body.top() + m_topLeft.size.height(),
                                  m_left.size.width(),
                                  body.height() - m_topLeft.size.height()
                                      - m_bottomLeft.size.height())});
    result.append({m_right, QRectF(body.right() - m_right.size.width(),
                                   body.top() + m_topRight.size.height(),
                                   m_right.size.width(),
                                   body.height() - m_topRight.size.height()
                                       - m_bottomRight.size.height())});
    result.append({m_topLeft, QRectF(body.topLeft(), m_topLeft.size)});
    result.append({m_topRight, QRectF(QPointF(body.right() - m_topRight.size.width(), body.top()),
                                      m_topRight.size)});
    result.append({m_bottomLeft,
                   QRectF(QPointF(body.left(), body.bottom() - m_bottomLeft.size.height()),
                          m_bottomLeft.size)});
    result.append({m_bottomRight,
                   QRectF(QPointF(body.right() - m_bottomRight.size.width(),
                                  body.bottom() - m_bottomRight.size.height()),
                          m_bottomRight.size)});
    for (int i = 0; i < m_inputs.size(); ++i) {
        if (m_inputs.at(i).onTop)
            appendInput(result, m_inputs.at(i), pressed.contains(i), body);
    }
    return result;
}

int DeviceChrome::buttonAt(const QSizeF &screen, const QPointF &pos) const
{
    const QRectF body = bodyRect(screen);
    for (int i = int(m_inputs.size()) - 1; i >= 0; --i) {
        const Input &input = m_inputs.at(i);
        if (inputRect(input, input.piece.size, body).contains(pos))
            return i;
    }
    return -1;
}

int DeviceChrome::buttonIndex(const QString &name) const
{
    for (int i = 0; i < m_inputs.size(); ++i) {
        if (m_inputs.at(i).button.name == name)
            return i;
    }
    return -1;
}

QList<DeviceChrome::Button> DeviceChrome::buttons() const
{
    QList<Button> result;
    for (const Input &input : m_inputs)
        result.append(input.button);
    return result;
}

QImage DeviceChrome::render(const QSizeF &screen, const QSize &pixelSize,
                           const QSet<int> &pressed) const
{
    QImage image(pixelSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    const QSizeF canvas = canvasSize(screen);
    if (image.isNull() || canvas.isEmpty())
        return image;

    CGColorSpaceRef colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(image.bits(), image.width(), image.height(), 8,
                                                 image.bytesPerLine(), colorSpace,
                                                 kCGImageAlphaPremultipliedFirst
                                                     | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(colorSpace);
    if (!context)
        return image;
    CGContextTranslateCTM(context, 0, image.height());
    CGContextScaleCTM(context, 1, -1);
    const qreal scaleX = image.width() / canvas.width();
    const qreal scaleY = image.height() / canvas.height();
    // Pieces meeting on a fractional pixel leave a visible seam.
    for (const auto &[piece, target] : pieces(screen, pressed)) {
        const QRectF pixels(QPointF(qRound(target.left() * scaleX), qRound(target.top() * scaleY)),
                            QPointF(qRound(target.right() * scaleX),
                                    qRound(target.bottom() * scaleY)));
        drawPdf(context, piece.pdf, pixels);
    }
    CGContextRelease(context);
    return image;
}

} // Ios::Internal
