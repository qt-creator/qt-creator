// Copyright (C) 2024 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "extensionmanager_test.h"

#include "extensionsbrowser.h"
#include "extensionsmodel.h"

#include <QTest>
#include <QUrl>

namespace ExtensionManager::Internal {

class ExtensionsModelTest final : public QObject
{
    Q_OBJECT

private slots:
    void testRepositoryJsonParser();
    void testRemoteRepositoryUrl_data();
    void testRemoteRepositoryUrl();
};

void ExtensionsModelTest::testRepositoryJsonParser()
{
    ExtensionsModel model;
    model.setRepositoryPaths({testData("defaultdata")});
}

void ExtensionsModelTest::testRemoteRepositoryUrl_data()
{
    QTest::addColumn<QString>("entry");
    QTest::addColumn<bool>("isRemote");
    QTest::addColumn<QString>("host");
    QTest::addColumn<int>("port");
    QTest::addColumn<QString>("userName");
    QTest::addColumn<QString>("password");
    QTest::addColumn<QString>("path");
    QTest::addColumn<QString>("query");

    QTest::newRow("plain") << "https://example.com/repo/registry.zip" << true << "example.com" << -1
                           << "" << "" << "/repo/registry.zip" << "";
    QTest::newRow("port") << "http://example.com:8081/registry.zip" << true << "example.com" << 8081
                          << "" << "" << "/registry.zip" << "";
    QTest::newRow("user info") << "https://user:secret@example.com/repo/registry.zip" << true
                               << "example.com" << -1 << "user" << "secret"
                               << "/repo/registry.zip" << "";
    QTest::newRow("user info and port")
        << "https://user:secret@example.com:8443/registry.zip" << true << "example.com" << 8443
        << "user" << "secret" << "/registry.zip" << "";
    QTest::newRow("user only") << "https://user@example.com/registry.zip" << true << "example.com"
                               << -1 << "user" << "" << "/registry.zip" << "";
    QTest::newRow("query") << "https://example.com/registry.zip?private_token=abc" << true
                           << "example.com" << -1 << "" << "" << "/registry.zip"
                           << "private_token=abc";
    QTest::newRow("surrounding spaces") << "  https://example.com/registry.zip  " << true
                                        << "example.com" << -1 << "" << "" << "/registry.zip"
                                        << "";
    QTest::newRow("windows path") << "C:/extensions/registry" << false << "" << -1 << "" << ""
                                  << "" << "";
    QTest::newRow("unix path") << "/opt/extensions/registry" << false << "" << -1 << "" << ""
                               << "" << "";
    QTest::newRow("file url") << "file:///opt/extensions/registry" << false << "" << -1 << ""
                              << "" << "" << "";
    QTest::newRow("no scheme") << "example.com/registry.zip" << false << "" << -1 << "" << ""
                               << "" << "";
    QTest::newRow("no host") << "https:///registry.zip" << false << "" << -1 << "" << "" << ""
                             << "";
}

void ExtensionsModelTest::testRemoteRepositoryUrl()
{
    QFETCH(QString, entry);
    QFETCH(bool, isRemote);
    QFETCH(QString, host);
    QFETCH(int, port);
    QFETCH(QString, userName);
    QFETCH(QString, password);
    QFETCH(QString, path);
    QFETCH(QString, query);

    const QUrl url = remoteRepositoryUrl(entry);
    QCOMPARE(url.isValid(), isRemote);
    if (!isRemote)
        return;
    QCOMPARE(url.host(), host);
    QCOMPARE(url.port(), port);
    QCOMPARE(url.userName(), userName);
    QCOMPARE(url.password(), password);
    QCOMPARE(url.path(), path);
    QCOMPARE(url.query(), query);
}

QObject *createExtensionsModelTest()
{
    return new ExtensionsModelTest;
}

Utils::FilePath testData(const QString &id)
{
    return Utils::FilePath::fromUserInput(":/extensionmanager/testdata/" + id);
}

} // ExtensionManager::Internal

#include "extensionmanager_test.moc"
