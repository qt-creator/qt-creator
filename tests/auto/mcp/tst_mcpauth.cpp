// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <mcp/server/mcpserver.h>
#include <mcp/server/toolregistry.h>

#include <utils/algorithm.h>

#include <QHostAddress>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

#include <memory>

using namespace Mcp;

static const char token[] = "0123456789abcdef0123456789abcdef";

class TestServer
{
public:
    TestServer()
        : server(Schema::Implementation{}.name("tst_mcpauth").version("1"))
    {}

    ~TestServer() { qDeleteAll(server.boundTcpServers()); }

    bool start()
    {
        auto tcpServer = std::make_unique<QTcpServer>();
        if (!tcpServer->listen(QHostAddress::LocalHost) || !server.bind(tcpServer.get()))
            return false;
        tcpServer.release();
        return true;
    }

    quint16 port() const { return server.boundTcpServers().constFirst()->serverPort(); }

    Server server;
};

// Reads until the end of the response header block, which every answer here
// has; nothing is waited on that the server is not required to send.
static void fetch(quint16 port, const QByteArray &wire, QByteArray *response)
{
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, port);
    QVERIFY(client.waitForConnected());
    client.write(wire);
    QTRY_VERIFY(response->append(client.readAll()).contains("\r\n\r\n"));
}

static QByteArray post(const QByteArray &authorization)
{
    QByteArray wire = "POST / HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    if (!authorization.isEmpty())
        wire += authorization + "\r\n";
    return wire + "\r\n";
}

class tst_McpAuth : public QObject
{
    Q_OBJECT

private slots:
    void servesAnyPeerWithoutToken();
    void refusesMissingToken();
    void refusesWrongToken();
    void refusesTokenOfWrongLength();
    void servesRightToken();
    void acceptsSchemeInAnyCase();
    void servesPreflightWithoutToken();
    void passesRequestHeadersToTools_data();
    void passesRequestHeadersToTools();
    void combinesInstructions_data();
    void combinesInstructions();
    void leavesOutInstructionsOfDisabledTools();
};

// A request that gets past the token check reaches the handler, which refuses
// it for a reason of its own. That reason is what tells the two apart: the
// checks in front of the handler never name a header the handler wants.
static constexpr const char *kReachedHandler = "Missing Accept header";

void tst_McpAuth::servesAnyPeerWithoutToken()
{
    TestServer test;
    QVERIFY(test.start());

    QByteArray response;
    fetch(test.port(), post({}), &response);
    QVERIFY(response.startsWith("HTTP/1.1 400"));
    QVERIFY(response.contains(kReachedHandler));
}

void tst_McpAuth::refusesMissingToken()
{
    TestServer test;
    QVERIFY(test.start());
    test.server.setAuthToken(token);

    QByteArray response;
    fetch(test.port(), post({}), &response);
    QVERIFY(response.startsWith("HTTP/1.1 401"));
    QVERIFY(response.toLower().contains("www-authenticate: bearer"));
    QVERIFY(!response.contains(kReachedHandler));
}

void tst_McpAuth::refusesWrongToken()
{
    TestServer test;
    QVERIFY(test.start());
    test.server.setAuthToken(token);

    QByteArray wrong = token;
    wrong[0] = 'f';

    QByteArray response;
    fetch(test.port(), post("Authorization: Bearer " + wrong), &response);
    QVERIFY(response.startsWith("HTTP/1.1 401"));
    QVERIFY(!response.contains(kReachedHandler));
}

void tst_McpAuth::refusesTokenOfWrongLength()
{
    TestServer test;
    QVERIFY(test.start());
    test.server.setAuthToken(token);

    QByteArray response;
    fetch(test.port(), post(QByteArray("Authorization: Bearer ") + token + "f"), &response);
    QVERIFY(response.startsWith("HTTP/1.1 401"));
    QVERIFY(!response.contains(kReachedHandler));
}

void tst_McpAuth::servesRightToken()
{
    TestServer test;
    QVERIFY(test.start());
    test.server.setAuthToken(token);

    QByteArray response;
    fetch(test.port(), post(QByteArray("Authorization: Bearer ") + token), &response);
    QVERIFY(response.startsWith("HTTP/1.1 400"));
    QVERIFY(response.contains(kReachedHandler));
}

void tst_McpAuth::acceptsSchemeInAnyCase()
{
    TestServer test;
    QVERIFY(test.start());
    test.server.setAuthToken(token);

    QByteArray response;
    fetch(test.port(), post(QByteArray("authorization: bEaReR ") + token), &response);
    QVERIFY(response.startsWith("HTTP/1.1 400"));
    QVERIFY(response.contains(kReachedHandler));
}

// The preflight a browser sends before an authenticated request carries no
// Authorization header of its own, so refusing it would refuse the question
// whether the real request may be sent at all.
void tst_McpAuth::servesPreflightWithoutToken()
{
    TestServer test;
    QVERIFY(test.start());
    test.server.setAuthToken(token);

    QByteArray response;
    fetch(test.port(), "OPTIONS / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", &response);
    QVERIFY(response.startsWith("HTTP/1.1 200"));
}

