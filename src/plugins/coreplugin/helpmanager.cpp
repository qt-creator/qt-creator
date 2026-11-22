// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "helpmanager_implementation.h"

#include "coreplugin.h"
#include "helplink.h"

#include <extensionsystem/pluginmanager.h>
#include <extensionsystem/pluginspec.h>

#include <utils/appinfo.h>
#include <utils/qtcassert.h>

#include <qapplicationstatic.h>
#include <QUrl>

using namespace Utils;

namespace Core::HelpManager {

// makes sure that plugins can connect to HelpManager signals even if the Help plugin is not loaded
Q_APPLICATION_STATIC(Signals, m_signals)

static Implementation *m_instance = nullptr;

static bool checkInstance()
{
    static bool afterPluginCreation = false;
    if (!afterPluginCreation) {
        using namespace ExtensionSystem;
        IPlugin *plugin = Internal::corePlugin();
        // HelpManager API can only be used after the actual implementation has been created by the
        // Help plugin, so check that the plugins have all been created. That is the case
        // when the Core plugin is initialized.
        PluginSpec *pluginSpec = PluginManager::specForPlugin(plugin);
        afterPluginCreation = (plugin && pluginSpec && pluginSpec->state() >= PluginSpec::Initialized);
        QTC_CHECK(afterPluginCreation);
    }
    return m_instance != nullptr;
}

Signals *Signals::instance()
{
    return m_signals;
}

Implementation::Implementation()
{
    QTC_CHECK(!m_instance);
    m_instance = this;
}

Implementation::~Implementation()
{
    m_instance = nullptr;
}

FilePath documentationPath()
{
    return appInfo().documentation;
}

void registerDocumentation(const FilePaths &files)
{
    if (checkInstance())
        m_instance->registerDocumentation(files);
}

static int m_setupHolds = 0;

void holdSetup()
{
    ++m_setupHolds;
}

void releaseSetup()
{
    QTC_ASSERT(m_setupHolds > 0, return);
    if (--m_setupHolds == 0)
        emit Signals::instance()->setupReleased();
}

bool isSetupHeld()
{
    return m_setupHolds > 0;
}

void unregisterDocumentation(const FilePaths &fileNames)
{
    if (checkInstance())
        m_instance->unregisterDocumentation(fileNames);
}

QList<Core::HelpLink> linksForIdentifier(const QString &id)
{
    return checkInstance() ? m_instance->linksForIdentifier(id) : QList<Core::HelpLink>{};
}

QList<Core::HelpLink> linksForKeyword(const QString &keyword)
{
    return checkInstance() ? m_instance->linksForKeyword(keyword) : QList<Core::HelpLink>{};
}

QByteArray fileData(const QUrl &url)
{
    return checkInstance() ? m_instance->fileData(url) : QByteArray();
}

void showHelpUrl(const QUrl &url, HelpManager::HelpViewerLocation location)
{
    if (checkInstance())
        m_instance->showHelpUrl(url, location);
}

void showHelpUrl(const QString &url, HelpViewerLocation location)
{
    showHelpUrl(QUrl(url), location);
}

void setBlockedDocumentation(const FilePaths &fileNames)
{
    if (checkInstance())
        m_instance->setBlockedDocumentation(fileNames);
}

void addOnlineHelpHandler(const OnlineHelpHandler &handler)
{
    if (checkInstance())
        m_instance->addOnlineHelpHandler(handler);
}

} // Core::HelpManager
