// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/hostosinfo.h>
#include <utils/pathchooser.h>

#include <QDir>
#include <QMetaMethod>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QWidget>

#include <memory>
#include <vector>

using namespace Utils;

class tst_PathChooser : public QObject
{
    Q_OBJECT

private slots:
    void testSilenceWhileBeingDestroyed();
    void testForeignConnectionsAreLeftAlone();
    void testExpandPathOnUnknownDevice();
    void testDefaultSuffix_data();
    void testDefaultSuffix();
    void testDefaultSuffixTrailingSeparator();
};

// A chooser deleted while it holds the focus - what a settings panel does to its
// subwidgets when it rebuilds them - clears that focus from its destructor, which
// makes the line edit emit. Every signal of this class is relayed from the line
// edit, so a receiver would be handed a chooser that is already being destroyed.
void tst_PathChooser::testSilenceWhileBeingDestroyed()
{
    if (HostOsInfo::isMacHost())
        QSKIP("Segfaults on the macOS CI machines - re-enable once that is understood.");

    auto parent = new QWidget;
    auto chooser = new PathChooser(parent);
    // An unacceptable input keeps the line edit from emitting on focus-out at all,
    // so an empty path would let this test pass no matter what.
    chooser->setFilePath(FilePath::fromString(QDir::tempPath()));
    parent->show();
    QVERIFY(QTest::qWaitForWindowActive(parent));

    chooser->setFocus();
    QVERIFY(chooser->hasFocus()); // Without focus there is nothing to emit from.

    std::vector<std::unique_ptr<QSignalSpy>> spies;
    const QMetaObject *metaObject = &PathChooser::staticMetaObject;
    for (int i = metaObject->methodOffset(); i < metaObject->methodCount(); ++i) {
        const QMetaMethod method = metaObject->method(i);
        if (method.methodType() != QMetaMethod::Signal)
            continue;
        spies.push_back(std::make_unique<QSignalSpy>(chooser, method));
        QVERIFY2(spies.back()->isValid(), method.methodSignature());
    }
    QVERIFY(!spies.empty());

    delete chooser;

    for (const std::unique_ptr<QSignalSpy> &spy : spies)
        QCOMPARE(spy->count(), 0);

    delete parent;
}

static QStringList s_warnings;

// Silencing the relays must not take anyone else's connections to the line edit
// with it. A wildcard disconnect does, and Qt warns about dropping destroyed().
void tst_PathChooser::testForeignConnectionsAreLeftAlone()
{
    s_warnings.clear();
    const QtMessageHandler previous = qInstallMessageHandler(
        [](QtMsgType type, const QMessageLogContext &, const QString &message) {
            if (type == QtWarningMsg && message.startsWith("QObject::"))
                s_warnings << message;
        });
    const QScopeGuard restore([previous] { qInstallMessageHandler(previous); });

    auto parent = new QWidget;
    auto chooser = new PathChooser(parent);
    chooser->setFilePath(FilePath::fromString(QDir::tempPath()));

    bool lineEditDestroyed = false;
    QObject::connect(chooser->lineEdit(), &QObject::destroyed, [&lineEditDestroyed] {
        lineEditDestroyed = true;
    });

    delete chooser;

    QVERIFY(lineEditDestroyed);
    QVERIFY2(s_warnings.isEmpty(), qPrintable(s_warnings.join(", ")));

    delete parent;
}

static QStringList s_softAsserts;

// A remote path that is still being typed names a device that does not exist (yet).
void tst_PathChooser::testExpandPathOnUnknownDevice()
{
    DeviceFileHooks hooks;
    hooks.environment = [](const FilePath &filePath) -> Result<Environment> {
        return ResultError("No device found for path " + filePath.toUserOutput());
    };
    hooks.isSameDevice = [](const FilePath &lhs, const FilePath &rhs) {
        return lhs.scheme() == rhs.scheme() && lhs.host() == rhs.host();
    };
    DeviceFileHooks::setupDeviceFileHooks(hooks);

    s_softAsserts.clear();
    const QtMessageHandler previous = qInstallMessageHandler(
        [](QtMsgType, const QMessageLogContext &, const QString &message) {
            if (message.startsWith("SOFT ASSERT"))
                s_softAsserts << message;
        });
    const QScopeGuard restore([previous] { qInstallMessageHandler(previous); });

    const FilePath input = FilePath::fromString("ssh://nohost/tmp/x");
    const FilePath expanded
        = PathChooser::expandPath(input, nullptr, {}, {}, PathChooserKind::Directory);

    QCOMPARE(expanded, input);
    QVERIFY2(s_softAsserts.isEmpty(), qPrintable(s_softAsserts.join(", ")));
}

void tst_PathChooser::testDefaultSuffix_data()
{
    QTest::addColumn<PathChooserKind>("kind");
    QTest::addColumn<QString>("filter");
    QTest::addColumn<QString>("fileName");
    QTest::addColumn<QString>("expectedError");
    QTest::addColumn<QString>("fileNameAfterEditing");

    const PathChooserKind save = PathChooserKind::SaveFile;
    const QString ui = "UI Files (*.ui)";
    QTest::newRow("missing") << save << ui << "foo" << "lacks the extension" << "foo.ui";
    QTest::newRow("other") << save << ui << "foo.txt" << "" << "foo.txt";
    QTest::newRow("several") << save << "A (*.a);;B (*.b)" << "foo" << "" << "foo";
    QTest::newRow("literal") << save << "Doxygen (Doxyfile)" << "Doxyfile" << "" << "Doxyfile";
    QTest::newRow("all") << save << "All Files (*.*)" << "foo" << "" << "foo";
    QTest::newRow("bare") << save << "*.ui" << "foo" << "lacks the extension" << "foo.ui";
    QTest::newRow("existing")
        << PathChooserKind::File << ui << "foo" << "does not exist" << "foo";
}

void tst_PathChooser::testDefaultSuffix()
{
    QFETCH(PathChooserKind, kind);
    QFETCH(QString, filter);
    QFETCH(QString, fileName);
    QFETCH(QString, expectedError);
    QFETCH(QString, fileNameAfterEditing);

    PathChooser chooser;
    chooser.setExpectedKind(kind);
    chooser.setPromptDialogFilter(filter);
    chooser.setFilePath(FilePath::fromString(QDir::tempPath()) / fileName);

    if (expectedError.isEmpty())
        QTRY_VERIFY2(chooser.isValid(), qPrintable(chooser.errorMessage()));
    else
        QTRY_VERIFY2(chooser.errorMessage().contains(expectedError),
                     qPrintable(chooser.errorMessage()));
    QCOMPARE(chooser.filePath().fileName(), fileName);

    emit chooser.lineEdit()->editingFinished();
    QCOMPARE(chooser.filePath().fileName(), fileNameAfterEditing);
}

void tst_PathChooser::testDefaultSuffixTrailingSeparator()
{
    PathChooser chooser;
    chooser.setExpectedKind(PathChooserKind::SaveFile);
    chooser.setPromptDialogFilter("UI Files (*.ui)");
    const QString text = QDir::tempPath() + "/dir/";
    chooser.lineEdit()->setText(text);

    emit chooser.lineEdit()->editingFinished();
    QCOMPARE(chooser.lineEdit()->text(), text);
}

QTEST_MAIN(tst_PathChooser)

#include "tst_pathchooser.moc"