class NullInspector final : public Inspector
{
public:
    void onSessionStarted(const QString &) final {}
    void onSessionEnded(const QString &) final {}
    std::function<void(QByteArray)> onRequest(const QJsonDocument &, const QString &) final
    {
        return [](const QByteArray &) {};
    }
    void onServerNotification(const QJsonDocument &, const QString &) final {}
    void onClientNotification(const QJsonDocument &, const QString &) final {}
};

static QByteArray mcpPost(const QByteArray &body, const QByteArray &extraHeaders)
{
    return "POST / HTTP/1.1\r\nHost: 127.0.0.1\r\n"
           "Accept: application/json, text/event-stream\r\n"
           "Content-Type: application/json\r\n"
           + extraHeaders + "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n"
           + body;
}

// Sends one request on a connection of its own and reads the answer until it
// contains marker, which the answer carries once it is complete.
static void exchange(quint16 port,
                     const QByteArray &wire,
                     const QByteArray &marker,
                     QByteArray *response)
{
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, port);
    QVERIFY(client.waitForConnected());
    client.write(wire);
    QTRY_VERIFY2_WITH_TIMEOUT(response->append(client.readAll()).contains(marker),
                              response->constData(), 5000);
}

void tst_McpAuth::passesRequestHeadersToTools_data()
{
    QTest::addColumn<bool>("legacy");
    QTest::addColumn<bool>("inspected");
    QTest::newRow("2026-07-28") << false << false;
    QTest::newRow("2026-07-28, inspected") << false << true;
    QTest::newRow("session") << true << false;
    QTest::newRow("session, inspected") << true << true;
}

// A tool sees the headers of the request that called it, which is how a
// client that the server shares with others can say who it is. That holds
// for every revision, and whether or not an inspector watches the traffic.
void tst_McpAuth::passesRequestHeadersToTools()
{
    QFETCH(bool, legacy);
    QFETCH(bool, inspected);

    TestServer test;
    QVERIFY(test.start());
    NullInspector inspector;
    if (inspected)
        test.server.setInspector(&inspector);
    test.server.addTool(
        Schema::Tool{}.name("echo_header").inputSchema(Schema::Tool::InputSchema{}),
        [](const Schema::CallToolRequestParams &, const ToolInterface &toolInterface)
            -> Utils::Result<> {
            const QString value = QString::fromUtf8(toolInterface.requestHeader("X-Caller"));
            toolInterface.finish(Schema::CallToolResult{}.isError(false).addContent(
                Schema::TextContent{}.text("caller=" + value + ";")));
            return Utils::ResultOk;
        });

    QByteArray callHeaders = "x-caller: the-chat\r\n";
    QByteArray callBody;
    if (legacy) {
        const QByteArray init
            = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{)"
              R"("protocolVersion":"2025-11-25","capabilities":{},)"
              R"("clientInfo":{"name":"t","version":"1"}}})";
        QByteArray initResponse;
        exchange(test.port(), mcpPost(init, {}), "protocolVersion", &initResponse);
        QVERIFY(!QTest::currentTestFailed());
        QByteArray sessionId;
        for (const QByteArray &line : initResponse.split('\n')) {
            if (line.toLower().startsWith("mcp-session-id:"))
                sessionId = line.mid(line.indexOf(':') + 1).trimmed();
        }
        QVERIFY2(!sessionId.isEmpty(), initResponse.constData());
        const QByteArray sessionHeaders = "mcp-session-id: " + sessionId
                                          + "\r\nMCP-Protocol-Version: 2025-11-25\r\n";
        QByteArray initializedResponse;
        exchange(test.port(),
                 mcpPost(R"({"jsonrpc":"2.0","method":"notifications/initialized"})",
                         sessionHeaders),
                 "\r\n\r\n",
                 &initializedResponse);
        QVERIFY(!QTest::currentTestFailed());
        callHeaders += sessionHeaders;
        callBody = R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{)"
                   R"("name":"echo_header","arguments":{}}})";
    } else {
        callHeaders += "MCP-Protocol-Version: 2026-07-28\r\n";
        callBody = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{)"
                   R"("name":"echo_header","arguments":{},"_meta":{)"
                   R"("io.modelcontextprotocol/protocolVersion":"2026-07-28",)"
                   R"("io.modelcontextprotocol/clientCapabilities":{},)"
                   R"("io.modelcontextprotocol/clientInfo":{"name":"t","version":"1"}}}})";
    }
    QByteArray response;
    exchange(test.port(), mcpPost(callBody, callHeaders), "caller=", &response);
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY2(response.contains("caller=the-chat;"), response.constData());
}

void tst_McpAuth::combinesInstructions_data()
{
    QTest::addColumn<bool>("discover");
    QTest::addColumn<bool>("withHeader");
    QTest::newRow("initialize") << false << false;
    QTest::newRow("initialize, with header") << false << true;
    QTest::newRow("discover") << true << false;
    QTest::newRow("discover, with header") << true << true;
}

