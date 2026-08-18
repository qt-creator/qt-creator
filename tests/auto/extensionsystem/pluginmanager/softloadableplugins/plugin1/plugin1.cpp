// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "plugin1.h"

#include <extensionsystem/pluginmanager.h>

#include <utils/async.h>

#include <QThread>

using namespace SoftPlugin1;

MySoftPlugin1::~MySoftPlugin1()
{
    if (!m_task.isFinished())
        qWarning("softplugin1: task still running at destruction");
    ExtensionSystem::PluginManager::removeObject(m_object);
}

void MySoftPlugin1::initialize()
{
    m_object = new QObject(this);
    m_object->setObjectName("MySoftPlugin1");
    ExtensionSystem::PluginManager::addObject(m_object);
    m_task = Utils::asyncRun([](QPromise<void> &promise) {
        while (!promise.isCanceled())
            QThread::yieldCurrentThread();
    });
}

ExtensionSystem::IPlugin::ShutdownFlag MySoftPlugin1::aboutToShutdown()
{
    m_task.cancel();
    m_task.waitForFinished();
    return SynchronousShutdown;
}
