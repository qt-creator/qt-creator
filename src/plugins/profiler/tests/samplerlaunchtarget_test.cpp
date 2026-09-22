// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "samplerlaunchtarget_test.h"

#include <profiler/callstacksampler.h>
#include <profiler/perfsampler.h>
#include <profiler/profilerrecorder.h>
#include <profiler/qmlprofilersampler.h>

#include <utils/commandline.h>
#include <utils/filepath.h>
#include <utils/id.h>
#include <utils/qtcsettings.h>
#include <utils/result.h>

#include <QHash>
#include <QTest>

#include <memory>

using namespace Utils;

namespace Profiler::Internal {

static const FilePath userExecutable = FilePath::fromString("/user/app");
static const QString userArguments = "-u";
static const FilePath userWorkingDirectory = FilePath::fromString("/user/wd");

static CommandLine commandLineTarget()
{
    return {FilePath::fromString("/cli/app"), "-x", CommandLine::Raw};
}

static std::unique_ptr<SamplerSettings> createSettings(Id id)
{
    if (id == SamplerIds::CallStack)
        return std::make_unique<CallStackSamplerSettings>();
    if (id == SamplerIds::Perf) {
        auto settings = std::make_unique<PerfSamplerSettings>();
        settings->perfSettings.callgraphMode.setValue(1); // "fp", which needs no libdw.
        return settings;
    }
    if (id == SamplerIds::Qml)
        return std::make_unique<QmlProfilerSamplerSettings>();
    return {};
}

// The alternative to launching that a backend offers, if any.
static BoolAspect *startModeAspect(Id id, SamplerSettings *settings)
{
    if (id == SamplerIds::CallStack)
        return &static_cast<CallStackSamplerSettings *>(settings)->attach;
    if (id == SamplerIds::Perf)
        return &static_cast<PerfSamplerSettings *>(settings)->attach;
    if (id == SamplerIds::Qml)
        return &static_cast<QmlProfilerSamplerSettings *>(settings)->connectToServer;
    return nullptr;
}

// A target the user set up themselves, in a mode other than launching where
// the backend has one.
static void setUserTarget(Id id, SamplerSettings *settings)
{
    settings->executable.setValue(userExecutable);
    settings->arguments.setValue(userArguments);
    settings->workingDirectory.setValue(userWorkingDirectory);
    settings->seededExecutable.setValue(FilePath());
    settings->seededArguments.setValue({});
    settings->seededWorkingDirectory.setValue(FilePath());
    if (BoolAspect *mode = startModeAspect(id, settings))
        mode->setValue(true);
}

class SamplerLaunchTargetTest final : public QObject
{
    Q_OBJECT

private slots:
    // The tests write the backends' settings; put back what was there.
    void init()
    {
        m_savedSettings.clear();
        QtcSettings &settings = Utils::userSettings();
        for (const QString &key : settings.allKeys())
            m_savedSettings.insert(key, settings.value(keyFromString(key)));
    }

    void cleanup()
    {
        QtcSettings &settings = Utils::userSettings();
        for (const QString &key : settings.allKeys()) {
            if (!m_savedSettings.contains(key))
                settings.remove(keyFromString(key));
        }
        for (auto it = m_savedSettings.cbegin(); it != m_savedSettings.cend(); ++it) {
            if (settings.value(keyFromString(it.key())) != it.value())
                settings.setValue(keyFromString(it.key()), it.value());
        }
    }

    void testSetLaunchTarget_data() { addBackendRows(); }

    void testSetLaunchTarget()
    {
        QFETCH(QByteArray, backend);
        const Id id = Id::fromName(backend);
        const std::unique_ptr<SamplerSettings> settings = createSettings(id);
        setUserTarget(id, settings.get());

        settings->setLaunchTarget(commandLineTarget());

        QCOMPARE(settings->executable(), commandLineTarget().executable());
        QCOMPARE(settings->arguments(), commandLineTarget().arguments());
        QCOMPARE(settings->workingDirectory(), userWorkingDirectory);
        QVERIFY(!startModeAspect(id, settings.get())->value());
        const Result<std::shared_ptr<RecordingSession>> session = settings->createSession();
        QVERIFY_RESULT(session);
        QVERIFY((*session)->launchCommand);
        QCOMPARE((*session)->launchCommand->executable(), commandLineTarget().executable());
    }

    void testSetLaunchTargetIsNotSaved_data() { addBackendRows(); }