// A server built on the registry gives its own instructions first, then the
// paragraphs that plugins added, including those added after it was made. A
// paragraph meant for the clients that send a header reaches only those.
void tst_McpAuth::combinesInstructions()
{
    QFETCH(bool, discover);
    QFETCH(bool, withHeader);

    AutoRegisteringServer server(Schema::Implementation{}.name("tst_mcpauth").version("1"));
    server.setOwnInstructions("OWN-INSTRUCTIONS");
    static const bool added = [] {
        ToolRegistry::addInstructions("PLUGIN-INSTRUCTIONS");
        ToolRegistry::addInstructions("HEADER-INSTRUCTIONS", "X-Caller");
        return true;
    }();
    Q_UNUSED(added)
    auto tcpServer = std::make_unique<QTcpServer>();
    QVERIFY(tcpServer->listen(QHostAddress::LocalHost));
    QVERIFY(server.bind(tcpServer.get()));
    const quint16 port = tcpServer.release()->serverPort();
    const QScopeGuard deleteTcpServers([&server] { qDeleteAll(server.boundTcpServers()); });

    QByteArray headers = withHeader ? "x-caller: the-chat\r\n" : "";
    QByteArray body;
    QByteArray marker;
    if (discover) {
        headers += "MCP-Protocol-Version: 2026-07-28\r\n";
        body = R"({"jsonrpc":"2.0","id":1,"method":"server/discover","params":{"_meta":{)"
               R"("io.modelcontextprotocol/protocolVersion":"2026-07-28",)"
               R"("io.modelcontextprotocol/clientCapabilities":{},)"
               R"("io.modelcontextprotocol/clientInfo":{"name":"t","version":"1"}}}})";
        marker = "supportedVersions";
    } else {
        body = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{)"
               R"("protocolVersion":"2025-11-25","capabilities":{},)"
               R"("clientInfo":{"name":"t","version":"1"}}})";
        marker = "protocolVersion";
    }
    QByteArray response;
    exchange(port, mcpPost(body, headers), marker, &response);
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY2(response.contains("PLUGIN-INSTRUCTIONS"), response.constData());
    QVERIFY(response.contains("OWN-INSTRUCTIONS"));
    QVERIFY(response.indexOf("OWN-INSTRUCTIONS") < response.indexOf("PLUGIN-INSTRUCTIONS"));
    QCOMPARE(response.contains("HEADER-INSTRUCTIONS"), withHeader);
}

// A paragraph about a tool is not given while the user has disabled that tool,
// nor one meant for a header when there are no headers to ask.
void tst_McpAuth::leavesOutInstructionsOfDisabledTools()
{
    static const bool added = [] {
        ToolRegistry::registerTool(
            Schema::Tool{}.name("tst_needed_tool").inputSchema(Schema::Tool::InputSchema{}),
            Server::ToolCallback([](const Schema::CallToolRequestParams &) {
                return Utils::Result<Schema::CallToolResult>(Schema::CallToolResult{});
            }));
        ToolRegistry::addInstructions("TOOL-INSTRUCTIONS", {}, {"tst_needed_tool"});
        ToolRegistry::addInstructions(
            "HEADER-TOOL-INSTRUCTIONS", "X-Caller", {"tst_needed_tool"}, "the callers");
        return true;
    }();
    Q_UNUSED(added)
    const QScopeGuard enableAgain([] { ToolRegistry::enableTool("tst_needed_tool", true); });
    const Server::RequestHeader withCaller = [](const QByteArray &name) {
        return name.compare("x-caller", Qt::CaseInsensitive) == 0 ? QByteArray("c") : QByteArray();
    };

    QVERIFY(ToolRegistry::instructions(withCaller).contains("TOOL-INSTRUCTIONS"));
    QVERIFY(ToolRegistry::instructions(withCaller).contains("HEADER-TOOL-INSTRUCTIONS"));
    QVERIFY(ToolRegistry::instructions({}).contains("TOOL-INSTRUCTIONS"));
    QVERIFY(!ToolRegistry::instructions({}).contains("HEADER-TOOL-INSTRUCTIONS"));

    ToolRegistry::enableTool("tst_needed_tool", false);
    QVERIFY(!ToolRegistry::instructions(withCaller).contains("TOOL-INSTRUCTIONS"));
    QVERIFY(!ToolRegistry::instructions(withCaller).contains("HEADER-TOOL-INSTRUCTIONS"));

    // The settings list every paragraph, including those left out.
    const QList<ToolRegistry::Instructions> all = ToolRegistry::allInstructions();
    const auto listed = Utils::findOrDefault(all, [](const ToolRegistry::Instructions &i) {
        return i.paragraph == "HEADER-TOOL-INSTRUCTIONS";
    });
    QCOMPARE(listed.paragraph, QString("HEADER-TOOL-INSTRUCTIONS"));
    QCOMPARE(listed.onlyWithHeader, QByteArray("X-Caller"));
    QCOMPARE(listed.forTools, QStringList{"tst_needed_tool"});
    QCOMPARE(listed.audience, QString("the callers"));
}

QTEST_GUILESS_MAIN(tst_McpAuth)

#include "tst_mcpauth.moc"
