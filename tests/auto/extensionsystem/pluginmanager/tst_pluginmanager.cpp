// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <extensionsystem/pluginmanager.h>
#include <extensionsystem/pluginspec.h>
#include <extensionsystem/iplugin.h>

#include <utils/algorithm.h>
#include <utils/qtcsettings_p.h>

#include <QObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

using namespace ExtensionSystem;
using namespace Utils;
using namespace Utils::Internal;

class SignalReceiver;

class tst_PluginManager : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void addRemoveObjects();
    void getObject();
    void getObjectAfterShutdown();
    void circularPlugins();
    void correctPlugins1();
    void unloadSoftLoadable();
    void unloadKeepsWhatWasNotOfferedForIt();
    void unloadAsynchronous();
    void unloadRefusedForOptionalDependent();
    void loadRefusedForOptionalDependent();
    void unloadWhileAnotherFinishes();
    void shutdownWhileUnloading();
    void failingDependencyAtStartup();
    void failingDependencyAtRuntime();

private:
    PluginManager *m_pm;
    QSignalSpy *m_objectAdded;
    QSignalSpy *m_aboutToRemoveObject;
    QSignalSpy *m_pluginsChanged;
};

class MyClass1 : public QObject
{
    Q_OBJECT
};

class MyClass2 : public QObject
{
    Q_OBJECT
};

class MyClass11 : public MyClass1
{
    Q_OBJECT
};

static Utils::FilePath pluginFolder(const QLatin1String &folder)
{
    return Utils::FilePath::fromUserInput(QLatin1String(PLUGINMANAGER_TESTS_DIR)) / folder;
}

void tst_PluginManager::init()
{
    m_pm = new PluginManager;
    SettingsSetup::setupSettings(new QtcSettings, new QtcSettings);
    PluginManager::setPluginIID(QLatin1String("plugin"));
    m_objectAdded = new QSignalSpy(m_pm, &PluginManager::objectAdded);
    m_aboutToRemoveObject = new QSignalSpy(m_pm, &PluginManager::aboutToRemoveObject);
    m_pluginsChanged = new QSignalSpy(m_pm, &PluginManager::pluginsChanged);
}

void tst_PluginManager::cleanup()
{
    if (m_pm) {
        PluginManager::shutdown();
        SettingsSetup::destroySettings();
        delete m_pm;
        m_pm = nullptr;
    }
    delete m_objectAdded;
    delete m_aboutToRemoveObject;
    delete m_pluginsChanged;
}

void tst_PluginManager::addRemoveObjects()
{
    QObject *object1 = new QObject;
    QObject *object2 = new QObject;
    QCOMPARE(PluginManager::allObjects().size(), 0);
    PluginManager::addObject(object1);
    QCOMPARE(m_objectAdded->count(), 1);
    QCOMPARE(m_objectAdded->at(0).first().value<QObject *>(), object1);
    QCOMPARE(m_aboutToRemoveObject->count(), 0);
    QVERIFY(PluginManager::allObjects().contains(object1));
    QVERIFY(!PluginManager::allObjects().contains(object2));
    QCOMPARE(PluginManager::allObjects().size(), 1);
    PluginManager::addObject(object2);
    QCOMPARE(m_objectAdded->count(), 2);
    QCOMPARE(m_objectAdded->at(1).first().value<QObject *>(), object2);
    QCOMPARE(m_aboutToRemoveObject->count(), 0);
    QVERIFY(PluginManager::allObjects().contains(object1));
    QVERIFY(PluginManager::allObjects().contains(object2));
    QCOMPARE(PluginManager::allObjects().size(), 2);
    PluginManager::removeObject(object1);
    QCOMPARE(m_objectAdded->count(), 2);
    QCOMPARE(m_aboutToRemoveObject->count(), 1);
    QCOMPARE(m_aboutToRemoveObject->at(0).first().value<QObject *>(), object1);
    QVERIFY(!PluginManager::allObjects().contains(object1));
    QVERIFY(PluginManager::allObjects().contains(object2));
    QCOMPARE(PluginManager::allObjects().size(), 1);
    PluginManager::removeObject(object2);
    QCOMPARE(m_objectAdded->count(), 2);
    QCOMPARE(m_aboutToRemoveObject->count(), 2);
    QCOMPARE(m_aboutToRemoveObject->at(1).first().value<QObject *>(), object2);
    QVERIFY(!PluginManager::allObjects().contains(object1));
    QVERIFY(!PluginManager::allObjects().contains(object2));
    QCOMPARE(PluginManager::allObjects().size(), 0);
    delete object1;
    delete object2;
}

