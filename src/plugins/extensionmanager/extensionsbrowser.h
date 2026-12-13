// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QWidget>

#include <utils/stylehelper.h>

QT_FORWARD_DECLARE_CLASS(QLabel)
QT_FORWARD_DECLARE_CLASS(QUrl)

namespace ExtensionManager::Internal {

class ExtensionsModel;

class ExtensionsBrowser final : public QWidget
{
    Q_OBJECT

public:
    ExtensionsBrowser(ExtensionsModel *model, QWidget *parent = nullptr);
    ~ExtensionsBrowser();

    void setFilter(const QString &filter);

    void adjustToWidth(const int width);
    QSize sizeHint() const override;

    int extraListViewWidth() const; // Space for scrollbar, etc.

    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

    QModelIndex currentIndex() const;
    void selectIndex(const QModelIndex &index);
    bool selectId(const QString &id); // Returns whether id was found and selected.

signals:
    void itemSelected(const QModelIndex &current, const QModelIndex &previous);

private:
    void fetchExtensions();

    class ExtensionsBrowserPrivate *d = nullptr;
};

constexpr static QSize iconBgSizeSmall{40, 50};
constexpr static QSize iconBgSizeBig{68, 68};
enum Size {
    SizeSmall,
    SizeBig,
};
QPixmap itemIcon(const QModelIndex &index, Size size);
QPixmap itemBadge(const QModelIndex &index, Size size);

QUrl remoteRepositoryUrl(const QString &entry);

constexpr static int bigSpacing = Utils::StyleHelper::SpacingTokens::PrimitiveXl;

} // ExtensionManager::Internal
