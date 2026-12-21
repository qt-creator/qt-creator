// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/fsengine/fileiconprovider.h>

#include <QApplication>
#include <QImage>
#include <QPainter>
#include <QProxyStyle>
#include <QTemporaryDir>
#include <QTest>

using namespace Utils;

// Gives the folder icon a red pixmap in the QIcon::Off state and a blue one in the QIcon::On state
class FolderStyle final : public QProxyStyle
{
public:
    QIcon standardIcon(StandardPixmap standardIcon,
                       const QStyleOption *option,
                       const QWidget *widget) const override
    {
        if (standardIcon != SP_DirIcon)
            return QProxyStyle::standardIcon(standardIcon, option, widget);
        QIcon icon;
        icon.addPixmap(filledPixmap(Qt::red), QIcon::Normal, QIcon::Off);
        icon.addPixmap(filledPixmap(Qt::blue), QIcon::Normal, QIcon::On);
        return icon;
    }

private:
    static QPixmap filledPixmap(const QColor &color)
    {
        QPixmap pixmap(16, 16);
        pixmap.fill(color);
        return pixmap;
    }
};

class tst_FileIconProvider : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void directoryIconKeepsOpenState();

private:
    QTemporaryDir m_dir;
};

void tst_FileIconProvider::initTestCase()
{
    QVERIFY(m_dir.isValid());
    // FileIconProvider keeps the folder icon of the style that it gets it from first
    QApplication::setStyle(new FolderStyle);
}

// Item views paint the icons of expanded items in the QIcon::On state
void tst_FileIconProvider::directoryIconKeepsOpenState()
{
    QImage overlay(16, 16, QImage::Format_ARGB32_Premultiplied);
    overlay.fill(Qt::transparent);
    {
        QPainter painter(&overlay);
        painter.fillRect(8, 8, 8, 8, Qt::green);
    }
    const QString overlayPath = m_dir.filePath("overlay.png");
    QVERIFY(overlay.save(overlayPath));

    const QIcon icon = FileIconProvider::directoryIcon(overlayPath);
    const QSize size(16, 16);
    const QImage closed = icon.pixmap(size, 1.0, QIcon::Normal, QIcon::Off).toImage();
    const QImage open = icon.pixmap(size, 1.0, QIcon::Normal, QIcon::On).toImage();
    QCOMPARE(closed.pixelColor(0, 0), QColor(Qt::red));
    QCOMPARE(open.pixelColor(0, 0), QColor(Qt::blue));
    QCOMPARE(closed.pixelColor(15, 15), QColor(Qt::green));
    QCOMPARE(open.pixelColor(15, 15), QColor(Qt::green));
}

QTEST_MAIN(tst_FileIconProvider)

#include "tst_fileiconprovider.moc"