void tst_PluginManager::getObject()
{
    MyClass2 *object2 = new MyClass2;
    MyClass11 *object11 = new MyClass11;
    MyClass2 *object2b = new MyClass2;
    const QString objectName = QLatin1String("OBJECTNAME");
    object2b->setObjectName(objectName);
    PluginManager::addObject(object2);
    QCOMPARE(PluginManager::getObject<MyClass11>(), static_cast<MyClass11 *>(0));
    QCOMPARE(PluginManager::getObject<MyClass1>(), static_cast<MyClass1 *>(0));
    QCOMPARE(PluginManager::getObject<MyClass2>(), object2);
    PluginManager::addObject(object11);
    QCOMPARE(PluginManager::getObject<MyClass11>(), object11);
    QCOMPARE(PluginManager::getObject<MyClass1>(), qobject_cast<MyClass1 *>(object11));
    QCOMPARE(PluginManager::getObject<MyClass2>(), object2);
    QCOMPARE(PluginManager::getObjectByName(objectName), static_cast<QObject *>(0));
    PluginManager::addObject(object2b);
    QCOMPARE(PluginManager::getObjectByName(objectName), object2b);
    QCOMPARE(PluginManager::getObject<MyClass2>(
                 [&objectName](MyClass2 *obj) { return obj->objectName() == objectName;}), object2b);
    PluginManager::removeObject(object2);
    PluginManager::removeObject(object11);
    PluginManager::removeObject(object2b);
    delete object2;
    delete object11;
    delete object2b;
}

void tst_PluginManager::getObjectAfterShutdown()
{
    // Tearing down the PluginManager nulls its private object pool and clears
    // the instance pointer. Pool accessors must still be callable afterwards,
    // for objects whose destructors run at static-destruction time, after
    // ~PluginManager.
    PluginManager::shutdown();
    SettingsSetup::destroySettings();
    delete m_pm;
    m_pm = nullptr;
    QVERIFY(!PluginManager::instance());
    QCOMPARE(PluginManager::getObjectByName("whatever"), nullptr);
    QCOMPARE(PluginManager::allObjects(), QObjectList());
    QCOMPARE(PluginManager::getObject<MyClass1>(), nullptr);
    QObject dummy;
    PluginManager::addObject(&dummy);
    QCOMPARE(PluginManager::allObjects(), QObjectList());
    PluginManager::removeObject(&dummy);
}

// QVERIFY2 evaluates its message whether or not the check holds, and asking a
// Result that succeeded for its error asserts.
static QString errorOf(const Result<> &result)
{
    return result ? QString() : result.error();
}

static void expectLoadRefusal(const char *id)
{
    QTest::ignoreMessage(
        QtWarningMsg,
        QRegularExpression(QString("cannot load %1 after it or a plugin it needs was unloaded")
                               .arg(QLatin1String(id))));
}

