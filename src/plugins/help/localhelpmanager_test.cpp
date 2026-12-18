// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#ifdef WITH_TESTS

#include "localhelpmanager_test.h"

#include "helpviewer.h"
#include "localhelpmanager.h"

#include <coreplugin/helpmanager.h>

#include <utils/filepath.h>
#include <utils/qtcprocess.h>
#include <utils/temporarydirectory.h>

#include <QDesktopServices>
#include <QFile>
#include <QHelpEngine>
#include <QLibraryInfo>
#include <QScopeGuard>
#include <QTest>

#include <utility>

using namespace Utils;

namespace Help::Internal {

// Verifies that a dark Qt Creator theme substitutes a dark stylesheet for the
// documentation's default light one, so every help viewer backend follows the theme,
// and that the figures it serves are told which page they are drawn on.
class LocalHelpManagerTest final : public QObject
{
    Q_OBJECT

public slots:
    void openUrl(const QUrl &url) { m_openedUrls.append(url); }

private slots:
    void testDarkDocumentationCss();
    void testDarkThemeSvg();
    void testExternalAppForMissingFile();

private:
    QList<QUrl> m_openedUrls;
};

void LocalHelpManagerTest::testDarkDocumentationCss()
{
    QFile bundled(":/help/offline-dark.css");
    QVERIFY(bundled.open(QIODevice::ReadOnly));
    const QByteArray darkCss = bundled.readAll();
    QVERIFY(!darkCss.isEmpty());

    // No documentation is registered in the test, so the request for the dark
    // stylesheet falls back to the one bundled with Qt Creator.
    const QUrl cssUrl("qthelp://org.qt-project.example/doc/style/offline.css");
    const LocalHelpManager::HelpData dark = LocalHelpManager::helpData(cssUrl, true);
    QCOMPARE(dark.mimeType, QString("text/css"));
    QCOMPARE(dark.data, darkCss);

    // The simple stylesheet (served to JavaScript-less viewers) is substituted too.
    const QUrl simpleUrl("qthelp://org.qt-project.example/doc/style/offline-simple.css");
    QCOMPARE(LocalHelpManager::helpData(simpleUrl, true).data, darkCss);

    // A light theme leaves the stylesheet request untouched.
    QVERIFY(LocalHelpManager::helpData(cssUrl, false).data != darkCss);
}

void LocalHelpManagerTest::testDarkThemeSvg()
{
    // A drawing that names no class of its own is given one.
    QCOMPARE(darkThemeSvg("<svg width=\"8\"><g/></svg>"),
             QByteArray("<svg class=\"dark\" width=\"8\"><g/></svg>"));

    // One that already names a class is added to: a second class attribute would not be XML.
    QCOMPARE(darkThemeSvg("<svg class=\"figure\" width=\"8\"/>"),
             QByteArray("<svg class=\"figure dark\" width=\"8\"/>"));

    // An attribute value may hold the '>' that would otherwise end the start tag.
    QCOMPARE(darkThemeSvg("<svg aria-label=\"a &gt; b\" id='a>b'/>"),
             QByteArray("<svg class=\"dark\" aria-label=\"a &gt; b\" id='a>b'/>"));

    // The prolog is left as it was: an entity declared in the internal subset of the DOCTYPE
    // and used on the root, as Illustrator writes them, still resolves.
    const QByteArray illustrator
        = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
          "<!-- Generator: Adobe Illustrator, \302\251 2026 -->\n"
          "<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.1//EN\" \"svg11.dtd\" [\n"
          "\t<!ENTITY ns_svg \"http://www.w3.org/2000/svg\">\n"
          "]>\n"
          "<svg xmlns=\"&ns_svg;\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" width=\"8\">\n"
          "<image xlink:href=\"a.png\"/>\n"
          "</svg>\n";
    const QByteArray themed = darkThemeSvg(illustrator);
    QVERIFY(themed.contains("<svg class=\"dark\" xmlns=\"&ns_svg;\" xmlns:xlink="));
    // Nothing but the root start tag is touched, and the comment before it holds a character
    // that is two bytes long, where a byte offset and a character offset part ways.
    const QByteArray added = " class=\"dark\"";
    QCOMPARE(themed.size(), illustrator.size() + added.size());
    const qsizetype root = illustrator.indexOf("<svg ");
    QCOMPARE(themed.left(root), illustrator.left(root));
    QVERIFY(themed.endsWith("<image xlink:href=\"a.png\"/>\n</svg>\n"));

    // A byte order mark is not part of the markup.
    QCOMPARE(darkThemeSvg("\357\273\277<svg/>"), QByteArray("\357\273\277<svg class=\"dark\"/>"));

    // A root element that carries a prefix is still the root element.
    QCOMPARE(darkThemeSvg("<svg:svg xmlns:svg=\"http://www.w3.org/2000/svg\"/>"),
             QByteArray("<svg:svg class=\"dark\" xmlns:svg=\"http://www.w3.org/2000/svg\"/>"));

    // What does not read as an SVG document is handed back as it came: a drawing is never
    // made worse than it was.
    for (const QByteArray &untouched : {QByteArray("<html><body/></html>"),
                                        QByteArray("\037\213\010compressed svgz"),
                                        QByteArray("<svg width=\"8\""),
                                        QByteArray("<!-- unterminated <svg/>"),
                                        QByteArray()}) {
        QCOMPARE(darkThemeSvg(untouched), untouched);
    }
}

void LocalHelpManagerTest::testExternalAppForMissingFile()
{
    const FilePath generator = FilePath::fromString(
        QLibraryInfo::path(QLibraryInfo::LibraryExecutablesPath)).pathAppended("qhelpgenerator")
        .withExecutableSuffix();
    if (!generator.isExecutableFile())
        QSKIP("qhelpgenerator is not available.");

    TemporaryDirectory dir("helptest");
    const FilePath qhp = dir.filePath("test.qhp");
    const FilePath qch = dir.filePath("test.qch");
    QVERIFY(dir.filePath("index.html").writeFileContents("<html><body>Index</body></html>"));
    QVERIFY(dir.filePath("data.zip").writeFileContents("Data"));
    QVERIFY(qhp.writeFileContents(R"(<?xml version="1.0" encoding="UTF-8"?>
<QtHelpProject version="1.0">
  <namespace>org.qt-project.qtcreator.externaltest</namespace>
  <virtualFolder>doc</virtualFolder>
  <filterSection>
    <toc><section title="Index" ref="index.html"/></toc>
    <files><file>index.html</file><file>data.zip</file></files>
  </filterSection>
</QtHelpProject>
)"));
    Process process;
    process.setCommand({generator, {qhp.path(), "-o", qch.path()}});
    process.runBlocking();
    QCOMPARE(process.exitCode(), 0);

    // The help manager updates the collection in a thread, and a concurrent writer fails.
    // Registering through it queues behind those updates.
    const QString nameSpace = "org.qt-project.qtcreator.externaltest";
    const QHelpEngineCore &engine = LocalHelpManager::helpEngine();
    const auto isRegistered = [&engine, &nameSpace] {
        LocalHelpManager::setupGuiHelpEngine();
        return engine.registeredDocumentations().contains(nameSpace);
    };
    Core::HelpManager::registerDocumentation({qch});
    // Destroyed before dir, so the documentation is gone before its file is.
    const auto unregister = qScopeGuard([&qch, &isRegistered] {
        Core::HelpManager::unregisterDocumentation({qch});
        std::ignore = QTest::qWaitFor([&isRegistered] { return !isRegistered(); }, 30000);
    });
    QTRY_VERIFY_WITH_TIMEOUT(isRegistered(), 30000);

    m_openedUrls.clear();
    QDesktopServices::setUrlHandler("file", this, "openUrl");
    const auto unsetHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler("file"); });

    // A file that is not a page is handed to the system.
    const QString base = "qthelp://org.qt-project.qtcreator.externaltest/doc/";
    QVERIFY(HelpViewer::launchWithExternalApp(QUrl(base + "data.zip")));
    QCOMPARE(m_openedUrls.size(), 1);
    QCOMPARE(FilePath::fromUrl(m_openedUrls.first()).fileContents().value_or(QByteArray()),
             QByteArray("Data"));

    // A file the documentation lacks is not, the viewer reports it instead.
    m_openedUrls.clear();
    QVERIFY(!HelpViewer::launchWithExternalApp(QUrl(base + "namespaces")));
    QVERIFY(m_openedUrls.isEmpty());
}

QObject *createLocalHelpManagerTest()
{
    return new LocalHelpManagerTest;
}

} // namespace Help::Internal

#include "localhelpmanager_test.moc"

#endif // WITH_TESTS
