// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "hostconnection.h"

#include "alientr.h"
#include "hostprotocols.h"

#include <utils/environment.h>
#include <utils/qtcprocess.h>
#include <utils/shutdownguard.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>

using namespace Utils;

namespace Alien::Internal {

HostConnection::HostConnection(QObject *parent)
    : QObject(parent)
{}

HostConnection::~HostConnection()
{
    // Nobody is left to tell: the callbacks belong to objects going down too.
    m_pending.clear();
    stop();
}

void HostConnection::setCommand(const CommandLine &cmd)
{
    m_cmd = cmd;
}

void HostConnection::setWorkingDirectory(const FilePath &dir)
{
    m_workingDirectory = dir;
}

bool HostConnection::isRunning() const
{
    return m_process && m_process->isRunning();
}

void HostConnection::start()
{
    if (m_process)
        stop();

    m_buffer.clear();
    m_process = new Process(this);
    m_process->setProcessMode(ProcessMode::Writer);

    connect(m_process, &Process::readyReadStandardOutput, this, &HostConnection::readOutput);
    connect(m_process, &Process::readyReadStandardError, this, [this] {
        const QString err = m_process->readAllStandardError();
        if (!err.isEmpty())
            qCDebug(logHost).noquote() << err.trimmed();
    });
    connect(m_process, &Process::started, this, &HostConnection::started);
    connect(m_process, &Process::done, this, [this] {
        if (m_process->result() != ProcessResult::FinishedWithSuccess)
            emit errorOccurred(m_process->exitMessage());
        // Whoever is waiting for an answer will not get one, and has to be
        // told rather than left hanging.
        const QHash<int, ResponseCallback> pending = std::exchange(m_pending, {});
        for (const ResponseCallback &callback : pending)
            callback({}, Tr::tr("The extension host stopped."));
        emit finished();
    });

    m_process->setCommand(m_cmd);
    if (!m_workingDirectory.isEmpty())
        m_process->setWorkingDirectory(m_workingDirectory);
    m_process->setEnvironment(m_cmd.executable().deviceEnvironment());

    qCDebug(logHost) << "Starting host:" << m_cmd.toUserOutput();
    m_process->start();
}

QPointer<QObject> HostConnection::stop()
{
    // Stopping on purpose is not the host dying under us: nobody may see
    // finished() for it, least of all while this object is being destroyed.
    if (m_process)
        m_process->disconnect(this);
    QPointer<QObject> ending;
    if (m_process && m_process->isRunning()) {
        // Without its input it deactivates the extensions and ends. Only a
        // host that does not is killed.
        Process *process = std::exchange(m_process, nullptr);
        process->setParent(shutdownGuard());
        connect(process, &Process::done, process, &QObject::deleteLater);
        QTimer::singleShot(1500, process, &Process::kill);
        process->closeWriteChannel();
        ending = process;
    }
    // It may be stopped from one of its own signals.
    if (m_process)
        std::exchange(m_process, nullptr)->deleteLater();
    // Whoever is waiting for an answer will not get one, same as when the
    // host dies.
    const QHash<int, ResponseCallback> pending = std::exchange(m_pending, {});
    for (const ResponseCallback &callback : pending)
        callback({}, Tr::tr("The extension host was stopped."));
    return ending;
}

void HostConnection::readOutput()
{
    m_buffer += m_process->readAllRawStandardOutput();

    int index;
    while ((index = m_buffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_buffer.left(index).trimmed();
        m_buffer.remove(0, index + 1);
        if (line.isEmpty())
            continue;

        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(line, &error);
        if (document.isNull() || !document.isObject()) {
            qCWarning(logHost) << "Cannot parse host message:" << error.errorString() << line;
            continue;
        }
        qCDebug(logHost) << "<--" << line.left(200);
        handleMessage(document.object());
    }
}

void HostConnection::handleMessage(const QJsonObject &message)
{
    const bool hasMethod = message.contains("method");
    const bool hasId = message.contains("id");

    if (hasMethod && hasId) {
        // Inbound request.
        const QString method = message.value("method").toString();
        const int id = message.value("id").toInt();
        const QJsonValue params = message.value("params");

        const auto handler = m_requestHandlers.constFind(method);
        // A late answer goes nowhere once the host it was asked by is gone.
        Responder respond = [self = QPointer<HostConnection>(this),
                             process = QPointer<Process>(m_process),
                             id](const QJsonValue &result, const QString &errorMessage) {
            if (!self || !process || self->m_process != process)
                return;
            QJsonObject response{{"id", id}};
            if (errorMessage.isEmpty())
                response.insert("result", result);
            else
                response.insert("error", QJsonObject{{"code", -32000}, {"message", errorMessage}});
            self->writeMessage(response);
        };
        if (handler == m_requestHandlers.constEnd())
            respond({}, QString("Method not found: %1").arg(method));
        else
            (*handler)(params, respond);
        return;
    }

    if (hasMethod) {
        // Inbound notification.
        const QString method = message.value("method").toString();
        const auto handler = m_notificationHandlers.constFind(method);
        if (handler != m_notificationHandlers.constEnd())
            (*handler)(message.value("params"));
        return;
    }

    if (hasId) {
        // Response to one of our requests.
        const int id = message.value("id").toInt();
        const ResponseCallback callback = m_pending.take(id);
        if (!callback)
            return;
        if (message.contains("error"))
            callback({}, message.value("error").toObject().value("message").toString());
        else
            callback(message.value("result"), {});
    }
}

void HostConnection::writeMessage(QJsonObject message)
{
    // What happens before the host is up is announced to it once it is.
    if (!isRunning())
        return;
    message.insert("jsonrpc", "2.0");
    const QByteArray data = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    qCDebug(logHost) << "-->" << data.left(200).trimmed();
    m_process->writeRaw(data);
}

void HostConnection::sendRequest(const QString &method, const QJsonValue &params,
                                 const ResponseCallback &cb)
{
    if (!isRunning()) {
        if (cb)
            cb({}, Tr::tr("The extension host is not running."));
        return;
    }
    const int id = m_nextId++;
    if (cb)
        m_pending.insert(id, cb);
    writeMessage({{"id", id}, {"method", method}, {"params", params}});
}

void HostConnection::sendNotification(const QString &method, const QJsonValue &params)
{
    writeMessage({{"method", method}, {"params", params}});
}

void HostConnection::setRequestHandler(const QString &method, const RequestHandler &handler)
{
    m_requestHandlers.insert(method, handler);
}

// A modal dialog spins an event loop, which must not run inside the one
// reading the host's output. Opening an editor can show one, too.
HostConnection::RequestHandler HostConnection::queued(QObject *context,
                                                      const RequestHandler &handler)
{
    return [context = QPointer(context), handler](const QJsonValue &params,
                                                  const Responder &respond) {
        if (context)
            QMetaObject::invokeMethod(
                context, [handler, params, respond] { handler(params, respond); },
                Qt::QueuedConnection);
    };
}

void HostConnection::setNotificationHandler(const QString &method, const NotificationHandler &handler)
{
    m_notificationHandlers.insert(method, handler);
}

} // namespace Alien::Internal