void tst_PluginManager::unloadSoftLoadable()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("softloadableplugins"))});
    PluginManager::loadPlugins();
    PluginSpec *dependency = PluginManager::specById("softplugin2");
    PluginSpec *dependent = PluginManager::specById("softplugin1");
    QVERIFY(dependency && dependent);
    QCOMPARE(dependency->state(), PluginSpec::Running);
    QCOMPARE(dependent->state(), PluginSpec::Running);

    // softplugin3 is disabled. Nothing is touched if one of the set is not running.
    PluginSpec *never = PluginManager::specById("softplugin3");
    QVERIFY(never);
    const Result<> partly = PluginManager::unloadPluginsAtRuntime({dependent, never});
    QVERIFY(!partly);
    QVERIFY2(errorOf(partly).contains("Not running: softplugin3"), qPrintable(errorOf(partly)));
    QCOMPARE(dependent->state(), PluginSpec::Running);

    // Taking out what something running still needs would leave that one with a
    // dependency that is gone.
    const Result<> refused = PluginManager::unloadPluginsAtRuntime({dependency});
    QVERIFY(!refused);
    QVERIFY2(errorOf(refused).contains("Still needed by: softplugin1"),
             qPrintable(errorOf(refused)));
    QCOMPARE(dependency->state(), PluginSpec::Running);
    QVERIFY2(!dependency->hasError(), qPrintable(dependency->errorString()));

    // softplugin1 runs a task that only ends when cancelled. It has to have
    // waited for it in aboutToShutdown() before the instance is deleted.
    QTest::failOnWarning("softplugin1: task still running at destruction");
    const Result<> unloaded = PluginManager::unloadPluginsAtRuntime({dependent});
    QVERIFY2(unloaded, qPrintable(errorOf(unloaded)));
    QCOMPARE(dependent->state(), PluginSpec::Deleted);
    QVERIFY(!Utils::contains(PluginManager::allObjects(), [](QObject *obj) {
        return obj->objectName() == "MySoftPlugin1";
    }));

    // With nothing needing it any more, the dependency can follow. It shuts
    // down asynchronously, and is deleted when it reports that it finished.
    const Result<> both = PluginManager::unloadPluginsAtRuntime({dependency});
    QVERIFY2(both, qPrintable(errorOf(both)));
    QTRY_COMPARE(dependency->state(), PluginSpec::Deleted);

    QVERIFY(!PluginManager::unloadPluginsAtRuntime({dependency}));

    // The library stays mapped and the instance is gone, so loading is refused.
    expectLoadRefusal("softplugin2");
    expectLoadRefusal("softplugin1");
    PluginManager::loadPluginsAtRuntime({dependent, dependency});
    QCOMPARE(dependent->state(), PluginSpec::Deleted);
    QCOMPARE(dependency->state(), PluginSpec::Deleted);
    QVERIFY(!Utils::contains(PluginManager::allObjects(), [](QObject *obj) {
        return obj->objectName().startsWith("MySoftPlugin");
    }));

    // One that never ran is refused too when what it needs is gone. It is
    // disabled, so only the refusal itself shows that the check fired.
    QCOMPARE_LT(never->state(), PluginSpec::Loaded);
    expectLoadRefusal("softplugin3");
    PluginManager::loadPluginsAtRuntime({never});
    QCOMPARE_LT(never->state(), PluginSpec::Loaded);
}

void tst_PluginManager::unloadKeepsWhatWasNotOfferedForIt()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("correctplugins1"))});
    PluginManager::loadPlugins();
    PluginSpec *spec = PluginManager::specById("plugin1");
    QVERIFY(spec);
    QCOMPARE(spec->state(), PluginSpec::Running);
    QVERIFY(!spec->isSoftLoadable());

    // Nothing depends on this one, so only its own metadata stands between it
    // and being taken out. It is left as it was, without an error of its own.
    const Result<> refused = PluginManager::unloadPluginsAtRuntime({spec});
    QVERIFY(!refused);
    QVERIFY2(errorOf(refused).contains("Not soft-loadable: plugin1"),
             qPrintable(errorOf(refused)));
    QCOMPARE(spec->state(), PluginSpec::Running);
    QVERIFY2(!spec->hasError(), qPrintable(spec->errorString()));
}

void tst_PluginManager::unloadAsynchronous()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("slowplugins"))});
    PluginManager::loadPlugins();
    PluginSpec *base = PluginManager::specById("slowbase");
    PluginSpec *slow = PluginManager::specById("slowplugin");
    PluginSpec *optional = PluginManager::specById("slowoptional");
    QVERIFY(base && slow && optional);
    QCOMPARE(base->state(), PluginSpec::Running);
    QCOMPARE(slow->state(), PluginSpec::Running);

    // The call does not wait. Neither is deleted yet, as the one that is
    // still stopping needs the other.
    const Result<> unloaded = PluginManager::unloadPluginsAtRuntime({base, slow});
    QVERIFY2(unloaded, qPrintable(errorOf(unloaded)));
    QCOMPARE(slow->state(), PluginSpec::Stopped);
    QCOMPARE(base->state(), PluginSpec::Stopped);

    const Result<> needed = PluginManager::unloadPluginsAtRuntime({base});
    QVERIFY(!needed);
    QVERIFY2(errorOf(needed).contains("Still needed by: slowplugin"), qPrintable(errorOf(needed)));

    // Its instance is still there, so neither it nor what uses it can be loaded.
    expectLoadRefusal("slowplugin");
    PluginManager::loadPluginsAtRuntime({slow});
    QCOMPARE(slow->state(), PluginSpec::Stopped);
    optional->setEnabledBySettings(true);
    expectLoadRefusal("slowoptional");
    PluginManager::loadPluginsAtRuntime({optional});
    QCOMPARE_LT(optional->state(), PluginSpec::Loaded);

    emit slow->plugin()->asynchronousShutdownFinished();
    QTRY_COMPARE(slow->state(), PluginSpec::Deleted);
    QCOMPARE(base->state(), PluginSpec::Deleted);
}

