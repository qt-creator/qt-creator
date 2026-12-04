// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyosrunconfiguration_test.h"

#include "harmonyosrunconfiguration.h"

#include <QTest>

namespace HarmonyOs::Internal {

class HarmonyOsRunConfigurationTest final : public QObject
{
    Q_OBJECT

private slots:
    void testApplicationState_data()
    {
        QTest::addColumn<QString>("output");
        QTest::addColumn<ApplicationState>("state");

        QTest::newRow("same process") << "4711\n" << ApplicationState::Running;
        QTest::newRow("no process") << "" << ApplicationState::Ended;
        QTest::newRow("another process") << "4712\n" << ApplicationState::Ended;
        QTest::newRow("no device")
            << "[Fail]ExecuteCommand need connect-key? please confirm a device by help info\n"
            << ApplicationState::Unknown;
    }

    void testApplicationState()
    {
        QFETCH(QString, output);
        QFETCH(ApplicationState, state);
        QCOMPARE(applicationState(output, "4711"), state);
    }

    void testApplicationPoll_data()
    {
        QTest::addColumn<QStringList>("answers");
        QTest::addColumn<bool>("done");
        QTest::addColumn<bool>("deviceLost");

        const QString fail
            = "[Fail]ExecuteCommand need connect-key? please confirm a device by help info";
        QTest::newRow("running") << QStringList{"4711", "4711"} << false << false;
        QTest::newRow("ended") << QStringList{"4711", ""} << true << false;
        QTest::newRow("replaced") << QStringList{"4711", "4712"} << true << false;
        QTest::newRow("passing failure")
            << QStringList{fail, fail, fail, fail, "4711", fail} << false << false;
        QTest::newRow("device gone")
            << QStringList{"4711", fail, fail, fail, fail, fail} << true << true;
        QTest::newRow("no answer at first")
            << QStringList{fail, fail, "4711", "4711"} << false << false;
    }

    void testApplicationPoll()
    {
        QFETCH(QStringList, answers);
        QFETCH(bool, done);
        QFETCH(bool, deviceLost);

        ApplicationPoll poll;
        bool isDone = false;
        for (const QString &answer : std::as_const(answers)) {
            QVERIFY(!isDone);
            isDone = poll.takeAnswer(answer, "4711");
        }
        QCOMPARE(isDone, done);
        QCOMPARE(poll.deviceLost, deviceLost);
        QCOMPARE(poll.seenRunning, answers.contains("4711"));
    }
};

QObject *createHarmonyOsRunConfigurationTest()
{
    return new HarmonyOsRunConfigurationTest;
}

} // namespace HarmonyOs::Internal

#include "harmonyosrunconfiguration_test.moc"