    void testSetLaunchTargetIsNotSaved()
    {
        QFETCH(QByteArray, backend);
        const Id id = Id::fromName(backend);
        const std::unique_ptr<SamplerSettings> settings = createSettings(id);
        setUserTarget(id, settings.get());
        settings->setLaunchTarget(commandLineTarget());
        settings->writeSettings();

        const std::unique_ptr<SamplerSettings> restarted = createSettings(id);
        restarted->readSettings();
        QCOMPARE(restarted->executable(), userExecutable);
        QCOMPARE(restarted->arguments(), userArguments);
        QCOMPARE(restarted->workingDirectory(), userWorkingDirectory);
        QVERIFY(restarted->seededExecutable().isEmpty());
        QVERIFY(restarted->seededArguments().isEmpty());
        QVERIFY(startModeAspect(id, restarted.get())->value());

        // A field changed after the override holds the user's choice again.
        const FilePath typed = FilePath::fromString("/typed/app");
        settings->executable.setValue(typed);
        settings->writeSettings();
        const std::unique_ptr<SamplerSettings> typedOver = createSettings(id);
        typedOver->readSettings();
        QCOMPARE(typedOver->executable(), typed);
        QCOMPARE(typedOver->arguments(), userArguments);
    }

    void testSeedAfterSetLaunchTarget()
    {
        ProfilerRecorder recorder;
        const QList<SamplerSettings *> all = allSettings(recorder);
        QVERIFY(!all.isEmpty());
        for (const Id id : recorder.backendIds()) {
            if (SamplerSettings *settings = recorder.backendById(id)->settings())
                setUserTarget(id, settings);
        }

        recorder.setLaunchTarget(commandLineTarget());
        recorder.seedLaunchTarget({}, {});
        for (SamplerSettings *settings : all) {
            QVERIFY(settings->executable().isEmpty());
            QVERIFY(settings->arguments().isEmpty());
            QCOMPARE(settings->workingDirectory(), userWorkingDirectory);
        }

        const FilePath typed = FilePath::fromString("/typed/app");
        for (SamplerSettings *settings : all)
            settings->executable.setValue(typed);
        recorder.seedLaunchTarget({FilePath::fromString("/seeded/app"), "-s", CommandLine::Raw},
                                  {});
        for (SamplerSettings *settings : all) {
            QCOMPARE(settings->executable(), typed);
            QCOMPARE(settings->arguments(), QString("-s"));
        }
    }

    // What the standalone tool does across two runs: --launch once, then a
    // plain start, which seeds an empty target.
    void testRestartAfterSetLaunchTarget()
    {
        {
            ProfilerRecorder recorder;
            QVERIFY(!allSettings(recorder).isEmpty());
            for (const Id id : recorder.backendIds()) {
                if (SamplerSettings *settings = recorder.backendById(id)->settings())
                    setUserTarget(id, settings);
            }
            recorder.writeSettings();
            recorder.setLaunchTarget(commandLineTarget());
            recorder.writeSettings();
        }

        ProfilerRecorder recorder;
        recorder.seedLaunchTarget({}, {});
        for (const Id id : recorder.backendIds()) {
            SamplerSettings *settings = recorder.backendById(id)->settings();
            if (!settings)
                continue;
            QCOMPARE(settings->executable(), userExecutable);
            QCOMPARE(settings->arguments(), userArguments);
            if (BoolAspect *mode = startModeAspect(id, settings))
                QVERIFY(mode->value());
        }
    }

private:
    static void addBackendRows()
    {
        QTest::addColumn<QByteArray>("backend");
        QTest::newRow("callstack") << QByteArray(SamplerIds::CallStack);
        QTest::newRow("perf") << QByteArray(SamplerIds::Perf);
        QTest::newRow("qml") << QByteArray(SamplerIds::Qml);
    }

    static QList<SamplerSettings *> allSettings(const ProfilerRecorder &recorder)
    {
        QList<SamplerSettings *> result;
        for (const Id id : recorder.backendIds()) {
            if (SamplerSettings *settings = recorder.backendById(id)->settings())
                result << settings;
        }
        return result;
    }

    QHash<QString, QVariant> m_savedSettings;
};

QObject *createSamplerLaunchTargetTest()
{
    return new SamplerLaunchTargetTest;
}

} // namespace Profiler::Internal

#include "samplerlaunchtarget_test.moc"