void tst_PluginManager::unloadRefusedForOptionalDependent()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("slowplugins"))});
    PluginManager::loadPlugins();
    PluginSpec *slow = PluginManager::specById("slowplugin");
    PluginSpec *optional = PluginManager::specById("slowoptional");
    QVERIFY(slow && optional);
    optional->setEnabledBySettings(true);
    PluginManager::loadPluginsAtRuntime({optional});
    QCOMPARE(optional->state(), PluginSpec::Running);

    const Result<> refused = PluginManager::unloadPluginsAtRuntime({slow});
    QVERIFY(!refused);
    QVERIFY2(errorOf(refused).contains("Still needed by: slowoptional"),
             qPrintable(errorOf(refused)));
    QCOMPARE(slow->state(), PluginSpec::Running);

    // Let slowplugin come down, so cleanup() does not wait for the timeout.
    QVERIFY(PluginManager::unloadPluginsAtRuntime({optional}));
    QVERIFY(PluginManager::unloadPluginsAtRuntime({slow}));
    emit slow->plugin()->asynchronousShutdownFinished();
    QTRY_COMPARE(slow->state(), PluginSpec::Deleted);
}

void tst_PluginManager::loadRefusedForOptionalDependent()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("slowplugins"))});
    PluginManager::loadPlugins();
    PluginSpec *slow = PluginManager::specById("slowplugin");
    PluginSpec *optional = PluginManager::specById("slowoptional");
    QVERIFY(slow && optional);
    QCOMPARE_LT(optional->state(), PluginSpec::Loaded);

    QVERIFY(PluginManager::unloadPluginsAtRuntime({slow}));
    emit slow->plugin()->asynchronousShutdownFinished();
    QTRY_COMPARE(slow->state(), PluginSpec::Deleted);

    // It would call into a library whose instance is gone.
    optional->setEnabledBySettings(true);
    expectLoadRefusal("slowoptional");
    PluginManager::loadPluginsAtRuntime({optional});
    QCOMPARE_LT(optional->state(), PluginSpec::Loaded);
}

void tst_PluginManager::unloadWhileAnotherFinishes()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("slowplugins"))});
    PluginManager::loadPlugins();
    PluginSpec *base = PluginManager::specById("slowbase");
    PluginSpec *slow = PluginManager::specById("slowplugin");
    PluginSpec *optional = PluginManager::specById("slowoptional");
    QVERIFY(base && slow && optional);
    optional->setEnabledBySettings(true);
    PluginManager::loadPluginsAtRuntime({optional});
    QCOMPARE(optional->state(), PluginSpec::Running);

    // slowoptional stops last and runs the event loop. slowplugin reports
    // there that it finished. Nothing may be deleted before all have stopped.
    QTest::failOnWarning("slowoptional: deleted during aboutToShutdown");
    QTimer::singleShot(0, slow->plugin(), &IPlugin::asynchronousShutdownFinished);
    const Result<> unloaded = PluginManager::unloadPluginsAtRuntime({base, slow, optional});
    QVERIFY2(unloaded, qPrintable(errorOf(unloaded)));
    QCOMPARE(optional->state(), PluginSpec::Deleted);
    QCOMPARE(slow->state(), PluginSpec::Deleted);
    QCOMPARE(base->state(), PluginSpec::Deleted);
}

