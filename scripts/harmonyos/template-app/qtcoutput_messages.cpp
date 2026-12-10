// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_messages.h"

#include <QByteArray>
#include <QString>
#include <QtLogging>

#include <atomic>
#include <cstdio>
#include <tuple>

namespace QtcOutput {

static std::atomic<QtMessageHandler> previousHandler = nullptr;

// Work around the message handler of Qt for HarmonyOS, which writes to hilog only and
// ignores QT_FORCE_STDERR_LOGGING.
static void writeToStandardError(
    QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (const QString formatted = qFormatLogMessage(type, context, message); !formatted.isNull()) {
        const QByteArray line = (formatted + u'\n').toLocal8Bit();
        std::ignore = std::fwrite(line.constData(), 1, line.size(), stderr);
    }
    if (const QtMessageHandler handler = previousHandler.load())
        handler(type, context, message);
}

void copyQtMessagesToStandardError()
{
    previousHandler.store(qInstallMessageHandler(writeToStandardError));
}

} // namespace QtcOutput
