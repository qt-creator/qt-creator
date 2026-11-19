// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <coreplugin/inavigationwidgetfactory.h>

QT_BEGIN_NAMESPACE
class QJsonObject;
QT_END_NAMESPACE

namespace Alien::Internal {

class ExtensionHost;

// What a view contributes for when it is empty is a few lines of text with
// command and web links in them. Those, inline code and the line breaks are
// all the Markdown that carries meaning there.
QString welcomeAsRichText(const QString &contents);
void openWelcomeLink(ExtensionHost *host, const QString &link);
QString viewHeaderText(const QString &name, const QJsonObject &header);

// A sidebar navigation view backed by an in-host TreeDataProvider. Children are
// fetched lazily over JSON-RPC as the user expands nodes.
class AlienTreeViewFactory final : public Core::INavigationWidgetFactory
{
public:
    AlienTreeViewFactory(ExtensionHost *host, const QString &viewId, const QString &displayName);

    Core::NavigationView createWidget() override;

private:
    ExtensionHost *m_host;
    QString m_viewId;
};

} // namespace Alien::Internal