void tst_PluginManager::shutdownWhileUnloading()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("slowplugins"))});
    PluginManager::loadPlugins();
    PluginSpec *base = PluginManager::specById("slowbase");
    PluginSpec *slow = PluginManager::specById("slowplugin");
    QVERIFY(base && slow);
    QVERIFY(PluginManager::unloadPluginsAtRuntime({base, slow}));
    QCOMPARE(slow->state(), PluginSpec::Stopped);

    // The shutdown waits for the plugin that is still stopping, and no longer.
    QTest::failOnWarning(QRegularExpression("Shutdown did not succeed"));
    QTimer::singleShot(0, slow->plugin(), &IPlugin::asynchronousShutdownFinished);
    PluginManager::shutdown();
    QCOMPARE(slow->state(), PluginSpec::Deleted);
    QCOMPARE(base->state(), PluginSpec::Deleted);
}

void tst_PluginManager::circularPlugins()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("circularplugins"))});
    PluginManager::loadPlugins();
    const PluginSpecs plugins = PluginManager::plugins();
    QCOMPARE(plugins.count(), 3);
    for (PluginSpec *spec : plugins) {
        if (spec->id() == "plugin1") {
            QVERIFY(spec->hasError());
            QCOMPARE(spec->state(), PluginSpec::Resolved);
            QCOMPARE(spec->plugin(), static_cast<IPlugin *>(0));
        } else if (spec->id() == "plugin2") {
            QVERIFY2(!spec->hasError(), qPrintable(spec->errorString()));
            QCOMPARE(spec->state(), PluginSpec::Running);
        } else if (spec->id() == "plugin3") {
            QVERIFY(spec->hasError());
            QCOMPARE(spec->state(), PluginSpec::Resolved);
            QCOMPARE(spec->plugin(), static_cast<IPlugin *>(0));
        }
    }
}

void tst_PluginManager::correctPlugins1()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("correctplugins1"))});
    PluginManager::loadPlugins();
    bool specError = false;
    bool runError = false;
    const PluginSpecs plugins = PluginManager::plugins();
    for (PluginSpec *spec : plugins) {
        if (spec->hasError()) {
            qDebug() << spec->filePath();
            qDebug() << spec->errorString();
        }
        specError = specError || spec->hasError();
        runError = runError || (spec->state() != PluginSpec::Running);
    }
    QVERIFY(!specError);
    QVERIFY(!runError);
    bool plugin1running = false;
    bool plugin2running = false;
    bool plugin3running = false;
    const QList<QObject *> objs = PluginManager::allObjects();
    for (QObject *obj : objs) {
        if (obj->objectName() == "MyPlugin1_running")
            plugin1running = true;
        else if (obj->objectName() == "MyPlugin2_running")
            plugin2running = true;
        else if (obj->objectName() == "MyPlugin3_running")
            plugin3running = true;
    }
    QVERIFY(plugin1running);
    QVERIFY(plugin2running);
    QVERIFY(plugin3running);
}

static PluginSpec *pluginById(const QString &id)
{
    for (PluginSpec *spec : PluginManager::plugins()) {
        if (spec->id() == id)
            return spec;
    }
    return nullptr;
}

void tst_PluginManager::failingDependencyAtStartup()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("failingdependency"))});
    PluginSpec *failing = pluginById("failing");
    PluginSpec *dependent = pluginById("dependent");
    QVERIFY(failing);
    QVERIFY(dependent);

    PluginManager::loadPlugins();
    QVERIFY(failing->hasError());
    QVERIFY(dependent->hasError());
    QVERIFY(dependent->state() != PluginSpec::Running);
}

void tst_PluginManager::failingDependencyAtRuntime()
{
    PluginManager::setPluginPaths({pluginFolder(QLatin1String("failingdependency"))});
    PluginSpec *failing = pluginById("failing");
    PluginSpec *dependent = pluginById("dependent");
    QVERIFY(failing);
    QVERIFY(dependent);

    dependent->setEnabledBySettings(false);
    PluginManager::loadPlugins();
    QVERIFY(failing->hasError());
    QCOMPARE(failing->state(), PluginSpec::Deleted);
    QVERIFY(!dependent->hasError());

    dependent->setEnabledBySettings(true);
    PluginManager::loadPluginsAtRuntime({dependent});
    QVERIFY(dependent->hasError());
    QVERIFY(dependent->state() != PluginSpec::Running);
}

QTEST_GUILESS_MAIN(tst_PluginManager)

#include "tst_pluginmanager.moc"

