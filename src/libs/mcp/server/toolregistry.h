// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "mcpserver_global.h"

#include "../schemas/schema_2025_11_25.h"
#include "mcpserver.h"

#include <QList>
#include <QStringList>

namespace Mcp {

class MCPSERVER_EXPORT ToolRegistry : public QObject
{
    Q_OBJECT
public:
    static void registerTool(
        const Generated::Schema::_2025_11_25::Tool &tool,
        const Server::ToolInterfaceCallback &callback);
    static void registerTool(
        const Generated::Schema::_2025_11_25::Tool &tool, const Server::ToolCallback &callback);

    static const ToolRegistry &instance();

    struct Instructions
    {
        QString paragraph;
        QByteArray onlyWithHeader;
        QStringList forTools;
        QString audience;
    };

    // Adds a paragraph to the instructions that a server built on the registry
    // gives its clients, such as when to use the tools of one plugin. With
    // onlyWithHeader, only clients whose request carries that header get it.
    // With forTools, it is left out while any of those tools is not enabled.
    // audience says in words for the user which clients get it.
    static void addInstructions(
        const QString &paragraph,
        const QByteArray &onlyWithHeader = {},
        const QStringList &forTools = {},
        const QString &audience = {});
    // The paragraphs for a request with the given headers.
    static QStringList instructions(const Server::RequestHeader &requestHeader);
    // Every paragraph that was added, whoever gets it.
    static QList<Instructions> allInstructions();

    static void enableTool(const QString &toolName, bool enabled);
    static bool isToolEnabled(const QString &toolName);
    static QList<Schema::Tool> registeredTools();

    // Invokes a registered tool by name and returns its result. Intended for
    // tests; an asynchronous (ToolInterface) tool that has not answered by the
    // time its callback returns is an error.
    static Utils::Result<Schema::CallToolResult> callToolForTests(
        const QString &name, const Schema::CallToolRequestParams &params);
    // The same for a tool that may answer later. onResult is called at most
    // once, when and wherever the tool answers, and never if the tool drops its
    // ToolInterface without answering.
    // requestHeaders stand in for the headers of the HTTP request that made the
    // call, as ToolInterface::requestHeader() reports them.
    static void callToolForTests(
        const QString &name,
        const Schema::CallToolRequestParams &params,
        const ToolInterface::FinishCallback &onResult,
        const QMap<QByteArray, QByteArray> &requestHeaders = {});

signals:
    void toolRegistered();
    void toolEnabled(const QString &toolName, bool enabled);
};

class MCPSERVER_EXPORT AutoRegisteringServer : public Server, public QObject
{
public:
    AutoRegisteringServer(Generated::Schema::_2025_11_25::Implementation serverInfo);

    // The server's own instructions, which come before those of the registry.
    void setOwnInstructions(const QString &instructions);
    QString ownInstructions() const { return m_ownInstructions; }

private:
    std::size_t m_nTools = 0;
    QString m_ownInstructions;
};

} // namespace Mcp
