// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "cppmodelmanager_test.h"

#include "builtineditordocumentparser.h"
#include "cppcodemodelsettings.h"
#include "cppeditorconstants.h"
#include "cppindexingsupport.h"
#include "cppindexqueries.h"
#include "cpplocatordata.h"
#include "cppsourceprocessor.h"
#include "cpptoolstestcase.h"
#include "editordocumenthandle.h"
#include "editordocumentprocessor_p.h"
#include "modelmanagertesthelper.h"
#include "projectinfo.h"
#include "symbolfinder.h"

#include <coreplugin/documentmanager.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/fileutils.h>
#include <coreplugin/progressmanager/progressmanager.h>

#include <cplusplus/LookupContext.h>

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectexplorer.h>
#include <projectexplorer/projectmanager.h>
#include <projectexplorer/projectnodes.h>
#include <projectexplorer/target.h>

#include <texteditor/texteditor.h>

#include <utils/async.h>
#include <utils/hostosinfo.h>
#include <utils/qtcassert.h>

#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <memory>

#define VERIFY_DOCUMENT_REVISION(document, expectedRevision) \
    QVERIFY(document); \
    QCOMPARE(document->revision(), expectedRevision);

using namespace ProjectExplorer;
using namespace Utils;

using CPlusPlus::Document;

// FIXME: Clean up the namespaces
using CppEditor::Tests::ModelManagerTestHelper;
using CppEditor::Tests::ProjectOpenerAndCloser;
using CppEditor::Tests::SourceFilesRefreshGuard;
using CppEditor::Tests::TemporaryCopiedDir;
using CppEditor::Tests::TemporaryDir;
using CppEditor::Tests::TestCase;
using CppEditor::Tests::kitWithQt;
using CppEditor::Internal::Tests::VerifyCleanCppModelManager;

Q_DECLARE_METATYPE(CppEditor::ProjectFile)

namespace CppEditor::Internal {
namespace {

inline QString _(const QByteArray &ba) { return QString::fromLatin1(ba, ba.size()); }

static FilePath testDataDir(const QString &subdir)
{
    return FilePath::fromUserInput(SRCDIR "/../../../tests/cppmodelmanager/" + subdir);
}

FilePaths toAbsolutePaths(const QStringList &relativePathList,
                          const TemporaryCopiedDir &temporaryDir)
{
    FilePaths result;
    for (const QString &file : relativePathList)
        result << temporaryDir.absolutePath(file);
    return result;
}

// TODO: When possible, use this helper class in all tests
class ProjectCreator
{
public:
    explicit ProjectCreator(ModelManagerTestHelper *modelManagerTestHelper)
        : modelManagerTestHelper(modelManagerTestHelper)
    {}

    /// 'files' is expected to be a list of file names that reside in 'dir'.
    void create(const QString &name, const QString &dir, const QStringList &files)
    {
        const FilePath projectDir = testDataDir(dir);
        for (const QString &file : files)
            projectFiles << projectDir / file;

        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
        const ProjectFiles rppFiles = Utils::transform<ProjectFiles>(projectFiles,
                [](const FilePath &file) {
            return ProjectFile(file, ProjectFile::classify(file));
        });
        const auto project = modelManagerTestHelper->createProject(
                    name, Utils::FilePath::fromString(dir).pathAppended(name + ".pro"));

        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, rppFiles);
        projectInfo = ProjectInfo::create(ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}),
                                          {part});
    }

    ModelManagerTestHelper *modelManagerTestHelper;
    ProjectInfo::ConstPtr projectInfo;
    FilePaths projectFiles;
};

/// Changes a file on the disk and restores its original contents on destruction
class FileChangerAndRestorer
{
public:
    explicit FileChangerAndRestorer(const Utils::FilePath &filePath)
        : m_filePath(filePath)
    {
    }

    ~FileChangerAndRestorer()
    {
        restoreContents();
    }

    /// Saves the contents also internally so it can be restored on destruction
    Result<QByteArray> readContents()
    {
        const Result<QByteArray> result = m_filePath.fileContents();
        if (result)
            m_originalFileContents = *result;
        return result;
    }

    bool writeContents(const QByteArray &contents) const
    {
        return TestCase::writeFile(m_filePath, contents);
    }

private:
    void restoreContents() const
    {
        TestCase::writeFile(m_filePath, m_originalFileContents);
    }

    QByteArray m_originalFileContents;
    const Utils::FilePath m_filePath;
};

} // anonymous namespace

static ProjectPart::ConstPtr projectPartOfEditorDocument(const FilePath &filePath)
{
    auto *editorDocument = CppModelManager::cppEditorDocument(filePath);
    QTC_ASSERT(editorDocument, return ProjectPart::ConstPtr());
    return EditorDocumentProcessorPrivate::get(editorDocument->processor())
        ->parser()->projectPartInfo().projectPart;
}

/// Check: The preprocessor cleans include and framework paths.
void ModelManagerTest::testPathsAreClean()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata");

    const auto project = helper.createProject(_("test_modelmanager_paths_are_clean"),
                                              Utils::FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
    rpp.setMacros({ProjectExplorer::Macro("OH_BEHAVE", "-1")});
    rpp.setHeaderPaths({HeaderPath::makeUser(dataDir / "include"),
                        HeaderPath::makeFramework(dataDir / "frameworks")});
    const auto part = ProjectPart::create(project->projectFilePath(), rpp);
    const auto pi = ProjectInfo::create(ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}),
                                        {part});

    CppModelManager::updateProjectInfo(pi);

    ProjectExplorer::HeaderPaths headerPaths = CppModelManager::headerPaths();
    QCOMPARE(headerPaths.size(), 2);
    QVERIFY(headerPaths.contains(HeaderPath::makeUser(dataDir / "include")));
    QVERIFY(headerPaths.contains(HeaderPath::makeFramework(dataDir / "frameworks")));
}

/// Check: Frameworks headers are resolved.
void ModelManagerTest::testFrameworkHeaders()
{
    if (Utils::HostOsInfo::isWindowsHost())
        QSKIP("Can't resolve framework soft links on Windows.");

    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata");

    const auto project = helper.createProject(_("test_modelmanager_framework_headers"),
                                              Utils::FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
    rpp.setMacros({{"OH_BEHAVE", "-1"}});
    rpp.setHeaderPaths({HeaderPath::makeUser(dataDir / "include"),
                        HeaderPath::makeFramework(dataDir / "frameworks")});
    const FilePath source =
            dataDir / "sources/test_modelmanager_framework_headers.cpp";
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {ProjectFile(source, ProjectFile::CXXSource)});
    const auto pi = ProjectInfo::create(ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}),
                                        {part});

    CppModelManager::updateProjectInfo(pi).waitForFinished();
    QCoreApplication::processEvents();

    QVERIFY(CppModelManager::snapshot().contains(source));
    Document::Ptr doc = CppModelManager::document(source, DocumentLookup::SnapshotOnly);
    QVERIFY(!doc.isNull());
    CPlusPlus::Namespace *ns = doc->globalNamespace();
    QVERIFY(ns);
    QVERIFY(ns->memberCount() > 0);
    for (unsigned i = 0, ei = ns->memberCount(); i < ei; ++i) {
        CPlusPlus::Symbol *s = ns->memberAt(i);
        QVERIFY(s);
        QVERIFY(s->name());
        const CPlusPlus::Identifier *id = s->name()->asNameId();
        QVERIFY(id);
        QByteArray chars = id->chars();
        QVERIFY(chars.startsWith("success"));
    }
}

/// QTCREATORBUG-9056
/// Check: If the project configuration changes, all project files and their
///        includes have to be reparsed.
void ModelManagerTest::testRefreshAlsoIncludesOfProjectFiles()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata");

    const FilePath testCpp = dataDir / "sources/test_modelmanager_refresh.cpp";
    const FilePath testHeader = dataDir / "sources/test_modelmanager_refresh.h";

    const auto project
            = helper.createProject(_("test_modelmanager_refresh_also_includes_of_project_files"),
                                   Utils::FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
    rpp.setMacros({{"OH_BEHAVE", "-1"}});
    rpp.setHeaderPaths({HeaderPath::makeUser(dataDir / "include")});
    auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                    {ProjectFile(testCpp, ProjectFile::CXXSource)});
    auto pi = ProjectInfo::create(ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}), {part});

    QSet<FilePath> refreshedFiles = helper.updateProjectInfo(pi);
    QCOMPARE(refreshedFiles.size(), 1);
    QVERIFY(refreshedFiles.contains(testCpp));
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    QVERIFY(snapshot.contains(testHeader));
    QVERIFY(snapshot.contains(testCpp));

    Document::Ptr headerDocumentBefore = snapshot.document(testHeader);
    const QList<CPlusPlus::Macro> macrosInHeaderBefore = headerDocumentBefore->definedMacros();
    QCOMPARE(macrosInHeaderBefore.size(), 1);
    QVERIFY(macrosInHeaderBefore.first().name() == "test_modelmanager_refresh_h");

    // Introduce a define that will enable another define once the document is reparsed.
    rpp.setMacros({{"TEST_DEFINE", "1"}});
    part = ProjectPart::create(project->projectFilePath(), rpp, {},
                               {ProjectFile(testCpp, ProjectFile::CXXSource)});
    pi = ProjectInfo::create(ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}), {part});

    refreshedFiles = helper.updateProjectInfo(pi);

    QCOMPARE(refreshedFiles.size(), 1);
    QVERIFY(refreshedFiles.contains(testCpp));
    snapshot = CppModelManager::snapshot();
    QVERIFY(snapshot.contains(testHeader));
    QVERIFY(snapshot.contains(testCpp));

    Document::Ptr headerDocumentAfter = snapshot.document(testHeader);
    const QList<CPlusPlus::Macro> macrosInHeaderAfter = headerDocumentAfter->definedMacros();
    QCOMPARE(macrosInHeaderAfter.size(), 2);
    QVERIFY(macrosInHeaderAfter.at(0).name() == "test_modelmanager_refresh_h");
    QVERIFY(macrosInHeaderAfter.at(1).name() == "TEST_DEFINE_DEFINED");
}

/// QTCREATORBUG-9205
/// Check: When reparsing the same files again, no errors occur
///        (The CppSourceProcessor's already seen files are properly cleared!).
void ModelManagerTest::testRefreshSeveralTimes()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_refresh");

    const FilePath testHeader1 = dataDir / "defines.h";
    const FilePath testHeader2 = dataDir / "header.h";
    const FilePath testCpp = dataDir / "source.cpp";

    const auto project = helper.createProject(_("test_modelmanager_refresh_several_times"),
                                              Utils::FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
    const ProjectFiles files = {
        ProjectFile(testHeader1, ProjectFile::CXXHeader),
        ProjectFile(testHeader2, ProjectFile::CXXHeader),
        ProjectFile(testCpp, ProjectFile::CXXSource)
    };
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, files);
    auto pi = ProjectInfo::create(ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}), {part});
    CppModelManager::updateProjectInfo(pi);

    CPlusPlus::Snapshot snapshot;
    QSet<FilePath> refreshedFiles;
    Document::Ptr document;

    ProjectExplorer::Macros macros = {{"FIRST_DEFINE"}};
    for (int i = 0; i < 2; ++i) {
        // Simulate project configuration change by having different defines each time.
        macros += {"ANOTHER_DEFINE"};
        rpp.setMacros(macros);
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, files);
        pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});

        refreshedFiles = helper.updateProjectInfo(pi);
        QCOMPARE(refreshedFiles.size(), 3);

        QVERIFY(refreshedFiles.contains(testHeader1));
        QVERIFY(refreshedFiles.contains(testHeader2));
        QVERIFY(refreshedFiles.contains(testCpp));

        snapshot = CppModelManager::snapshot();
        QVERIFY(snapshot.contains(testHeader1));
        QVERIFY(snapshot.contains(testHeader2));
        QVERIFY(snapshot.contains(testCpp));

        // No diagnostic messages expected
        document = snapshot.document(testHeader1);
        QVERIFY(document->diagnosticMessages().isEmpty());

        document = snapshot.document(testHeader2);
        QVERIFY(document->diagnosticMessages().isEmpty());

        document = snapshot.document(testCpp);
        QVERIFY(document->diagnosticMessages().isEmpty());
    }
}

/// QTCREATORBUG-9581
/// Check: If nothing has changes, nothing should be reindexed.
void ModelManagerTest::testRefreshTestForChanges()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_refresh");
    const FilePath testCpp = dataDir / "source.cpp";

    const auto project = helper.createProject(_("test_modelmanager_refresh_2"),
                                              Utils::FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {ProjectFile(testCpp, ProjectFile::CXXSource)});
    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});

    // Reindexing triggers a reparsing thread
    helper.resetRefreshedSourceFiles();
    QFuture<void> firstFuture = CppModelManager::updateProjectInfo(pi);
    QVERIFY(firstFuture.isStarted() || firstFuture.isRunning());
    firstFuture.waitForFinished();
    const QSet<FilePath> refreshedFiles = helper.waitForRefreshedSourceFiles();
    QCOMPARE(refreshedFiles.size(), 1);
    QVERIFY(refreshedFiles.contains(testCpp));

    // No reindexing since nothing has changed
    QFuture<void> subsequentFuture = CppModelManager::updateProjectInfo(pi);
    QVERIFY(subsequentFuture.isCanceled());
    QVERIFY(subsequentFuture.isFinished());
}

/// Check: (1) Added project files are recognized and parsed.
/// Check: (2) Removed project files are recognized and purged from the snapshot.
void ModelManagerTest::testRefreshAddedAndPurgeRemoved()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_refresh");

    const FilePath testHeader1 = dataDir / "header.h";
    const FilePath testHeader2 = dataDir / "defines.h";
    const FilePath testCpp = dataDir / "source.cpp";

    const auto project = helper.createProject(_("test_modelmanager_refresh_3"),
                                              Utils::FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
            {{testCpp, ProjectFile::CXXSource},
             {testHeader1, ProjectFile::CXXHeader}});
    auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});

    CPlusPlus::Snapshot snapshot;
    QSet<FilePath> refreshedFiles;

    refreshedFiles = helper.updateProjectInfo(pi);

    QCOMPARE(refreshedFiles.size(), 2);
    QVERIFY(refreshedFiles.contains(testHeader1));
    QVERIFY(refreshedFiles.contains(testCpp));

    snapshot = CppModelManager::snapshot();
    QVERIFY(snapshot.contains(testHeader1));
    QVERIFY(snapshot.contains(testCpp));

    // Now add testHeader2 and remove testHeader1
    const auto newPart = ProjectPart::create(project->projectFilePath(), rpp, {},
            {{testCpp, ProjectFile::CXXSource},
             {testHeader2, ProjectFile::CXXHeader}});
    pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {newPart});

    refreshedFiles = helper.updateProjectInfo(pi);

    // Only the added project file was reparsed
    QCOMPARE(refreshedFiles.size(), 1);
    QVERIFY(refreshedFiles.contains(testHeader2));

    snapshot = CppModelManager::snapshot();
    QVERIFY(snapshot.contains(testHeader2));
    QVERIFY(snapshot.contains(testCpp));
    // The removed project file is not anymore in the snapshot
    QVERIFY(!snapshot.contains(testHeader1));
}

/// Check: Timestamp modified files are reparsed if project files are added or removed
///        while the project configuration stays the same
void ModelManagerTest::testRefreshTimeStampModifiedIfSourcefilesChange()
{
    QFETCH(QString, fileToChange);
    QFETCH(QStringList, initialProjectFiles);
    QFETCH(QStringList, finalProjectFiles);

    TemporaryCopiedDir temporaryDir(testDataDir("testdata_refresh2").path());
    const FilePath filePath = temporaryDir.absolutePath(fileToChange);
    const FilePaths initialProjectFilePaths = toAbsolutePaths(initialProjectFiles, temporaryDir);
    const FilePaths finalProjectFilePaths = toAbsolutePaths(finalProjectFiles, temporaryDir);

    ModelManagerTestHelper helper;

    const auto project = helper.createProject(_("test_modelmanager_refresh_timeStampModified"),
                                              FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::Qt5);
    auto files = Utils::transform<ProjectFiles>(initialProjectFilePaths, [](const FilePath &f) {
        return ProjectFile(f, ProjectFile::CXXSource);
    });
    auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, files);
    auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});

    Document::Ptr document;
    CPlusPlus::Snapshot snapshot;
    QSet<FilePath> refreshedFiles;

    refreshedFiles = helper.updateProjectInfo(pi);

    QCOMPARE(refreshedFiles.size(), initialProjectFilePaths.size());
    snapshot = CppModelManager::snapshot();
    for (const FilePath &file : initialProjectFilePaths) {
        QVERIFY(refreshedFiles.contains(file));
        QVERIFY(snapshot.contains(file));
    }

    document = snapshot.document(filePath);
    const QDateTime lastModifiedBefore = document->lastModified();
    QCOMPARE(document->globalSymbolCount(), 1);
    QCOMPARE(document->globalSymbolAt(0)->name()->identifier()->chars(), "someGlobal");

    // Modify the file
    QTest::qSleep(1000); // Make sure the timestamp is different
    FileChangerAndRestorer fileChangerAndRestorer(filePath);
    const Result<QByteArray> originalContents = fileChangerAndRestorer.readContents();
    QVERIFY(originalContents);
    const QByteArray newFileContentes = originalContents.value_or(QByteArray())
            + "\nint addedOtherGlobal;";
    QVERIFY(fileChangerAndRestorer.writeContents(newFileContentes));

    // Add or remove source file. The configuration stays the same.
    files = Utils::transform<ProjectFiles>(finalProjectFilePaths, [](const FilePath &f) {
        return ProjectFile(f, ProjectFile::CXXSource);
    });
    part = ProjectPart::create(project->projectFilePath(), rpp, {}, files);
    pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});

    refreshedFiles = helper.updateProjectInfo(pi);

    QCOMPARE(refreshedFiles.size(), finalProjectFilePaths.size());
    snapshot = CppModelManager::snapshot();
    for (const FilePath &file : finalProjectFilePaths) {
        QVERIFY(refreshedFiles.contains(file));
        QVERIFY(snapshot.contains(file));
    }
    document = snapshot.document(filePath);
    const QDateTime lastModifiedAfter = document->lastModified();
    QVERIFY(lastModifiedAfter > lastModifiedBefore);
    QCOMPARE(document->globalSymbolCount(), 2);
    QCOMPARE(document->globalSymbolAt(0)->name()->identifier()->chars(), "someGlobal");
    QCOMPARE(document->globalSymbolAt(1)->name()->identifier()->chars(), "addedOtherGlobal");
}

void ModelManagerTest::testRefreshTimeStampModifiedIfSourcefilesChange_data()
{
    QTest::addColumn<QString>("fileToChange");
    QTest::addColumn<QStringList>("initialProjectFiles");
    QTest::addColumn<QStringList>("finalProjectFiles");

    const QString testCpp = QLatin1String("source.cpp");
    const QString testCpp2 = QLatin1String("source2.cpp");

    const QString fileToChange = testCpp;
    const QStringList projectFiles1 = {testCpp};
    const QStringList projectFiles2 = {testCpp, testCpp2};

    // Add a file
    QTest::newRow("case: add project file") << fileToChange << projectFiles1 << projectFiles2;

    // Remove a file
    QTest::newRow("case: remove project file") << fileToChange << projectFiles2 << projectFiles1;
}

/// Check: If a second project is opened, the code model is still aware of
///        files of the first project.
void ModelManagerTest::testSnapshotAfterTwoProjects()
{
    QSet<FilePath> refreshedFiles;
    ModelManagerTestHelper helper;
    ProjectCreator project1(&helper);
    ProjectCreator project2(&helper);

    // Project 1
    project1.create(_("test_modelmanager_snapshot_after_two_projects.1"),
                    _("testdata_project1"),
                    {"foo.h", "foo.cpp",  "main.cpp"});

    refreshedFiles = helper.updateProjectInfo(project1.projectInfo);
    QCOMPARE(refreshedFiles, Utils::toSet(project1.projectFiles));
    const int snapshotSizeAfterProject1 = CppModelManager::snapshot().size();

    for (const FilePath &file : std::as_const(project1.projectFiles))
        QVERIFY(CppModelManager::snapshot().contains(file));

    // Project 2
    project2.create(_("test_modelmanager_snapshot_after_two_projects.2"),
                    _("testdata_project2"),
                    {"bar.h", "bar.cpp",  "main.cpp"});

    refreshedFiles = helper.updateProjectInfo(project2.projectInfo);
    QCOMPARE(refreshedFiles, Utils::toSet(project2.projectFiles));

    const int snapshotSizeAfterProject2 = CppModelManager::snapshot().size();
    QVERIFY(snapshotSizeAfterProject2 > snapshotSizeAfterProject1);
    QVERIFY(snapshotSizeAfterProject2 >= snapshotSizeAfterProject1 + project2.projectFiles.size());

    for (const FilePath &file : std::as_const(project1.projectFiles))
        QVERIFY(CppModelManager::snapshot().contains(file));
    for (const FilePath &file : std::as_const(project2.projectFiles))
        QVERIFY(CppModelManager::snapshot().contains(file));
}

/// Check: (1) For a project with a *.ui file a GeneratedFileSupport object
///            is added for the ui_* file.
/// Check: (2) The CppSourceProcessor can successfully resolve the ui_* file
///            though it might not be actually generated in the build dir.
///

void ModelManagerTest::testExtraeditorsupportUiFiles()
{
    VerifyCleanCppModelManager verify;

    TemporaryCopiedDir temporaryDir(testDataDir("testdata_guiproject1").path());
    QVERIFY(temporaryDir.isValid());
    const FilePath projectFile = temporaryDir.absolutePath("testdata_guiproject1.pro");

    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");
    ProjectOpenerAndCloser projects;
    QVERIFY(projects.open(projectFile, kit));

    // Check working copy.
    // A GeneratedFileSupport object should have been added for the ui_* file.
    WorkingCopy workingCopy = CppModelManager::workingCopy();

    QCOMPARE(workingCopy.size(), 2); // CppModelManager::configurationFileName() and "ui_*.h"

    QStringList fileNamesInWorkinCopy;
    const WorkingCopy::Table &elements = workingCopy.elements();
    for (auto it = elements.cbegin(), end = elements.cend(); it != end; ++it)
        fileNamesInWorkinCopy << it.key().fileName();

    fileNamesInWorkinCopy.sort();
    const QString expectedUiHeaderFileName = _("ui_mainwindow.h");
    QCOMPARE(fileNamesInWorkinCopy.at(0), CppModelManager::configurationFileName().toUrlishString());
    QCOMPARE(fileNamesInWorkinCopy.at(1), expectedUiHeaderFileName);

    // Check CppSourceProcessor / includes.
    // The CppSourceProcessor is expected to find the ui_* file in the working copy.
    const FilePath fileIncludingTheUiFile = temporaryDir.absolutePath("mainwindow.cpp");
    while (!CppModelManager::snapshot().document(fileIncludingTheUiFile))
        QCoreApplication::processEvents();

    const CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    const Document::Ptr document = snapshot.document(fileIncludingTheUiFile);
    QVERIFY(document);
    const FilePaths includedFiles = document->includedFiles();
    QCOMPARE(includedFiles.size(), 2);
    QCOMPARE(includedFiles.at(0).fileName(), _("mainwindow.h"));
    QCOMPARE(includedFiles.at(1).fileName(), _("ui_mainwindow.h"));
}

/// QTCREATORBUG-9828: Locator shows symbols of closed files
/// Check: The garbage collector should be run if the last CppEditor is closed.
void ModelManagerTest::testGcIfLastCppeditorClosed()
{
    ModelManagerTestHelper helper;

    const FilePath file = testDataDir("testdata_guiproject1/main.cpp");

    helper.resetRefreshedSourceFiles();

    // Open a file in the editor
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 0);
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 1);
    QVERIFY(CppModelManager::isCppEditor(editor));
    QVERIFY(CppModelManager::workingCopy().get(file));

    // Wait until the file is refreshed
    helper.waitForRefreshedSourceFiles();

    // Close file/editor
    Core::EditorManager::closeDocuments({editor->document()}, /*askAboutModifiedEditors=*/false);
    helper.waitForFinishedGc();

    // Check: File is removed from the snapshpt
    QVERIFY(!CppModelManager::workingCopy().get(file));
    QVERIFY(!CppModelManager::snapshot().contains(file));
}

/// Check: Files that are open in the editor are not garbage collected.
void ModelManagerTest::testDontGcOpenedFiles()
{
    ModelManagerTestHelper helper;

    const FilePath file = testDataDir("testdata_guiproject1/main.cpp");

    helper.resetRefreshedSourceFiles();

    // Open a file in the editor
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 0);
    Core::IEditor *editor = Core::EditorManager::openEditor(file);
    QVERIFY(editor);
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 1);
    QVERIFY(CppModelManager::isCppEditor(editor));

    // Wait until the file is refreshed and check whether it is in the working copy
    helper.waitForRefreshedSourceFiles();

    QVERIFY(CppModelManager::workingCopy().get(file));

    // Run the garbage collector
    CppModelManager::GC();

    // Check: File is still there
    QVERIFY(CppModelManager::workingCopy().get(file));
    QVERIFY(CppModelManager::snapshot().contains(file));

    // Close editor
    Core::EditorManager::closeDocuments({editor->document()});
    helper.waitForFinishedGc();
    QVERIFY(CppModelManager::snapshot().isEmpty());
}

namespace {
struct EditorCloser {
    Core::IEditor *editor;
    explicit EditorCloser(Core::IEditor *editor): editor(editor) {}
    ~EditorCloser()
    {
        if (editor)
            QVERIFY(TestCase::closeEditorWithoutGarbageCollectorInvocation(editor));
    }
};

QString nameOfFirstDeclaration(const Document::Ptr &doc)
{
    if (doc && doc->globalNamespace()) {
        if (CPlusPlus::Symbol *s = doc->globalSymbolAt(0)) {
            if (CPlusPlus::Declaration *decl = s->asDeclaration()) {
                if (const CPlusPlus::Name *name = decl->name()) {
                    if (const CPlusPlus::Identifier *identifier = name->identifier())
                        return QString::fromUtf8(identifier->chars(), identifier->size());
                }
            }
        }
    }
    return QString();
}
}

void ModelManagerTest::testDefinesPerProject()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_defines");
    const FilePath main1File = dataDir / "main1.cpp";
    const FilePath main2File = dataDir / "main2.cpp";
    const FilePath header = dataDir / "header.h";

    const auto project = helper.createProject(_("test_modelmanager_defines_per_project"),
                                              Utils::FilePath::fromString("blubb.pro"));

    RawProjectPart rpp1;
    rpp1.setProjectFileLocation("project1.projectfile");
    rpp1.setQtVersion(Utils::QtMajorVersion::None);
    rpp1.setMacros({{"SUB1"}});
    rpp1.setHeaderPaths({HeaderPath::makeUser(dataDir / "include")});
    const auto part1 = ProjectPart::create(project->projectFilePath(), rpp1, {},
            {{main1File, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});

    RawProjectPart rpp2;
    rpp2.setProjectFileLocation("project1.projectfile");
    rpp2.setQtVersion(Utils::QtMajorVersion::None);
    rpp2.setMacros({{"SUB2"}});
    rpp2.setHeaderPaths({HeaderPath::makeUser(dataDir / "include")});
    const auto part2 = ProjectPart::create(project->projectFilePath(), rpp2, {},
            {{main2File, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});

    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part1, part2});
    helper.updateProjectInfo(pi);
    QCOMPARE(CppModelManager::snapshot().size(), 4);

    // Open a file in the editor
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 0);

    struct Data {
        QString firstDeclarationName;
        FilePath filePath;
    } d[] = {
        {_("one"), main1File},
        {_("two"), main2File}
    };

    for (auto &i : d) {
        const QString firstDeclarationName = i.firstDeclarationName;

        Core::IEditor *editor = Core::EditorManager::openEditor(i.filePath);
        EditorCloser closer(editor);
        QVERIFY(editor);
        QCOMPARE(Core::DocumentModel::openedDocuments().size(), 1);
        QVERIFY(CppModelManager::isCppEditor(editor));

        Document::Ptr doc = CppModelManager::document(i.filePath, DocumentLookup::SnapshotOnly);
        QCOMPARE(nameOfFirstDeclaration(doc), firstDeclarationName);
    }
}

/// Check: A header that CppSourceProcessor::sourceNeeded() finds already present in the snapshot
/// must not be reused as-is unless none of the macros it actually queried while being parsed
/// (Document::isValidForCurrentEnvironment(), based on macroUses()/undefinedMacroUses()) would
/// resolve differently now. Without that check, when two sibling source files of the same
/// indexing batch textually include the same header under different preprocessor conditions,
/// whichever one is processed first would silently "freeze" the header's content for the rest of
/// the batch, and CppModelManager::GC() could neither detect nor fix it, since the
/// wrongly-inherited includes stay "reachable" forever.
void ModelManagerTest::testStaleHeaderReuseAcrossConfigs_QTCREATORBUG_18800()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_stale_header_reuse");
    const FilePath sharedHeader = dataDir / "shared.h";
    const FilePath onlyWithFlag = dataDir / "onlywithflag.h";
    const FilePath configACpp = dataDir / "configA.cpp";
    const FilePath configBCpp = dataDir / "configB.cpp";

    // Both files are part of the same project and get indexed in the same
    // batch, sharing one CppSourceProcessor. configA.cpp defines FLAG itself
    // before including the shared header, so it legitimately pulls in
    // onlywithflag.h. configB.cpp does not, and is sorted after configA.cpp,
    // so it is processed once shared.h is already sitting in the (shared,
    // in-batch) snapshot with configA.cpp's FLAG-flavored content.
    const auto project = helper.createProject(_("test_modelmanager_stale_header_reuse"),
                                               FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
            {{configACpp, ProjectFile::CXXSource},
             {configBCpp, ProjectFile::CXXSource},
             {sharedHeader, ProjectFile::CXXHeader}});
    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});
    helper.updateProjectInfo(pi);

    QVERIFY(CppModelManager::snapshot().contains(onlyWithFlag));

    // Since configB.cpp never defines FLAG, its translation unit must not
    // (transitively) depend on onlywithflag.h.
    const CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    const QSet<FilePath> reachableFromB = snapshot.allIncludesForDocument(configBCpp);
    QVERIFY2(!reachableFromB.contains(onlyWithFlag),
             "shared.h was reused unchanged from configA.cpp instead of being "
             "reparsed for configB.cpp, which never defines FLAG");
}

/// Check: Document::isValidForCurrentEnvironment()'s own-closure exclusion (see
/// its doc comment in CppDocument.cpp) is an approximation, not a proof: it does
/// not recursively verify that a transitively-included definer's own content is
/// itself free of dependencies on the *outer* translation unit. Here, outer.h
/// uses NESTED_FLAG, which is defined by definer.h - a file outer.h itself
/// #includes, so its definer is (wrongly, in this case) treated as
/// self-contained. But definer.h's own value for NESTED_FLAG actually depends
/// on FLAG, a macro from a sibling file external to outer.h's own closure. This
/// is a known, accepted limitation, not something Document::
/// isValidForCurrentEnvironment() is expected to catch; contrast
/// testStaleHeaderReuseAcrossConfigs_QTCREATORBUG_18800(), the direct case that
/// fix *does* cover.
void ModelManagerTest::testStaleHeaderReuseViaNestedDependency()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_stale_header_reuse_nested");
    const FilePath outerHeader = dataDir / "outer.h";
    const FilePath onlyWithNestedFlag = dataDir / "onlywithnestedflag.h";
    const FilePath configACpp = dataDir / "configA.cpp";
    const FilePath configBCpp = dataDir / "configB.cpp";

    // Both files are part of the same project and get indexed in the same
    // batch. configA.cpp defines FLAG before including outer.h, so
    // NESTED_FLAG (defined by definer.h, based on FLAG) legitimately pulls in
    // onlywithnestedflag.h. configB.cpp does not define FLAG.
    const auto project = helper.createProject(
                _("test_modelmanager_stale_header_reuse_nested"),
                FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
            {{configACpp, ProjectFile::CXXSource},
             {configBCpp, ProjectFile::CXXSource},
             {outerHeader, ProjectFile::CXXHeader}});
    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});
    helper.updateProjectInfo(pi);

    // Exactly one of the two should (transitively) depend on
    // onlywithnestedflag.h: configA.cpp (which defines FLAG) should,
    // configB.cpp (which doesn't) shouldn't - regardless of which of the two
    // happened to be processed first in the batch (index() has no defined
    // order; params.sourceFiles is a QSet). The known limitation makes both
    // configs silently agree instead, whichever way that race goes: outer.h
    // ends up frozen at whichever NESTED_FLAG value was established first,
    // since NESTED_FLAG's definer (definer.h) is part of outer.h's own
    // #include closure, so its actual dependency on FLAG - external to that
    // closure - gets wrongly ignored for the second config either way.
    const CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    const bool reachableFromA =
            snapshot.allIncludesForDocument(configACpp).contains(onlyWithNestedFlag);
    const bool reachableFromB =
            snapshot.allIncludesForDocument(configBCpp).contains(onlyWithNestedFlag);
    QEXPECT_FAIL("", "Known limitation: Document::isValidForCurrentEnvironment()'s "
                 "own-closure exclusion does not verify that a transitively-included "
                 "definer's own content is free of dependencies on the outer "
                 "translation unit", Abort);
    QVERIFY2(reachableFromA != reachableFromB,
             "configA.cpp and configB.cpp ended up agreeing on whether "
             "onlywithnestedflag.h is reachable, because NESTED_FLAG's definer "
             "(definer.h) is part of outer.h's own #include closure and so its "
             "dependency on FLAG, external to that closure, was wrongly ignored");
}

/// Check: a header (h.h) reachable both directly by #include and via a
/// sibling document's (x.h's) own recorded #include - a "diamond" - can end
/// up with its own include guard already active in the environment purely
/// via CppSourceProcessor::mergeEnvironment(), which recurses through x.h's
/// resolvedIncludes() without going through sourceNeeded()/m_included at
/// all. If the direct #include then finds h.h's cached document invalid for
/// an unrelated reason (here: FLAG) and falls through to a real reparse,
/// that reparse hits h.h's own "#ifndef H_H_INCLUDED" with the guard already
/// defined, skips the entire body, and yields an empty document - which
/// must not silently replace the real one (with its unconditional
/// "alwaysHere" declaration) in the snapshot.
///
/// Both configA.cpp and configB.cpp #include "x.h" before "h.h", so the bug
/// reproduces regardless of which of the two is processed first in the
/// batch (index() has no defined order; params.sourceFiles is a QSet):
/// whichever is processed second reaches x.h already cached (from the
/// first), merges h.h's include guard via x.h, and then finds its own direct
/// #include of h.h invalid (FLAG differs) and reparses into that
/// already-guarded environment.
void ModelManagerTest::testStaleHeaderReuseViaDiamondIncludeGuard()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_stale_header_reuse_diamond");
    const FilePath hHeader = dataDir / "h.h";
    const FilePath configACpp = dataDir / "configA.cpp";
    const FilePath configBCpp = dataDir / "configB.cpp";

    const auto project = helper.createProject(
                _("test_modelmanager_stale_header_reuse_diamond"),
                FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
            {{configACpp, ProjectFile::CXXSource},
             {configBCpp, ProjectFile::CXXSource}});
    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});
    helper.updateProjectInfo(pi);

    // alwaysHere is declared unconditionally in h.h, outside of any FLAG
    // check - it must survive regardless of what happens with FLAG or with
    // h.h's own include guard.
    const Document::Ptr hDoc = CppModelManager::snapshot().document(hHeader);
    QVERIFY(hDoc);
    QVERIFY2(hDoc->globalSymbolCount() > 0,
             "h.h was reparsed while its own include guard was already "
             "active (via mergeEnvironment() recursing into it through "
             "x.h's own #include, which bypasses m_included), so the "
             "reparse skipped the entire guarded body and yielded an empty "
             "document, silently replacing the real one in the snapshot");
}

void ModelManagerTest::testPrecompiledHeaders()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_defines");
    const FilePath main1File = dataDir / "main1.cpp";
    const FilePath main2File = dataDir / "main2.cpp";
    const FilePath header = dataDir / "header.h";
    const FilePath pch1File = dataDir / "pch1.h";
    const FilePath pch2File = dataDir / "pch2.h";

    const auto project = helper.createProject(_("test_modelmanager_defines_per_project_pch"),
                                              Utils::FilePath::fromString("blubb.pro"));

    RawProjectPart rpp1;
    rpp1.setProjectFileLocation("project1.projectfile");
    rpp1.setQtVersion(Utils::QtMajorVersion::None);
    rpp1.setPreCompiledHeaders({pch1File});
    rpp1.setHeaderPaths({HeaderPath::makeUser(dataDir / "include")});
    const auto part1 = ProjectPart::create(project->projectFilePath(), rpp1, {},
            {{main1File, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});

    RawProjectPart rpp2;
    rpp2.setProjectFileLocation("project2.projectfile");
    rpp2.setQtVersion(Utils::QtMajorVersion::None);
    rpp2.setPreCompiledHeaders({pch2File});
    rpp2.setHeaderPaths({HeaderPath::makeUser(dataDir / "include")});
    const auto part2 = ProjectPart::create(project->projectFilePath(), rpp2, {},
            {{main2File, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});

    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part1, part2});

    helper.updateProjectInfo(pi);
    QCOMPARE(CppModelManager::snapshot().size(), 4);

    // Open a file in the editor
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 0);

    struct Data {
        QString firstDeclarationName;
        QString firstClassInPchFile;
        FilePath filePath;
    } d[] = {
        {_("one"), _("ClassInPch1"), main1File},
        {_("two"), _("ClassInPch2"), main2File}
    };
    for (auto &i : d) {
        const QString firstDeclarationName = i.firstDeclarationName;
        const QByteArray firstClassInPchFile = i.firstClassInPchFile.toUtf8();
        const FilePath filePath = i.filePath;

        Core::IEditor *editor = Core::EditorManager::openEditor(filePath);
        EditorCloser closer(editor);
        QVERIFY(editor);
        QCOMPARE(Core::DocumentModel::openedDocuments().size(), 1);
        QVERIFY(CppModelManager::isCppEditor(editor));

        auto parser = BuiltinEditorDocumentParser::get(filePath);
        QVERIFY(parser);
        BaseEditorDocumentParser::Configuration config = parser->configuration();
        config.setUsePrecompiledHeaders(true);
        parser->setConfiguration(config);
        parser->update({CppModelManager::workingCopy(), nullptr,Utils::Language::Cxx, false});

        // Check if defines from pch are considered
        Document::Ptr document = CppModelManager::document(filePath, DocumentLookup::SnapshotOnly);
        QCOMPARE(nameOfFirstDeclaration(document), firstDeclarationName);

        // Check if declarations from pch are considered
        CPlusPlus::LookupContext context(document, parser->snapshot());
        const CPlusPlus::Identifier *identifier
            = document->control()->identifier(firstClassInPchFile.data());
        const QList<CPlusPlus::LookupItem> results = context.lookup(identifier,
                                                                    document->globalNamespace());
        QVERIFY(!results.isEmpty());
        QVERIFY(results.first().declaration()->type()->asClassType());
    }
}

void ModelManagerTest::testDefinesPerEditor()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir(_("testdata_defines"));
    const FilePath main1File = dataDir / "main1.cpp";
    const FilePath main2File = dataDir / "main2.cpp";
    const FilePath header = dataDir / "header.h";

    const auto project = helper.createProject(_("test_modelmanager_defines_per_editor"),
                                              Utils::FilePath::fromString("blubb.pro"));

    RawProjectPart rpp1;
    rpp1.setQtVersion(Utils::QtMajorVersion::None);
    rpp1.setHeaderPaths({HeaderPath::makeUser(dataDir / "include")});
    const auto part1 = ProjectPart::create(project->projectFilePath(), rpp1, {},
            {{main1File, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});

    RawProjectPart rpp2;
    rpp2.setQtVersion(Utils::QtMajorVersion::None);
    rpp2.setHeaderPaths({HeaderPath::makeUser(dataDir / "include")});
    const auto part2 = ProjectPart::create(project->projectFilePath(), rpp2, {},
            {{main2File, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});

    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part1, part2});
    helper.updateProjectInfo(pi);

    QCOMPARE(CppModelManager::snapshot().size(), 4);

    // Open a file in the editor
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 0);

    struct Data {
        QString editorDefines;
        QString firstDeclarationName;
    } d[] = {
        {_("#define SUB1\n"), _("one")},
        {_("#define SUB2\n"), _("two")}
    };
    for (auto &i : d) {
        const QString editorDefines = i.editorDefines;
        const QString firstDeclarationName = i.firstDeclarationName;

        Core::IEditor *editor = Core::EditorManager::openEditor(main1File);
        EditorCloser closer(editor);
        QVERIFY(editor);
        QCOMPARE(Core::DocumentModel::openedDocuments().size(), 1);
        QVERIFY(CppModelManager::isCppEditor(editor));

        const FilePath filePath = editor->document()->filePath();
        const auto parser = BaseEditorDocumentParser::get(filePath);
        BaseEditorDocumentParser::Configuration config = parser->configuration();
        config.setEditorDefines(editorDefines.toUtf8());
        parser->setConfiguration(config);
        parser->update({CppModelManager::workingCopy(), nullptr, Utils::Language::Cxx, false});

        Document::Ptr doc = CppModelManager::document(main1File, DocumentLookup::SnapshotOnly);
        QCOMPARE(nameOfFirstDeclaration(doc), firstDeclarationName);
    }
}

void ModelManagerTest::testUpdateEditorsAfterProjectUpdate()
{
    ModelManagerTestHelper helper;

    const FilePath dataDir = testDataDir("testdata_defines");
    const FilePath fileA = dataDir / "main1.cpp"; // content not relevant
    const FilePath fileB = dataDir / "main2.cpp"; // content not relevant

    // Open file A in editor
    Core::IEditor *editorA = Core::EditorManager::openEditor(fileA);
    QVERIFY(editorA);
    EditorCloser closerA(editorA);
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 1);
    QVERIFY(TestCase::waitForProcessedEditorDocument(fileA));
    ProjectPart::ConstPtr documentAProjectPart = projectPartOfEditorDocument(fileA);
    QVERIFY(!documentAProjectPart->hasProject());

    // Open file B in editor
    Core::IEditor *editorB = Core::EditorManager::openEditor(fileB);
    QVERIFY(editorB);
    EditorCloser closerB(editorB);
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 2);
    QVERIFY(TestCase::waitForProcessedEditorDocument(fileB));
    ProjectPart::ConstPtr documentBProjectPart = projectPartOfEditorDocument(fileB);
    QVERIFY(!documentBProjectPart->hasProject());

    // Switch back to document A
    Core::EditorManager::activateEditor(editorA);

    // Open/update related project
    const auto project
            = helper.createProject(_("test_modelmanager_updateEditorsAfterProjectUpdate"),
                                   Utils::FilePath::fromString("blubb.pro"));
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
        {{fileA, ProjectFile::CXXSource}, {fileB, ProjectFile::CXXSource}});
    const auto pi = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});
    helper.updateProjectInfo(pi);

    // ... and check for updated editor document A
    QVERIFY(TestCase::waitForProcessedEditorDocument(fileA));
    documentAProjectPart = projectPartOfEditorDocument(fileA);
    QCOMPARE(documentAProjectPart->topLevelProject, pi->projectFilePath());

    // Switch back to document B and check if that's updated, too
    Core::EditorManager::activateEditor(editorB);
    QVERIFY(TestCase::waitForProcessedEditorDocument(fileB));
    documentBProjectPart = projectPartOfEditorDocument(fileB);
    QCOMPARE(documentBProjectPart->topLevelProject, pi->projectFilePath());
}

void ModelManagerTest::testRenameIncludes_data()
{
    QTest::addColumn<QString>("oldRelPath");
    QTest::addColumn<QString>("newRelPath");
    QTest::addColumn<bool>("successExpected");

    QTest::addRow("rename in place 1")
        << "subdir1/header1.h" << "subdir1/header1_renamed.h" << true;
    QTest::addRow("rename in place 2")
        << "subdir2/header2.h" << "subdir2/header2_renamed.h" << true;
    QTest::addRow("rename in place 3") << "header.h" << "header_renamed.h" << true;
    QTest::addRow("move up") << "subdir1/header1.h" << "header1_moved.h" << true;
    QTest::addRow("move up (breaks build)") << "subdir2/header2.h" << "header2_moved.h" << false;
    QTest::addRow("move down") << "header.h" << "subdir1/header_moved.h" << true;
    QTest::addRow("move across") << "subdir1/header1.h" << "subdir2/header1_moved.h" << true;
    QTest::addRow("move across (breaks build)")
        << "subdir2/header2.h" << "subdir1/header2_moved.h" << false;
}

void ModelManagerTest::testRenameIncludes()
{
    // Set up project.
    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath sourceDir = testDataDir("testdata_renameheaders");
    const FilePath srcFilePath = FilePath::fromString(sourceDir.path());
    const FilePath projectDir = tmpDir.filePath().pathAppended(srcFilePath.fileName());
    const auto copyResult = srcFilePath.copyRecursively(projectDir);
    if (!copyResult)
        qDebug() << copyResult.error();
    QVERIFY(copyResult);
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");
    const FilePath projectFile = projectDir.pathAppended(projectDir.fileName() + ".pro");
    SourceFilesRefreshGuard refreshGuard;
    ProjectOpenerAndCloser projectMgr;
    const ProjectInfo::ConstPtr projectInfo = projectMgr.open(projectFile, kit);
    QVERIFY(projectInfo);
    QVERIFY(refreshGuard.wait());

    // Verify initial code model state.
    const auto makeAbs = [&](const QStringList &relPaths) {
        return Utils::transform<QSet<FilePath>>(relPaths, [&](const QString &relPath) {
            return projectDir.pathAppended(relPath);
        });
    };
    const QSet<FilePath> allSources = makeAbs({"main.cpp", "subdir1/file1.cpp", "subdir2/file2.cpp"});
    const QSet<FilePath> allHeaders = makeAbs({"header.h", "subdir1/header1.h", "subdir2/header2.h"});
    QCOMPARE(projectInfo->sourceFiles(), allSources + allHeaders);
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    for (const FilePath &srcFile : allSources) {
        QCOMPARE(snapshot.allIncludesForDocument(srcFile), allHeaders);
    }

    // Rename the header.
    QFETCH(QString, oldRelPath);
    QFETCH(QString, newRelPath);
    QFETCH(bool, successExpected);
    const FilePath oldHeader = projectDir.pathAppended(oldRelPath);
    const FilePath newHeader = projectDir.pathAppended(newRelPath);
    refreshGuard.expect(3);
    QVERIFY(ProjectExplorerPlugin::renameFile(oldHeader, newHeader));

    // Verify new code model state.
    QVERIFY(refreshGuard.wait());
    QSet<FilePath> incompleteNewHeadersSet = allHeaders;
    incompleteNewHeadersSet.remove(oldHeader);
    QSet<FilePath> completeNewHeadersSet = incompleteNewHeadersSet;
    completeNewHeadersSet << newHeader;

    snapshot = CppModelManager::snapshot();
    for (const FilePath &srcFile : allSources) {
        const QSet<FilePath> &expectedHeaders = srcFile.fileName() == "main.cpp" && !successExpected
            ? incompleteNewHeadersSet : completeNewHeadersSet;
        QCOMPARE(snapshot.allIncludesForDocument(srcFile), expectedHeaders);
    }
}

// A qmake project with a source file that includes a header, and lib1 and lib2 as its header paths.
class IncludePathProject
{
public:
    bool open(Kit *kit, const QString &source, const QString &header, const QString &include)
    {
        const QByteArray proFile = "TEMPLATE = lib\nTARGET = p\nCONFIG += no_include_pwd\n"
                                   "INCLUDEPATH = lib1 lib2\nSOURCES = " + source.toUtf8()
                                   + "\nHEADERS = " + header.toUtf8() + "\n";
        for (const QString &headerPath : QStringList{"lib1", "lib2"}) {
            if (!(dir() / headerPath).ensureWritableDir())
                return false;
        }
        return write(header, "") && write(source, "#include " + include.toUtf8() + "\n")
            && write("p.pro", proFile) && m_projectMgr.open(dir() / "p.pro", kit)
            && TestCase::waitForFilesInGlobalSnapshot({dir() / source, dir() / header}).size() == 2;
    }

    FilePath dir() const { return m_tmpDir.filePath(); }

    bool addHeader(const QString &relPath) const { return write(relPath, ""); }

    bool write(const QString &relPath, const QByteArray &contents) const
    {
        const FilePath file = dir() / relPath;
        return file.parentDir().ensureWritableDir() && file.writeFileContents(contents);
    }

    // What a compiler finds in the header paths.
    FilePath headerFor(const QString &include) const
    {
        static const QRegularExpression pattern("[<\"](.+)[>\"]");
        const QString spelling = pattern.match(include).captured(1);
        for (const QString &headerPath : QStringList{"lib1", "lib2"}) {
            const FilePath header = (dir() / headerPath).resolvePath(spelling).cleanPath();
            if (header.exists())
                return header;
        }
        return {};
    }

    static QString includeIn(const FilePath &file)
    {
        const QString contents = QString::fromUtf8(file.fileContents().value_or(QByteArray()));
        return contents.mid(QString("#include ").size()).trimmed();
    }

private:
    TemporaryDir m_tmpDir;
    ProjectOpenerAndCloser m_projectMgr;
};

void ModelManagerTest::testIncludesOfMovedHeader_data()
{
    QTest::addColumn<QString>("sourceRelPath");
    QTest::addColumn<QString>("oldRelPath");
    QTest::addColumn<QString>("newRelPath");
    QTest::addColumn<QString>("oldInclude");
    QTest::addColumn<QString>("newInclude");
    QTest::addColumn<bool>("foundViaHeaderPath");

    // There is another header in lib1/other/hidden.h. The header paths are lib1 and lib2.
    QTest::addRow("to another header path, source next to the header")
        << "lib1/source.cpp" << "lib1/header.h" << "lib2/header.h"
        << "<header.h>" << "<header.h>" << true;
    QTest::addRow("to another header path, source elsewhere")
        << "app/source.cpp" << "lib1/header.h" << "lib2/header.h"
        << "<header.h>" << "<header.h>" << true;
    QTest::addRow("to another header path, renamed")
        << "lib1/source.cpp" << "lib1/header.h" << "lib2/renamed.h"
        << "<header.h>" << "<renamed.h>" << true;
    QTest::addRow("below the same header path, source next to the header")
        << "lib1/detail/source.cpp" << "lib1/detail/header.h" << "lib1/header.h"
        << "<detail/header.h>" << "<header.h>" << true;
    QTest::addRow("below the same header path, source elsewhere")
        << "app/source.cpp" << "lib1/header.h" << "lib1/detail/header.h"
        << "<header.h>" << "<detail/header.h>" << true;
    QTest::addRow("into the directory of another header path")
        << "app/source.cpp" << "lib1/header.h" << "lib2/detail/header.h"
        << "<header.h>" << "<detail/header.h>" << true;
    QTest::addRow("out of the header paths, source next to the header")
        << "lib1/source.cpp" << "lib1/header.h" << "app/header.h"
        << "<header.h>" << "<../app/header.h>" << true;
    QTest::addRow("out of the header paths, source elsewhere (breaks build)")
        << "app/source.cpp" << "lib1/header.h" << "other/header.h"
        << "<header.h>" << "<header.h>" << false;
    QTest::addRow("to a place hidden by another header, as before")
        << "app/source.cpp" << "lib1/hidden.h" << "lib2/other/hidden.h"
        << "<hidden.h>" << "<hidden.h>" << false;
    QTest::addRow("in quotes, via the header path")
        << "app/source.cpp" << "lib1/header.h" << "lib1/detail/header.h"
        << "\"header.h\"" << "\"detail/header.h\"" << true;
    QTest::addRow("relative to the source")
        << "lib1/source.cpp" << "lib1/header.h" << "lib2/header.h"
        << "\"header.h\"" << "\"../lib2/header.h\"" << true;
}

void ModelManagerTest::testIncludesOfMovedHeader()
{
    QFETCH(QString, sourceRelPath);
    QFETCH(QString, oldRelPath);
    QFETCH(QString, newRelPath);
    QFETCH(QString, oldInclude);
    QFETCH(QString, newInclude);
    QFETCH(bool, foundViaHeaderPath);

    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    IncludePathProject project;
    QVERIFY(project.addHeader("lib1/other/hidden.h"));
    QVERIFY(project.open(kit, sourceRelPath, oldRelPath, oldInclude));

    const FilePath newHeader = project.dir() / newRelPath;
    QVERIFY(newHeader.parentDir().ensureWritableDir());
    QVERIFY(ProjectExplorerPlugin::renameFile(project.dir() / oldRelPath, newHeader));

    QCOMPARE(IncludePathProject::includeIn(project.dir() / sourceRelPath), newInclude);
    QCOMPARE(project.headerFor(newInclude) == newHeader, foundViaHeaderPath);
}

void ModelManagerTest::testIncludeOfHeaderMovedWithSource()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    IncludePathProject project;
    QVERIFY(project.open(kit, "app/source.cpp", "lib1/header.h", "\"header.h\""));
    const FilePath oldSource = project.dir() / "app/source.cpp";
    const FilePath newSource = project.dir() / "app2/source.cpp";
    const FilePath oldHeader = project.dir() / "lib1/header.h";
    const FilePath newHeader = project.dir() / "lib1/detail/header.h";
    QVERIFY(newSource.parentDir().ensureWritableDir());
    QVERIFY(newHeader.parentDir().ensureWritableDir());
    QVERIFY(oldSource.renameFile(newSource));
    QVERIFY(oldHeader.renameFile(newHeader));

    emit ProjectExplorerPlugin::instance()->filesRenamed(
        {{oldSource, newSource}, {oldHeader, newHeader}});

    QCOMPARE(IncludePathProject::includeIn(newSource), "\"detail/header.h\"");
}

void ModelManagerTest::testIncludeEditedSinceParsing()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    IncludePathProject project;
    QVERIFY(project.open(kit, "app/source.cpp", "lib1/header.h", "<header.h>"));
    QVERIFY(project.write("app/source.cpp", "#include <other/header.h>\n"));
    const FilePath newHeader = project.dir() / "lib1/detail/header.h";
    QVERIFY(newHeader.parentDir().ensureWritableDir());

    QVERIFY(ProjectExplorerPlugin::renameFile(project.dir() / "lib1/header.h", newHeader));

    QCOMPARE(IncludePathProject::includeIn(project.dir() / "app/source.cpp"), "<other/header.h>");
}

// As with a compilation database: one project part per source file, named after the file.
void ModelManagerTest::testIncludesInProjectPartsWithTheSameId()
{
    IncludePathProject dir;
    QVERIFY(dir.write("a/main.cpp", "#include <detail/header.h>\n"));
    QVERIFY(dir.write("b/main.cpp", "#include <header.h>\n"));
    QVERIFY(dir.addHeader("lib1/detail/header.h"));
    const FilePath sourceA = dir.dir() / "a/main.cpp";
    const FilePath sourceB = dir.dir() / "b/main.cpp";
    const FilePath oldHeader = dir.dir() / "lib1/detail/header.h";
    const FilePath newHeader = dir.dir() / "lib2/header.h";

    ModelManagerTestHelper helper;
    const auto project = helper.createProject("p", dir.dir() / "compile_commands.json");
    const auto createPart = [&](const FilePath &source, const HeaderPaths &headerPaths) {
        RawProjectPart rpp;
        rpp.setDisplayName("main.cpp");
        rpp.setHeaderPaths(headerPaths);
        return ProjectPart::create(project->projectFilePath(), rpp, rpp.displayName,
                                   {ProjectFile(source, ProjectFile::CXXSource)});
    };
    const auto partA = createPart(sourceA, {HeaderPath::makeUser(dir.dir() / "lib1"),
                                            HeaderPath::makeUser(dir.dir() / "lib2")});
    const auto partB = createPart(sourceB, {HeaderPath::makeUser(dir.dir() / "lib1/detail"),
                                            HeaderPath::makeUser(dir.dir())});
    QCOMPARE(partA->id(), partB->id());
    helper.updateProjectInfo(ProjectInfo::create(
        ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}), {partA, partB}));

    QVERIFY(newHeader.parentDir().ensureWritableDir());
    QVERIFY(oldHeader.renameFile(newHeader));
    emit ProjectExplorerPlugin::instance()->filesRenamed({{oldHeader, newHeader}});

    QCOMPARE(IncludePathProject::includeIn(sourceA), "<header.h>");
    QCOMPARE(IncludePathProject::includeIn(sourceB), "<lib2/header.h>");
}

// The header api.h belongs to the target lib, and app includes it with fewer header paths.
void ModelManagerTest::testIncludeInAHeaderOfAnotherTarget()
{
    IncludePathProject dir;
    QVERIFY(dir.write("lib1/api.h", "#include <header.h>\n"));
    QVERIFY(dir.addHeader("lib1/header.h"));
    QVERIFY(dir.write("lib/lib.cpp", "#include <api.h>\n"));
    QVERIFY(dir.write("app/main.cpp", "#include <api.h>\n"));
    const FilePath api = dir.dir() / "lib1/api.h";
    const FilePath oldHeader = dir.dir() / "lib1/header.h";
    const FilePath newHeader = dir.dir() / "lib2/header.h";

    ModelManagerTestHelper helper;
    const auto project = helper.createProject("p", dir.dir() / "CMakeLists.txt");
    const auto createPart = [&](const QString &name, const HeaderPaths &headerPaths,
                                const ProjectFiles &files) {
        RawProjectPart rpp;
        rpp.setDisplayName(name);
        rpp.setHeaderPaths(headerPaths);
        return ProjectPart::create(project->projectFilePath(), rpp, rpp.displayName, files);
    };
    const auto lib = createPart("lib",
                                {HeaderPath::makeUser(dir.dir() / "lib1"),
                                 HeaderPath::makeUser(dir.dir() / "lib2")},
                                {ProjectFile(dir.dir() / "lib/lib.cpp", ProjectFile::CXXSource),
                                 ProjectFile(api, ProjectFile::CXXHeader)});
    const auto app = createPart("app",
                                {HeaderPath::makeUser(dir.dir() / "lib1")},
                                {ProjectFile(dir.dir() / "app/main.cpp", ProjectFile::CXXSource)});
    helper.updateProjectInfo(ProjectInfo::create(
        ProjectUpdateInfo(project, KitInfo(nullptr), {}, {}), {lib, app}));

    QVERIFY(newHeader.parentDir().ensureWritableDir());
    QVERIFY(oldHeader.renameFile(newHeader));
    emit ProjectExplorerPlugin::instance()->filesRenamed({{oldHeader, newHeader}});

    // <header.h> would be found by lib only.
    QCOMPARE(IncludePathProject::includeIn(api), "<../lib2/header.h>");
}

void ModelManagerTest::testMoveIncludingSources_data()
{
    QTest::addColumn<QString>("oldRelPath");
    QTest::addColumn<QString>("newRelPath");

    QTest::addRow("move up") << "subdir1/file1.cpp" << "file1_moved.cpp";
    QTest::addRow("move down") << "main.cpp" << "subdir1/main.cpp";
    QTest::addRow("move across") << "subdir1/file1.cpp" << "subdir2/file1_moved.cpp";
}

void ModelManagerTest::testMoveIncludingSources()
{
    QFETCH(QString, oldRelPath);
    QFETCH(QString, newRelPath);

    // Set up project.
    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath sourceDir = testDataDir("testdata_renameheaders");
    const FilePath srcFilePath = FilePath::fromString(sourceDir.path());
    const FilePath projectDir = tmpDir.filePath().pathAppended(srcFilePath.fileName());
    const auto copyResult = srcFilePath.copyRecursively(projectDir);
    if (!copyResult)
        qDebug() << copyResult.error();
    QVERIFY(copyResult);
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");
    SourceFilesRefreshGuard refreshGuard;
    const FilePath projectFile = projectDir.pathAppended(projectDir.fileName() + ".pro");
    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectFile, kit));
    QVERIFY(refreshGuard.wait());

    // Verify initial code model state.
    const auto makeAbs = [&](const QStringList &relPaths) {
        return Utils::transform<QSet<FilePath>>(relPaths, [&](const QString &relPath) {
            return projectDir.pathAppended(relPath);
        });
    };
    const FilePath oldSource = projectDir.pathAppended(oldRelPath);
    QVERIFY(oldSource.exists());
    const QSet<FilePath> includedHeaders = makeAbs(
        {"header.h", "subdir1/header1.h", "subdir2/header2.h"});
    QCOMPARE(CppModelManager::snapshot().allIncludesForDocument(oldSource), includedHeaders);

    // Rename the source file.
    refreshGuard.expect(1);
    const FilePath newSource = projectDir.pathAppended(newRelPath);
    QVERIFY(ProjectExplorerPlugin::renameFile(oldSource, newSource, projectMgr.projects().first()));

    // Verify new code model state.
    QVERIFY(refreshGuard.wait());
    QCOMPARE(CppModelManager::snapshot().allIncludesForDocument(newSource), includedHeaders);
}

void ModelManagerTest::testRenamingAFormRewritesTheIncludesOfItsHeader()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath plainSpelling = projectDir / "main.cpp";
    const FilePath withDirectory = projectDir / "other.cpp";
    QVERIFY((projectDir / "form.ui").writeFileContents(
        "<ui version=\"4.0\"><class>Form</class>"
        "<widget class=\"QWidget\" name=\"Form\"/></ui>\n"));
    QVERIFY(plainSpelling.writeFileContents("#include \"ui_form.h\"\nint main() { return 0; }\n"));
    QVERIFY(withDirectory.writeFileContents("#include \"forms/ui_form.h\"\n"));
    QVERIFY((projectDir / "p.pro").writeFileContents(
        "QT += widgets\nTEMPLATE = app\nTARGET = p\nFORMS = form.ui\n"
        "SOURCES = main.cpp other.cpp\n"));

    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
    // Not the first refresh: that can be the one for the generated header alone.
    QCOMPARE(TestCase::waitForFilesInGlobalSnapshot({plainSpelling, withDirectory}).size(), 2);

    QVERIFY(ProjectExplorerPlugin::renameFile(projectDir / "form.ui", projectDir / "renamed.ui"));

    const Result<QByteArray> plainSpellingContents = plainSpelling.fileContents();
    QVERIFY(plainSpellingContents);
    QCOMPARE(*plainSpellingContents,
             QByteArray("#include \"ui_renamed.h\"\nint main() { return 0; }\n"));
    const Result<QByteArray> withDirectoryContents = withDirectory.fileContents();
    QVERIFY(withDirectoryContents);
    QCOMPARE(*withDirectoryContents, QByteArray("#include \"forms/ui_renamed.h\"\n"));
}

void ModelManagerTest::testRenameIncludesInEditor()
{
    struct ModelManagerGCHelper {
        ~ModelManagerGCHelper() { CppModelManager::GC(); }
    } GCHelper;
    Q_UNUSED(GCHelper) // do not warn about being unused

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const QDir workingDir(tmpDir.path());
    const QStringList fileNames = {"baz.h", "baz2.h", "baz3.h", "foo.h", "foo.cpp", "main.cpp"};
    const FilePath headerWithPragmaOnce = FilePath::fromString(workingDir.filePath("foo.h"));
    const FilePath renamedHeaderWithPragmaOnce = FilePath::fromString(workingDir.filePath("bar.h"));
    const QString headerWithNormalGuard(workingDir.filePath(_("baz.h")));
    const QString renamedHeaderWithNormalGuard(workingDir.filePath(_("foobar2000.h")));
    const QString headerWithUnderscoredGuard(workingDir.filePath(_("baz2.h")));
    const QString renamedHeaderWithUnderscoredGuard(workingDir.filePath(_("foobar4000.h")));
    const QString headerWithMalformedGuard(workingDir.filePath(_("baz3.h")));
    const QString renamedHeaderWithMalformedGuard(workingDir.filePath(_("foobar5000.h")));
    const FilePath mainFile = FilePath::fromString(workingDir.filePath("main.cpp"));
    const FilePath testDir = testDataDir("testdata_project1");

    ModelManagerTestHelper helper;
    helper.resetRefreshedSourceFiles();

    // Copy test files to a temporary directory
    QSet<FilePath> sourceFiles;
    for (const QString &fileName : fileNames) {
        const FilePath filePath = FilePath::fromString(workingDir.filePath(fileName));
        QVERIFY(testDir.pathAppended(fileName).copyFile(filePath));
        // Saving source file names for the model manager update,
        // so we can update just the relevant files.
        if (ProjectFile::classify(filePath) == ProjectFile::CXXSource)
            sourceFiles.insert(filePath);
    }

    // Update the c++ model manager and check for the old includes
    CppModelManager::updateSourceFiles(sourceFiles).waitForFinished();
    QCoreApplication::processEvents();
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    for (const FilePath &sourceFile : std::as_const(sourceFiles)) {
        QCOMPARE(snapshot.allIncludesForDocument(sourceFile),
                 QSet<FilePath>{headerWithPragmaOnce});
    }

    // Open a file in the editor
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 0);
    Core::IEditor *editor = Core::EditorManager::openEditor(mainFile);
    QVERIFY(editor);
    EditorCloser editorCloser(editor);
    const QScopeGuard cleanup([] { Core::DocumentManager::saveAllModifiedDocumentsSilently(); });
    QCOMPARE(Core::DocumentModel::openedDocuments().size(), 1);
    QVERIFY(CppModelManager::isCppEditor(editor));
    QVERIFY(CppModelManager::workingCopy().get(mainFile));

    // Test the renaming of a header file where a pragma once guard is present
    QVERIFY(ProjectExplorerPlugin::renameFile(headerWithPragmaOnce, renamedHeaderWithPragmaOnce));

    // Test the renaming the header with include guard:
    // The contents should match the foobar2000.h in the testdata_project2 project
    QVERIFY(ProjectExplorerPlugin::renameFile(FilePath::fromString(headerWithNormalGuard),
                                              FilePath::fromString(renamedHeaderWithNormalGuard)));

    const FilePath testDir2 = testDataDir("testdata_project2");
    QFile foobar2000Header(testDir2.pathAppended("foobar2000.h").path());
    QVERIFY(foobar2000Header.open(QFile::ReadOnly | QFile::Text));
    const auto foobar2000HeaderContents = foobar2000Header.readAll();
    foobar2000Header.close();

    QFile renamedHeader(renamedHeaderWithNormalGuard);
    QVERIFY(renamedHeader.open(QFile::ReadOnly | QFile::Text));
    auto renamedHeaderContents = renamedHeader.readAll();
    renamedHeader.close();
    QCOMPARE(renamedHeaderContents, foobar2000HeaderContents);

    // Test the renaming the header with underscore pre/suffixed include guard:
    // The contents should match the foobar2000.h in the testdata_project2 project
    QVERIFY(
        Core::FileUtils::renameFile(Utils::FilePath::fromString(headerWithUnderscoredGuard),
                                    Utils::FilePath::fromString(renamedHeaderWithUnderscoredGuard),
                                    Core::HandleIncludeGuards::Yes));

    QFile foobar4000Header(testDir2.pathAppended("foobar4000.h").path());
    QVERIFY(foobar4000Header.open(QFile::ReadOnly | QFile::Text));
    const auto foobar4000HeaderContents = foobar4000Header.readAll();
    foobar4000Header.close();

    renamedHeader.setFileName(renamedHeaderWithUnderscoredGuard);
    QVERIFY(renamedHeader.open(QFile::ReadOnly | QFile::Text));
    renamedHeaderContents = renamedHeader.readAll();
    renamedHeader.close();
    QCOMPARE(renamedHeaderContents, foobar4000HeaderContents);

    // test the renaming of a header with a malformed guard to verify we do not make
    // accidental refactors
    renamedHeader.setFileName(headerWithMalformedGuard);
    QVERIFY(renamedHeader.open(QFile::ReadOnly | QFile::Text));
    auto originalMalformedGuardContents = renamedHeader.readAll();
    renamedHeader.close();

    QVERIFY(Core::FileUtils::renameFile(Utils::FilePath::fromString(headerWithMalformedGuard),
                                        Utils::FilePath::fromString(renamedHeaderWithMalformedGuard),
                                        Core::HandleIncludeGuards::Yes));

    renamedHeader.setFileName(renamedHeaderWithMalformedGuard);
    QVERIFY(renamedHeader.open(QFile::ReadOnly | QFile::Text));
    renamedHeaderContents = renamedHeader.readAll();
    renamedHeader.close();
    QCOMPARE(renamedHeaderContents, originalMalformedGuardContents);

    // Update the c++ model manager again and check for the new includes
    TestCase::waitForProcessedEditorDocument(mainFile);
    CppModelManager::updateSourceFiles(sourceFiles).waitForFinished();
    QCoreApplication::processEvents();
    snapshot = CppModelManager::snapshot();
    for (const FilePath &sourceFile : std::as_const(sourceFiles)) {
        QCOMPARE(snapshot.allIncludesForDocument(sourceFile),
                 QSet<FilePath>{renamedHeaderWithPragmaOnce});
    }
}

void ModelManagerTest::testDocumentsAndRevisions()
{
    TestCase helper;

    // Index two files
    const FilePath testDir = testDataDir("testdata_project1");
    const FilePath filePath1 = testDir / "foo.h";
    const FilePath filePath2 = testDir / "foo.cpp";
    const QSet<FilePath> filesToIndex = {filePath1,filePath2};
    QVERIFY(TestCase::parseFiles(filesToIndex));
    const auto document = [](const FilePath &filePath) {
        return CppModelManager::document(filePath, DocumentLookup::SnapshotOnly);
    };

    VERIFY_DOCUMENT_REVISION(document(filePath1), 1U);
    VERIFY_DOCUMENT_REVISION(document(filePath2), 1U);

    // Open editor for file 1
    TextEditor::BaseTextEditor *editor1;
    QVERIFY(helper.openCppEditor(filePath1, &editor1));
    helper.closeEditorAtEndOfTestCase(editor1);
    QVERIFY(TestCase::waitForProcessedEditorDocument(filePath1));
    VERIFY_DOCUMENT_REVISION(document(filePath1), 2U);
    VERIFY_DOCUMENT_REVISION(document(filePath2), 1U);

    // Index again
    QVERIFY(TestCase::parseFiles(filesToIndex));
    VERIFY_DOCUMENT_REVISION(document(filePath1), 3U);
    VERIFY_DOCUMENT_REVISION(document(filePath2), 2U);

    // Open editor for file 2
    TextEditor::BaseTextEditor *editor2;
    QVERIFY(helper.openCppEditor(filePath2, &editor2));
    helper.closeEditorAtEndOfTestCase(editor2);
    QVERIFY(TestCase::waitForProcessedEditorDocument(filePath2));
    VERIFY_DOCUMENT_REVISION(document(filePath1), 3U);
    VERIFY_DOCUMENT_REVISION(document(filePath2), 3U);

    // Index again
    QVERIFY(TestCase::parseFiles(filesToIndex));
    VERIFY_DOCUMENT_REVISION(document(filePath1), 4U);
    VERIFY_DOCUMENT_REVISION(document(filePath2), 4U);
}

void ModelManagerTest::testSettingsChanges()
{
    const CppCodeModelSettingsData globalSettingsBackup
        = CppCodeModelSettings::settingsForProject(nullptr);
    const QScopeGuard restoreGlobalSettings(
        [&] { CppCodeModelSettings::setGlobal(globalSettingsBackup); });

    ModelManagerTestHelper helper;

    int refreshCount = 0;
    QSet<FilePath> refreshedFiles;
    connect(CppModelManager::instance(), &CppModelManager::sourceFilesRefreshed,
            &helper, [&](const QSet<FilePath> &files) {
        ++refreshCount;
        refreshedFiles.unite(files);
    });
    const auto waitForRefresh = [] {
        return ::CppEditor::Tests::waitForSignalOrTimeout(CppModelManager::instance(),
                                                          &CppModelManager::sourceFilesRefreshed,
                                                          5000);
    };

    const auto setupProjectNodes = [](Project &p, const ProjectFiles &projectFiles) {
        auto rootNode = std::make_unique<ProjectNode>(p.projectFilePath());
        for (const ProjectFile &sourceFile : projectFiles) {
            rootNode->addNestedNode(std::make_unique<FileNode>(sourceFile.path,
                                                               sourceFile.isHeader()
                                                               ? FileType::Header
                                                                   : FileType::Source));
        }
        p.setRootProjectNode(std::move(rootNode));
    };

    // Set up projects.
    const FilePath p1Dir = testDataDir("testdata_project1");
    const FilePaths p1Files
        = Utils::transform(QStringList{"baz.h", "baz2.h", "baz3.h", "foo.cpp", "foo.h", "main.cpp"},
                           [&](const QString &fn) { return p1Dir / fn; });
    const ProjectFiles p1ProjectFiles = Utils::transform(p1Files, [](const FilePath &fp) {
        return ProjectFile(fp, ProjectFile::classify(fp));
    });
    Project * const p1 = helper.createProject("testdata_project1", FilePath::fromString("p1.pro"));
    setupProjectNodes(*p1, p1ProjectFiles);
    RawProjectPart rpp1;
    const auto part1 = ProjectPart::create(p1->projectFilePath(), rpp1, {}, p1ProjectFiles);
    const auto pi1 = ProjectInfo::create(ProjectUpdateInfo(p1, KitInfo(nullptr), {}, {}), {part1});
    const QSet<FilePath> p1Sources = Utils::toSet(p1Files);
    CppModelManager::updateProjectInfo(pi1);

    const FilePath p2Dir("testdata_project2");
    const FilePaths p2Files
        = Utils::transform(QStringList{"bar.h", "bar.cpp", "foobar2000.h", "foobar4000.h", "main.cpp"},
                           [&](const QString &fn) { return p1Dir / fn; });
    const ProjectFiles p2ProjectFiles = Utils::transform(p2Files, [](const FilePath &fp) {
        return ProjectFile(fp, ProjectFile::classify(fp));
    });
    Project * const p2 = helper.createProject("testdata_project2", FilePath::fromString("p2.pro"));
    setupProjectNodes(*p2, p2ProjectFiles);
    RawProjectPart rpp2;
    const auto part2 = ProjectPart::create(p2->projectFilePath(), rpp2, {}, p2ProjectFiles);
    const auto pi2 = ProjectInfo::create(ProjectUpdateInfo(p2, KitInfo(nullptr), {}, {}), {part2});
    const QSet<FilePath> p2Sources = Utils::toSet(p2Files);
    CppModelManager::updateProjectInfo(pi2);

    // Initial check: Have all files been indexed?
    while (refreshCount < 2)
        QVERIFY2(waitForRefresh(), qPrintable(QString::number(refreshCount)));
    const QSet<FilePath> allSources = p1Sources + p2Sources;
    QCOMPARE(refreshedFiles, allSources);

    // Switch first project from global to local settings. Nothing should get re-indexed,
    // as the default values are the same.
    refreshCount = 0;
    refreshedFiles.clear();
    QVERIFY(!CppCodeModelSettings::hasCustomSettings(p1));
    CppCodeModelSettingsData p1Settings = CppCodeModelSettings::settingsForProject(p1);
    CppCodeModelSettings::setSettingsForProject(p1, p1Settings);
    QVERIFY(CppCodeModelSettings::hasCustomSettings(p1));
    QCOMPARE(refreshCount, 0);
    QVERIFY(!waitForRefresh());

    // Change global settings. Only the second project should get re-indexed, as the first one
    // has its own settings, which are still the same.
    CppCodeModelSettingsData globalSettings = CppCodeModelSettings::settingsForProject(nullptr);
    globalSettings.indexerFileSizeLimitInMb = 1;
    CppCodeModelSettings::setGlobal(globalSettings);
    if (refreshCount == 0)
        QVERIFY(waitForRefresh());
    QVERIFY(!waitForRefresh());
    QCOMPARE(refreshedFiles, p2Sources);

    // Change first project's settings. Only this project should get re-indexed.
    refreshCount = 0;
    refreshedFiles.clear();
    p1Settings.ignoreFiles = true;
    p1Settings.ignorePattern = "baz3.h";
    CppCodeModelSettings::setSettingsForProject(p1, p1Settings);
    if (refreshCount == 0)
        QVERIFY(waitForRefresh());
    QVERIFY(!waitForRefresh());
    QSet<FilePath> filteredP1Sources = p1Sources;
    filteredP1Sources -= p1Dir / "baz3.h";
    QCOMPARE(refreshedFiles, filteredP1Sources);
}

static bool True = true;
static bool False = false;

void ModelManagerTest::testOptionalIndexing_data()
{
    QTest::addColumn<bool>("enableGlobally");
    QTest::addColumn<bool *>("enableForP1");
    QTest::addColumn<bool *>("enableForP2");
    QTest::addColumn<bool>("foo1Present");
    QTest::addColumn<bool>("foo2Present");

    QTest::addRow("globally disabled, no custom settings")
        << false << (bool *) nullptr << (bool *) nullptr << false << false;
    QTest::addRow("globally disabled, redundantly disabled for project 2")
        << false << (bool *) nullptr << &False << false << false;
    QTest::addRow("globally disabled, enabled for project 2")
        << false << (bool *) nullptr << &True << false << true;
    QTest::addRow("globally disabled, redundantly disabled for project 1")
        << false << &False << (bool *) nullptr << false << false;
    QTest::addRow("globally disabled, redundantly disabled for both projects")
        << false << &False << &False << false << false;
    QTest::addRow("globally disabled, redundantly disabled for project 1, enabled for project 2")
        << false << &False << &True << false << true;
    QTest::addRow("globally disabled, enabled for project 1")
        << false << &True << (bool *) nullptr << true << false;
    QTest::addRow("globally disabled, enabled for project 1, redundantly disabled for project 2")
        << false << &True << &False << true << false;
    QTest::addRow("globally disabled, enabled for both project")
        << false << &True << &True << true << true;
    QTest::addRow("globally enabled, no custom settings")
        << true << (bool *) nullptr << (bool *) nullptr << true << true ;
    QTest::addRow("globally enabled, disabled for project 2")
        << true << (bool *) nullptr << &False << true << false;
    QTest::addRow("globally enabled, redundantly enabled for project 2")
        << true << (bool *) nullptr << &True << true << true;
    QTest::addRow("globally enabled, disabled for project 1")
        << true << &False << (bool *) nullptr << false << true;
    QTest::addRow("globally enabled, disabled for both projects")
        << true << &False << &False << false << false;
    QTest::addRow("globally enabled, disabled for project 1, redundantly enabled for project 2")
        << true << &False << &True << false << true;
    QTest::addRow("globally enabled, redundantly enabled for project 1")
        << true << &True << (bool *) nullptr << true << true;
    QTest::addRow("globally enabled, redundantly enabled for project 1, disabled for project 2")
        << true << &True << &False << true << false;
    QTest::addRow("globally enabled, redundantly enabled for both projects")
        << true << &True << &True << true << true;
}

void ModelManagerTest::testOptionalIndexing()
{
    if (CppModelManager::isClangCodeModelActive())
        QSKIP("Test only makes sense with built-in locators");

    QFETCH(bool, enableGlobally);
    QFETCH(bool *, enableForP1);
    QFETCH(bool *, enableForP2);
    QFETCH(bool, foo1Present);
    QFETCH(bool, foo2Present);

    // Apply global setting, if necessary. Needs to be reverted in the end.
    class TempIndexingDisabler {
    public:
        TempIndexingDisabler(bool enable)
        {
            if (!enable)
                reset(false);
        }
        ~TempIndexingDisabler() { reset(true); }
    private:
        void reset(bool enable)
        {
            CppCodeModelSettingsData settings = CppCodeModelSettings::global().data();
            settings.enableIndexing = enable;
            CppCodeModelSettings::setGlobal(settings);
        }
    };
    const TempIndexingDisabler disabler(enableGlobally);

    // Set up projects.
    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath sourceDir = testDataDir("testdata_optionalindexing");
    const FilePath srcFilePath = FilePath::fromString(sourceDir.path());
    const FilePath projectDir = tmpDir.filePath().pathAppended(srcFilePath.fileName());
    const auto copyResult = srcFilePath.copyRecursively(projectDir);
    if (!copyResult)
        qDebug() << copyResult.error();
    QVERIFY(copyResult);
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");
    const FilePath p1ProjectFile = projectDir.pathAppended("lib1.pro");
    auto projectMgr = std::make_unique<ProjectOpenerAndCloser>();
    SourceFilesRefreshGuard refreshGuard;
    QVERIFY(projectMgr->open(p1ProjectFile, kit));
    QVERIFY(refreshGuard.wait());
    refreshGuard.expect(1);
    Project *p1 = projectMgr->projects().first();
    const FilePath p2ProjectFile = projectDir.pathAppended("lib2.pro");
    QVERIFY(projectMgr->open(p2ProjectFile, kit));
    QVERIFY(refreshGuard.wait());
    refreshGuard.expect(1);
    Project *p2 = projectMgr->projects().last();

    const auto applyProjectSpecificSettings = [&](Project *p, bool *enable) {
        if (!enable)
            return;
        refreshGuard.expect(1);
        CppCodeModelSettingsData settings = CppCodeModelSettings::settingsForProject(p);
        settings.enableIndexing = *enable;
        CppCodeModelSettings::setSettingsForProject(p, settings);
        if (*enable != enableGlobally)
            QVERIFY(refreshGuard.wait());
    };
    applyProjectSpecificSettings(p1, enableForP1);
    applyProjectSpecificSettings(p2, enableForP2);

    // Compare locator results to expectations.
    Core::LocatorFilterEntries entries = Core::LocatorMatcher::runBlocking(
        Core::LocatorMatcher::matchers(Core::MatcherType::Functions), "foo");
    const auto hasEntry = [&](const QString &name) {
        return Utils::contains(entries, [&](const Core::LocatorFilterEntry &e) {
            return e.displayName == name + "()";
        });
    };
    QCOMPARE(hasEntry("foo1"), foo1Present);
    QCOMPARE(hasEntry("foo2"), foo2Present);

    // Close and re-open projects, then check again, to see whether the settings persisted
    // and are taking effect.
    projectMgr.reset(nullptr);
    projectMgr.reset(new ProjectOpenerAndCloser);
    refreshGuard.expect(1);
    QVERIFY(projectMgr->open(p1ProjectFile, kit));
    p1 = projectMgr->projects().first();
    QCOMPARE(
        CppCodeModelSettings::settingsForProject(p1).enableIndexing,
        enableForP1 ? *enableForP1 : enableGlobally);
    QVERIFY(refreshGuard.wait());
    refreshGuard.expect(1);
    QVERIFY(projectMgr->open(p2ProjectFile, kit));
    p2 = projectMgr->projects().last();
    QCOMPARE(
        CppCodeModelSettings::settingsForProject(p2).enableIndexing,
        enableForP2 ? *enableForP2 : enableGlobally);
    QVERIFY(refreshGuard.wait());

    entries = Core::LocatorMatcher::runBlocking(
        Core::LocatorMatcher::matchers(Core::MatcherType::Functions), "foo");
    QCOMPARE(hasEntry("foo1"), foo1Present);
    QCOMPARE(hasEntry("foo2"), foo2Present);
}

// The order must not depend on the hash order, which differs between processes.
// Enough projects that the two orders cannot agree by chance.
void ModelManagerTest::testTheHeaderPathsOfSeveralProjectsComeInOneOrder()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();

    const int projectCount = 8;
    FilePaths expected;
    for (int i = 0; i < projectCount; ++i)
        expected << projectDir / QString("include%1").arg(i);
    for (int i = projectCount - 1; i >= 0; --i) {
        const FilePath source = projectDir / QString("p%1.cpp").arg(i);
        QVERIFY(source.writeFileContents("int x;\n"));
        const auto project = helper.createProject(QString("p%1").arg(i),
                                                  projectDir / QString("p%1.pro").arg(i));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setHeaderPaths({HeaderPath::makeUser(expected.at(i))});
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                              {{source, ProjectFile::CXXSource}});
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    }

    FilePaths actual;
    for (const HeaderPaths &all = CppModelManager::headerPaths();
         const HeaderPath &headerPath : all) {
        if (expected.contains(headerPath.path))
            actual << headerPath.path;
    }
    QCOMPARE(actual, expected);
}

// The order must not depend on the hash order, which differs between processes.
// Enough projects that the two orders cannot agree by chance.
void ModelManagerTest::testTheMacrosOfSeveralProjectsComeInOneOrder()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();

    const int projectCount = 8;
    for (int i = projectCount - 1; i >= 0; --i) {
        const FilePath source = projectDir / QString("p%1.cpp").arg(i);
        QVERIFY(source.writeFileContents("int x;\n"));
        const auto project = helper.createProject(QString("p%1").arg(i),
                                                  projectDir / QString("p%1.pro").arg(i));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros({{"ORDERED_BY_PROJECT", QByteArray::number(i)}});
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                              {{source, ProjectFile::CXXSource}});
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    }

    QByteArrayList values;
    for (const Macros &all = CppModelManager::definedMacros(); const Macro &macro : all) {
        if (macro.key == "ORDERED_BY_PROJECT")
            values.append(macro.value);
    }
    QCOMPARE(values, QByteArrayList({"0", "1", "2", "3", "4", "5", "6", "7"}));
}

// The part a shared file is read with must not depend on the hash order of the
// projects. Enough projects that the two orders cannot agree by chance.
void ModelManagerTest::testAFileSeveralProjectsListIsReadWithOneOfThem()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath shared = projectDir / "shared.cpp";
    QVERIFY(shared.writeFileContents("int x;\n"));

    const int projectCount = 8;
    for (int i = projectCount - 1; i >= 0; --i) {
        const auto project = helper.createProject(QString("p%1").arg(i),
                                                  projectDir / QString("p%1.pro").arg(i));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                              {{shared, ProjectFile::CXXSource}});
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    }

    const QList<ProjectPart::ConstPtr> parts = CppModelManager::projectPart(shared);
    QCOMPARE(parts.size(), projectCount);
    QCOMPARE(parts.first()->topLevelProject, projectDir / "p0.pro");
}

void ModelManagerTest::testAFileIsReadWithItsOwnPartsMacros_data()
{
    QTest::addColumn<bool>("onRequest");
    QTest::addColumn<bool>("headers");

    QTest::newRow("indexing sources") << false << false;
    // Headers share an environment, which must be reset between configurations.
    QTest::newRow("indexing headers") << false << true;
    QTest::newRow("reading sources on request") << true << false;
    QTest::newRow("reading headers on request") << true << true;
}

// Each project defines a macro that the other one does not. Each file must see only its
// own project's macros, as in the editor.
void ModelManagerTest::testAFileIsReadWithItsOwnPartsMacros()
{
    QFETCH(bool, onRequest);
    QFETCH(bool, headers);

    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();

    FilePaths sources;
    const QString suffix = headers ? QString("h") : QString("cpp");
    for (const int flavor : {1, 2}) {
        const FilePath source = projectDir / QString("flavor%1.%2").arg(flavor).arg(suffix);
        QVERIFY(source.writeFileContents(
            QString("#if defined(FLAVOR_%1) && !defined(FLAVOR_%2)\nclass Flavor%1 {};\n#endif\n")
                .arg(flavor)
                .arg(3 - flavor)
                .toUtf8()));
        const auto project = helper.createProject(QString("flavor%1").arg(flavor),
                                                  projectDir / QString("flavor%1.pro").arg(flavor));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros({Macro(QByteArray("FLAVOR_" + QByteArray::number(flavor)))});
        const ProjectFile::Kind kind = headers ? ProjectFile::CXXHeader : ProjectFile::CXXSource;
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                              {{source, kind}});
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
        sources.append(source);
    }

    // Both again, now that both projects are open.
    if (onRequest) {
        helper.removeFromSnapshot(Utils::toSet(sources));
    } else {
        CppModelManager::updateSourceFiles(Utils::toSet(sources)).waitForFinished();
        QCoreApplication::processEvents();
    }

    for (int i = 0; i < sources.size(); ++i) {
        const Document::Ptr doc = CppModelManager::document(
            sources.at(i), onRequest ? DocumentLookup::ReadIfNeeded : DocumentLookup::SnapshotOnly);
        QVERIFY(doc);
        QCOMPARE(doc->globalSymbolCount(), 1);
        QCOMPARE(QByteArray(doc->globalSymbolAt(0)->name()->identifier()->chars()),
                 QString("Flavor%1").arg(i + 1).toUtf8());
    }
}

// Every open editor reads its configuration again once the global one changes.
void ModelManagerTest::testAnUnchangedConfigurationIsNotAnnouncedAgain()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "configured.cpp";
    QVERIFY(source.writeFileContents("int x;\n"));

    const auto project = helper.createProject("configured", projectDir / "configured.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    rpp.setMacros({Macro("CONFIGURED")});
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{source, ProjectFile::CXXSource}});
    helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    QVERIFY(CppModelManager::document(CppModelManager::configurationFileName(),
                                      DocumentLookup::SnapshotOnly));

    QSignalSpy announced(CppModelManager::instance(), &CppModelManager::documentUpdated);
    CppModelManager::updateSourceFiles({source}).waitForFinished();
    const auto announcedFiles
        = Utils::transform<QList<FilePath>>(announced, [](const QVariantList &args) {
              return args.first().value<Document::Ptr>()->filePath();
          });
    QCOMPARE(announcedFiles, QList<FilePath>{source});
}

// Right after a project update, before the fallback part has caught up.
void ModelManagerTest::testAFileNoPartListsIsReadWithTheCurrentMacros()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "listed.cpp";
    const FilePath unlisted = projectDir / "unlisted.h";
    QVERIFY(source.writeFileContents("int x;\n"));
    QVERIFY(unlisted.writeFileContents(
        "#ifdef DEFINED_BY_THE_NEW_PROJECT\nclass Unlisted {};\n#endif\n"));

    const auto project = helper.createProject("unlisted", projectDir / "unlisted.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    rpp.setMacros({Macro("DEFINED_BY_THE_NEW_PROJECT")});
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{source, ProjectFile::CXXSource}});
    helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    QVERIFY(CppModelManager::projectPart(unlisted).isEmpty());

    CppModelManager::updateSourceFiles({unlisted}).waitForFinished();
    const Document::Ptr doc = CppModelManager::document(unlisted, DocumentLookup::SnapshotOnly);
    QVERIFY(doc);
    QCOMPARE(doc->globalSymbolCount(), 1);
}

// The global snapshot holds a third configuration, so each reading of the other two is
// announced.
void ModelManagerTest::testEachConfigurationIsReadOncePerPass()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();

    QSet<FilePath> reread;
    for (const QString &name : QStringList{"first", "second", "third"}) {
        const FilePath source = projectDir / (name + ".cpp");
        const FilePath header = projectDir / (name + ".h");
        QVERIFY(source.writeFileContents("int x;\n"));
        QVERIFY(header.writeFileContents("int y;\n"));
        const auto project = helper.createProject(name, projectDir / (name + ".pro"));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros({Macro(name.toUpper().toUtf8())});
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                              {{source, ProjectFile::CXXSource},
                                               {header, ProjectFile::CXXHeader}});
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
        if (name != "third")
            reread << source << header;
    }

    QSignalSpy announced(CppModelManager::instance(), &CppModelManager::documentUpdated);
    CppModelManager::updateSourceFiles(reread).waitForFinished();
    const int configurationReadings
        = Utils::count(announced, [](const QVariantList &args) {
              return args.first().value<Document::Ptr>()->filePath()
                     == CppModelManager::configurationFileName();
          });
    QCOMPARE(configurationReadings, 2);
}

void ModelManagerTest::testAListedHeaderEndsUpReadWithItsOwnPartsMacros_data()
{
    QTest::addColumn<bool>("includedByHeader");
    QTest::addColumn<bool>("includerReadLater");

    QTest::newRow("source in the same pass") << false << false;
    QTest::newRow("source in a later pass") << false << true;
    QTest::newRow("header in the same pass") << true << false;
    QTest::newRow("header in a later pass") << true << true;
}

// A file of another part reads the header again with that part's macros.
void ModelManagerTest::testAListedHeaderEndsUpReadWithItsOwnPartsMacros()
{
    QFETCH(bool, includedByHeader);
    QFETCH(bool, includerReadLater);

    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "shared.h";
    const FilePath ownSource = projectDir / "one.cpp";
    const FilePath includer = projectDir / (includedByHeader ? QString("two.h")
                                                             : QString("two.cpp"));
    QVERIFY(header.writeFileContents(
        "#ifdef DEFINED_IN_ONE\nclass InOne {};\n#else\nclass NotInOne {};\n#endif\n"));
    QVERIFY(ownSource.writeFileContents("int one;\n"));
    QVERIFY(includer.writeFileContents("#include \"shared.h\"\nint two;\n"));

    const auto addProject = [&](const QString &name, const Macros &macros,
                                const ProjectFiles &projectFiles) {
        const auto project = helper.createProject(name, projectDir / (name + ".pro"));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros(macros);
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, projectFiles);
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    };
    addProject("one", {Macro("DEFINED_IN_ONE")},
               {{ownSource, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});
    addProject("two", {},
               {{includer, includedByHeader ? ProjectFile::CXXHeader : ProjectFile::CXXSource}});

    if (includerReadLater) {
        CppModelManager::updateSourceFiles({header, ownSource}).waitForFinished();
        CppModelManager::updateSourceFiles({includer}).waitForFinished();
    } else {
        CppModelManager::updateSourceFiles({header, ownSource, includer}).waitForFinished();
    }
    QCoreApplication::processEvents();

    const Document::Ptr doc = CppModelManager::document(header, DocumentLookup::SnapshotOnly);
    QVERIFY(doc);
    QCOMPARE(doc->globalSymbolCount(), 1);
    QCOMPARE(QByteArray(doc->globalSymbolAt(0)->name()->identifier()->chars()),
             QByteArray("InOne"));
}

// The editor of another part's source reads the header with that part's macros. It keeps that
// reading until the header's own reading changes.
void ModelManagerTest::testAnEditorKeepsAListedHeadersOwnReading()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "shared.h";
    const FilePath ownSource = projectDir / "one.cpp";
    const FilePath otherSource = projectDir / "two.cpp";
    QVERIFY(header.writeFileContents(
        "#ifdef DEFINED_IN_ONE\nclass InOne {};\n#else\nclass NotInOne {};\n#endif\n"));
    QVERIFY(ownSource.writeFileContents("int one;\n"));
    QVERIFY(otherSource.writeFileContents("#include \"shared.h\"\nint two;\n"));

    const auto addProject = [&](const QString &name, const Macros &macros,
                                const ProjectFiles &projectFiles) {
        const auto project = helper.createProject(name, projectDir / (name + ".pro"));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros(macros);
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, projectFiles);
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    };
    addProject("one", {Macro("DEFINED_IN_ONE")},
               {{ownSource, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});
    addProject("two", {}, {{otherSource, ProjectFile::CXXSource}});

    Core::IEditor * const editor = Core::EditorManager::openEditor(otherSource);
    QVERIFY(editor);
    EditorCloser closer(editor);
    QVERIFY(TestCase::waitForProcessedEditorDocument(otherSource));
    QCoreApplication::processEvents();

    const Document::Ptr doc = CppModelManager::document(header, DocumentLookup::SnapshotOnly);
    QVERIFY(doc);
    QCOMPARE(doc->globalSymbolCount(), 1);
    QCOMPARE(QByteArray(doc->globalSymbolAt(0)->name()->identifier()->chars()),
             QByteArray("InOne"));

    QVERIFY(header.writeFileContents(
        "#ifdef DEFINED_IN_ONE\nclass InOne {};\n#else\nclass NotInOneAnyMore {};\n#endif\n"));
    CppModelManager::updateSourceFiles({header}).waitForFinished();
    QCoreApplication::processEvents();
    EditorDocumentProcessorPrivate::get(
        CppModelManager::cppEditorDocument(otherSource)->processor())
        ->run(false);
    const auto editorReading = [&] {
        const Document::Ptr doc
            = BuiltinEditorDocumentParser::get(otherSource)->snapshot().document(header);
        if (!doc || doc->globalSymbolCount() != 1)
            return QByteArray();
        return QByteArray(doc->globalSymbolAt(0)->name()->identifier()->chars());
    };
    QTRY_COMPARE(editorReading(), QByteArray("NotInOneAnyMore"));
}

// A source of another part reads the header first, and the index keeps the header's own
// reading instead. The header's own reading comes out the same, as it uses none of the macros.
void ModelManagerTest::testAChangedHeaderReadFirstByAnotherPartIsAnnounced()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "shared.h";
    const FilePath ownSource = projectDir / "one.cpp";
    const FilePath otherSource = projectDir / "two.cpp";
    QVERIFY(header.writeFileContents("class Old {};\n"));
    QVERIFY(ownSource.writeFileContents("int one;\n"));
    QVERIFY(otherSource.writeFileContents("#include \"shared.h\"\nint two;\n"));

    const auto addProject = [&](const QString &name, const Macros &macros,
                                const ProjectFiles &projectFiles) {
        const auto project = helper.createProject(name, projectDir / (name + ".pro"));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros(macros);
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, projectFiles);
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    };
    addProject("one", {Macro("DEFINED_IN_ONE")},
               {{ownSource, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});
    addProject("two", {}, {{otherSource, ProjectFile::CXXSource}});

    QVERIFY(header.writeFileContents("class New {};\n"));
    CppModelManager::updateSourceFiles({header, otherSource}).waitForFinished();
    QCoreApplication::processEvents();

    const Document::Ptr doc = CppModelManager::document(header, DocumentLookup::SnapshotOnly);
    QVERIFY(doc);
    QCOMPARE(doc->globalSymbolCount(), 1);
    QCOMPARE(QByteArray(doc->globalSymbolAt(0)->name()->identifier()->chars()),
             QByteArray("New"));
}

void ModelManagerTest::testAHeaderOnlyAnotherPartReadsStaysInTheIndex_data()
{
    QTest::addColumn<bool>("reconfigureIncluder");

    QTest::newRow("its includer's project changes") << true;
    QTest::newRow("the index has no reading") << false;
}

// Only another part's reading can bring the header back into the index.
void ModelManagerTest::testAHeaderOnlyAnotherPartReadsStaysInTheIndex()
{
    QFETCH(bool, reconfigureIncluder);

    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "shared.h";
    const FilePath ownSource = projectDir / "one.cpp";
    const FilePath otherSource = projectDir / "two.cpp";
    QVERIFY(header.writeFileContents(
        "#ifdef DEFINED_IN_ONE\nclass InOne {};\n#else\nclass NotInOne {};\n#endif\n"));
    QVERIFY(ownSource.writeFileContents("int one;\n"));
    QVERIFY(otherSource.writeFileContents("#include \"shared.h\"\nint two;\n"));

    const auto projectInfo = [&](ModelManagerTestHelper::Project *project, const Macros &macros,
                                 const ProjectFiles &projectFiles) {
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros(macros);
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, projectFiles);
        return ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});
    };
    const auto one = helper.createProject("one", projectDir / "one.pro");
    const auto two = helper.createProject("two", projectDir / "two.pro");
    helper.updateProjectInfo(
        projectInfo(one, {Macro("DEFINED_IN_ONE")},
                    {{ownSource, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}}));
    helper.updateProjectInfo(projectInfo(two, {}, {{otherSource, ProjectFile::CXXSource}}));

    if (reconfigureIncluder) {
        helper.updateProjectInfo(
            projectInfo(two, {Macro("DEFINED_IN_TWO")}, {{otherSource, ProjectFile::CXXSource}}));
    } else {
        helper.removeFromSnapshot({header});
        CppModelManager::updateSourceFiles({otherSource}).waitForFinished();
    }
    QCoreApplication::processEvents();

    const Document::Ptr doc = CppModelManager::document(header, DocumentLookup::SnapshotOnly);
    QVERIFY(doc);
    QCOMPARE(doc->globalSymbolCount(), 1);
    QCOMPARE(QByteArray(doc->globalSymbolAt(0)->name()->identifier()->chars()),
             QByteArray("NotInOne"));
}

// The header's own reading was never announced, so it is not in the index yet. The other
// part's reading takes its place there.
void ModelManagerTest::testAHeaderReadOnRequestIsAnnouncedWhenAnotherPartReadsIt()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "shared.h";
    const FilePath ownSource = projectDir / "one.cpp";
    const FilePath otherSource = projectDir / "two.cpp";
    QVERIFY(header.writeFileContents(
        "#ifdef DEFINED_IN_ONE\nclass InOne {};\n#else\nclass NotInOne {};\n#endif\n"));
    QVERIFY(ownSource.writeFileContents("int one;\n"));
    QVERIFY(otherSource.writeFileContents("#include \"shared.h\"\nint two;\n"));

    const auto addProject = [&](const QString &name, const Macros &macros,
                                const ProjectFiles &projectFiles) {
        const auto project = helper.createProject(name, projectDir / (name + ".pro"));
        RawProjectPart rpp;
        rpp.setQtVersion(Utils::QtMajorVersion::None);
        rpp.setMacros(macros);
        const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, projectFiles);
        helper.updateProjectInfo(
            ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    };
    addProject("one", {Macro("DEFINED_IN_ONE")},
               {{ownSource, ProjectFile::CXXSource}, {header, ProjectFile::CXXHeader}});
    addProject("two", {}, {{otherSource, ProjectFile::CXXSource}});

    helper.removeFromSnapshot({header});
    QVERIFY(CppModelManager::document(header, DocumentLookup::ReadIfNeeded));
    QVERIFY(CppModelManager::unannouncedDocuments().contains(header));

    QSignalSpy announced(CppModelManager::instance(), &CppModelManager::documentUpdated);
    CppModelManager::updateSourceFiles({otherSource}).waitForFinished();
    QCoreApplication::processEvents();

    QVERIFY(!CppModelManager::unannouncedDocuments().contains(header));
    const QList<Document::Ptr> announcedDocuments
        = Utils::transform<QList<Document::Ptr>>(announced, [](const QVariantList &args) {
              return args.first().value<Document::Ptr>();
          });
    const Document::Ptr doc = CppModelManager::document(header, DocumentLookup::SnapshotOnly);
    QVERIFY(doc);
    QVERIFY(announcedDocuments.contains(doc));
    QCOMPARE(doc->globalSymbolCount(), 1);
    QCOMPARE(QByteArray(doc->globalSymbolAt(0)->name()->identifier()->chars()),
             QByteArray("NotInOne"));
}

void ModelManagerTest::testAHeaderAppearingBetweenSessionsIsNoticed_data()
{
    QTest::addColumn<bool>("listedInProject");

    QTest::newRow("listed header") << true;
    // Not listed in the project, like a generated header, so only the include brings it in.
    QTest::newRow("unlisted header") << false;
}

void ModelManagerTest::testAHeaderAppearingBetweenSessionsIsNoticed()
{
    QFETCH(bool, listedInProject);

    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "uses_generated.cpp";
    const FilePath generated = projectDir / "generated.h";
    QVERIFY(source.writeFileContents("#include \"generated.h\"\nint main() { return 0; }\n"));
    const QByteArray proFile = "TEMPLATE = app\nTARGET = p\nSOURCES = uses_generated.cpp\n";
    QVERIFY((projectDir / "p.pro").writeFileContents(proFile));

    {
        SourceFilesRefreshGuard refreshGuard;
        ProjectOpenerAndCloser projectMgr;
        QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
        QVERIFY(refreshGuard.wait());
    }

    // The second session starts without the documents of the first.
    QVERIFY(!CppModelManager::snapshot().contains(source));

    QVERIFY(generated.writeFileContents("class Generated {};\n"));
    if (listedInProject)
        QVERIFY((projectDir / "p.pro").writeFileContents(proFile + "HEADERS = generated.h\n"));

    SourceFilesRefreshGuard refreshGuard;
    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
    QVERIFY(refreshGuard.wait());

    QCOMPARE(includedFilesOf(CppModelManager::snapshot(), source), FilePaths{generated});
    QTRY_VERIFY(
        !CppModelManager::locatorData().findSymbols(IndexItem::Class, "Generated").isEmpty());
}

// Between the sessions, a header of the same name appears in an include directory
// that is searched first, so the include must now resolve to the new header.
void ModelManagerTest::testAHeaderShadowingAnotherBetweenSessionsIsNoticed()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "uses_shadow.cpp";
    QVERIFY(source.writeFileContents("#include \"shadow.h\"\nint main() { return 0; }\n"));
    for (const QString &dir : QStringList{"first", "second"})
        QVERIFY((projectDir / dir).ensureWritableDir());
    const FilePath behind = projectDir / "second/shadow.h";
    const FilePath inFront = projectDir / "first/shadow.h";
    QVERIFY(behind.writeFileContents("class Behind {};\n"));
    const QByteArray proFile = "TEMPLATE = app\nTARGET = p\nINCLUDEPATH = first second\n"
                               "SOURCES = uses_shadow.cpp\nHEADERS = second/shadow.h\n";
    QVERIFY((projectDir / "p.pro").writeFileContents(proFile));

    {
        SourceFilesRefreshGuard refreshGuard;
        ProjectOpenerAndCloser projectMgr;
        QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
        QVERIFY(refreshGuard.wait());
        QCOMPARE(includedFilesOf(CppModelManager::snapshot(), source), FilePaths{behind});
    }

    // The second session starts without the documents of the first.
    QVERIFY(!CppModelManager::snapshot().contains(source));

    QVERIFY(inFront.writeFileContents("class InFront {};\n"));
    QVERIFY((projectDir / "p.pro").writeFileContents(proFile + "HEADERS += first/shadow.h\n"));

    SourceFilesRefreshGuard refreshGuard;
    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
    QVERIFY(refreshGuard.wait());

    QCOMPARE(includedFilesOf(CppModelManager::snapshot(), source), FilePaths{inFront});
}

// A header that did not exist when its includer was read.
void ModelManagerTest::testAHeaderAppearingReachesWhoeverIncludesIt()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "includes_generated.cpp";
    const FilePath generated = projectDir / "generated.h";
    QVERIFY(source.writeFileContents("#include \"generated.h\"\nint main() { return 0; }\n"));

    const auto project = helper.createProject("test_modelmanager_generated_header",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto firstPart = ProjectPart::create(project->projectFilePath(), rpp, {},
                                               {{source, ProjectFile::CXXSource}});
    QSet<FilePath> refreshed
        = helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}},
                                                       {firstPart}));
    QCOMPARE(refreshed, QSet<FilePath>{source});
    QVERIFY(!CppModelManager::snapshot().document(generated));

    QVERIFY(generated.writeFileContents("class Generated {};\n"));
    const auto secondPart = ProjectPart::create(project->projectFilePath(), rpp, {},
                                                {{source, ProjectFile::CXXSource},
                                                 {generated, ProjectFile::CXXHeader}});
    refreshed = helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}},
                                                             {secondPart}));

    QVERIFY(refreshed.contains(generated));
    QVERIFY2(refreshed.contains(source),
             "the file whose include the header answers was not read again");
    QCOMPARE(includedFilesOf(CppModelManager::snapshot(), source), FilePaths{generated});
}

void ModelManagerTest::testAHeaderAppearingDoesNotReviveUnreachableFiles()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "includes_helper.cpp";
    const FilePath helperHeader = projectDir / "helper.h";
    const FilePath generated = projectDir / "generated" / "generated.h";
    QVERIFY(source.writeFileContents("#include \"helper.h\"\nint main() { return 0; }\n"));
    QVERIFY(helperHeader.writeFileContents("#include \"generated.h\"\n"));

    const auto project = helper.createProject("test_modelmanager_unreachable_header",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto firstPart = ProjectPart::create(project->projectFilePath(), rpp, {},
                                               {{source, ProjectFile::CXXSource}});
    QSet<FilePath> refreshed
        = helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}},
                                                       {firstPart}));
    QCOMPARE(refreshed, QSet<FilePath>{source});
    QVERIFY(CppModelManager::snapshot().document(helperHeader));

    // The only file that reaches the helper header leaves the project in the same update.
    QVERIFY(generated.parentDir().createDir());
    QVERIFY(generated.writeFileContents("class Generated {};\n"));
    const auto secondPart = ProjectPart::create(project->projectFilePath(), rpp, {},
                                                {{generated, ProjectFile::CXXHeader}});
    refreshed = helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}},
                                                             {secondPart}));

    QCOMPARE(refreshed, QSet<FilePath>{generated});
    QVERIFY(!CppModelManager::snapshot().document(helperHeader));
}

void ModelManagerTest::testASecondSessionsSymbolSearchFindsTheSameSymbols()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    QVERIFY((projectDir / "outside").ensureWritableDir());
    const FilePath header = projectDir / "outside/outside.h";
    const FilePath source = projectDir / "searched.cpp";
    QVERIFY(header.writeFileContents("class NoProjectListsThis {};\n"));
    QVERIFY(source.writeFileContents(
        "#include <outside.h>\n"
        "class SearchedForClass {};\nint searchedForVariable;\nint main() { return 0; }\n"));
    QVERIFY((projectDir / "p.pro").writeFileContents(
        "TEMPLATE = app\nTARGET = p\nINCLUDEPATH += outside\nSOURCES = searched.cpp\n"));

    {
        SourceFilesRefreshGuard refreshGuard;
        ProjectOpenerAndCloser projectMgr;
        QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
        QVERIFY(refreshGuard.wait());
    }

    // The second session starts without the documents of the first one.
    QVERIFY(!CppModelManager::snapshot().contains(source));

    SourceFilesRefreshGuard refreshGuard;
    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
    QVERIFY(refreshGuard.wait());

    const auto foundIn = [](const FilePath &file, const QString &text, SymbolTypes types) {
        const SearchParameters parameters{text, {}, types, SearchProjectsOnly};
        QFuture<SearchResultItem> search = Utils::asyncRun(&searchForSymbols,
                                                           CppModelManager::snapshot(),
                                                           parameters,
                                                           QSet<FilePath>{file});
        search.waitForFinished();
        return Utils::anyOf(search.results(), [&text](const SearchResultItem &item) {
            return item.lineText().contains(text);
        });
    };
    const auto found = [&foundIn, &source](const QString &text, SymbolTypes types) {
        return foundIn(source, text, types);
    };

    QVERIFY2(foundIn(header, "NoProjectListsThis",
                     SymbolTypes(SymbolType::Classes) | SymbolType::Declarations),
             "a header no project lists was left out of a search for declarations");
    QVERIFY2(found("SearchedForClass", SymbolType::Classes),
             "a class in a project file was not found");
    QVERIFY2(!found("SearchedForClass", SymbolType::Functions),
             "the search answered with a kind that was not asked for");
    QVERIFY2(found("searchedForVariable", SymbolType::Declarations),
             "a declaration in a project file was not found");
}

void ModelManagerTest::testASecondSessionFindsTheSameDefinition()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "defined_elsewhere.h";
    const FilePath source = projectDir / "defined_elsewhere.cpp";
    QVERIFY(header.writeFileContents("class DefinedElsewhere { public: void theFunction(); };\n"));
    QVERIFY(source.writeFileContents("#include \"defined_elsewhere.h\"\n"
                                     "void DefinedElsewhere::theFunction() {}\n"));
    QVERIFY((projectDir / "p.pro").writeFileContents(
        "TEMPLATE = app\nTARGET = p\nHEADERS = defined_elsewhere.h\n"
        "SOURCES = defined_elsewhere.cpp\n"));

    {
        SourceFilesRefreshGuard refreshGuard;
        ProjectOpenerAndCloser projectMgr;
        QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
        QVERIFY(refreshGuard.wait());
    }

    // The second session starts without the documents of the first one.
    QVERIFY(!CppModelManager::snapshot().contains(source));

    SourceFilesRefreshGuard refreshGuard;
    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
    QVERIFY(refreshGuard.wait());

    bool indexKnowsTheDefinition = false;
    for (const IndexItem::Ptr &entry : CppModelManager::locatorData().findSymbols(
             IndexItem::Function, "theFunction")) {
        if (entry->isFunctionDefinition() && entry->filePath() == source)
            indexKnowsTheDefinition = true;
    }
    QVERIFY2(indexKnowsTheDefinition, "the index lost the definition across the two sessions");

    const CPlusPlus::Document::Ptr headerDocument = CppModelManager::snapshot().document(header);
    QVERIFY(headerDocument);
    CPlusPlus::Symbol *declaration = nullptr;
    for (int i = 0; i < headerDocument->globalSymbolCount(); ++i) {
        CPlusPlus::Class * const klass = headerDocument->globalSymbolAt(i)->asClass();
        if (!klass)
            continue;
        for (int j = 0; j < klass->memberCount(); ++j) {
            if (klass->memberAt(j)->type()->asFunctionType())
                declaration = klass->memberAt(j);
        }
    }
    QVERIFY2(declaration, "no declaration to look for a definition of");

    SymbolFinder finder;
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    CPlusPlus::Symbol * const definition
        = finder.findMatchingDefinition(declaration, snapshot, false);
    QVERIFY2(definition, "the definition was not found");
    QCOMPARE(definition->filePath(), source);
}

void ModelManagerTest::testAFileChangedInASecondSessionIsIndexedAgain()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "pulled.cpp";
    QVERIFY(source.writeFileContents("class BeforeThePull {};\nint main() { return 0; }\n"));
    QVERIFY((projectDir / "p.pro").writeFileContents(
        "TEMPLATE = app\nTARGET = p\nSOURCES = pulled.cpp\n"));

    // Backdated, or the change below could get the same time stamp on a coarse file system.
    {
        QFile file(source.toFSPathString());
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QDateTime(QDate(2000, 1, 1), QTime(0, 0)),
                                 QFileDevice::FileModificationTime));
    }

    const auto indexHas = [](const QString &name) {
        return !CppModelManager::locatorData().findSymbols(IndexItem::Class, name).isEmpty();
    };

    {
        SourceFilesRefreshGuard refreshGuard;
        ProjectOpenerAndCloser projectMgr;
        QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
        QVERIFY(refreshGuard.wait());
    }

    // The second session starts without the documents of the first one.
    QVERIFY(!CppModelManager::snapshot().contains(source));

    SourceFilesRefreshGuard refreshGuard;
    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
    QVERIFY(refreshGuard.wait());
    QVERIFY(indexHas("BeforeThePull"));

    QVERIFY(source.writeFileContents("class AfterThePull {};\nint main() { return 0; }\n"));

    SourceFilesRefreshGuard afterTheChange;
    CppModelManager::updateModifiedSourceFiles();
    QVERIFY2(afterTheChange.wait(), "nothing looked at the file that changed");

    QTRY_VERIFY2(indexHas("AfterThePull"), "the index kept describing the file as it was");
    QVERIFY(!indexHas("BeforeThePull"));
}

void ModelManagerTest::testASwitchedConfigurationIsNotAnsweredWithTheOldOne()
{
    Kit * const kit = kitWithQt();
    if (!kit)
        QSKIP("The test requires a valid kit with a C++ compiler and a Qt");

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    QVERIFY((projectDir / "outside").ensureWritableDir());
    const FilePath header = projectDir / "outside/outside.h";
    const FilePath source = projectDir / "switched.cpp";
    QVERIFY(header.writeFileContents("#ifdef READ_IN_DEBUG\nclass ReadInDebug {};\n"
                                     "#else\nclass ReadInRelease {};\n#endif\n"));
    QVERIFY(source.writeFileContents("#include <outside.h>\nint main() { return 0; }\n"));
    QVERIFY((projectDir / "p.pro").writeFileContents(
        "TEMPLATE = app\nTARGET = p\nCONFIG(debug, debug|release): DEFINES += READ_IN_DEBUG\n"
        "INCLUDEPATH += outside\nSOURCES = switched.cpp\n"));

    const auto indexHas = [](const QString &name) {
        return !CppModelManager::locatorData().findSymbols(IndexItem::Class, name).isEmpty();
    };
    const auto configuration = [](BuildConfiguration::BuildType type) -> BuildConfiguration * {
        Project * const project = ProjectManager::startupProject();
        if (!project || !project->activeTarget())
            return nullptr;
        return Utils::findOrDefault(project->activeTarget()->buildConfigurations(),
                                    [type](const BuildConfiguration *bc) {
                                        return bc->buildType() == type;
                                    });
    };
    const auto switchTo = [](BuildConfiguration *bc) {
        SourceFilesRefreshGuard refreshGuard;
        bc->project()->setActiveBuildConfiguration(bc, SetActive::Cascade);
        return refreshGuard.wait();
    };

    {
        SourceFilesRefreshGuard refreshGuard;
        ProjectOpenerAndCloser projectMgr;
        QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
        QVERIFY(refreshGuard.wait());
        BuildConfiguration * const debug = configuration(BuildConfiguration::Debug);
        BuildConfiguration * const release = configuration(BuildConfiguration::Release);
        QVERIFY2(debug && release, "the project has no debug and release configurations");
        if (debug != ProjectManager::startupProject()->activeBuildConfiguration())
            QVERIFY(switchTo(debug));
        QVERIFY(switchTo(release));
        QVERIFY(indexHas("ReadInRelease"));
    }

    // The second session starts without the documents of the first one.
    QVERIFY(!CppModelManager::snapshot().contains(source));

    SourceFilesRefreshGuard refreshGuard;
    ProjectOpenerAndCloser projectMgr;
    QVERIFY(projectMgr.open(projectDir / "p.pro", kit));
    QVERIFY(refreshGuard.wait());
    BuildConfiguration * const debug = configuration(BuildConfiguration::Debug);
    BuildConfiguration * const release = configuration(BuildConfiguration::Release);
    QVERIFY(debug && release);
    const bool opensInDebug = debug == ProjectManager::startupProject()->activeBuildConfiguration();
    if (!opensInDebug) {
        QVERIFY2(release == ProjectManager::startupProject()->activeBuildConfiguration(),
                 "the project opens in neither configuration");
    }
    const QString readFirst = opensInDebug ? QString("ReadInDebug") : QString("ReadInRelease");
    const QString readNext = opensInDebug ? QString("ReadInRelease") : QString("ReadInDebug");

    QTRY_VERIFY2(indexHas(readFirst), "the header was not read in the configuration opened");

    QVERIFY(switchTo(opensInDebug ? release : debug));
    QVERIFY2(indexHas(readNext), "the header was not taken under the new configuration");
    QVERIFY2(!indexHas(readFirst), "the old configuration's reading was kept");
}

void ModelManagerTest::testAnUpdateThatChangesNothingKeepsTheNextOneIncremental()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath first = projectDir / "first.cpp";
    const FilePath second = projectDir / "second.cpp";
    QVERIFY(first.writeFileContents("class First {};\n"));
    QVERIFY(second.writeFileContents("class Second {};\n"));

    const auto project = helper.createProject("test_modelmanager_noop_update",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto projectInfo = [&](const ProjectFiles &files) {
        return ProjectInfo::create({project, KitInfo(nullptr), {}, {}},
                                   {ProjectPart::create(project->projectFilePath(), rpp, {},
                                                        files)});
    };
    const ProjectFile firstFile(first, ProjectFile::CXXSource);
    const ProjectFile secondFile(second, ProjectFile::CXXSource);
    QCOMPARE(helper.updateProjectInfo(projectInfo({firstFile})), QSet<FilePath>{first});

    // Like a reparse of the project that finds nothing changed. It indexes nothing, so
    // there is no refresh to wait for, only the watcher's report.
    CppModelManager::updateProjectInfo(projectInfo({firstFile})).waitForFinished();
    QCoreApplication::processEvents();

    QCOMPARE(helper.updateProjectInfo(projectInfo({firstFile, secondFile})),
             QSet<FilePath>{second});
}

void ModelManagerTest::testAFileJustOverTheSizeLimitIsNotIndexed()
{
    const CppCodeModelSettingsData globalSettingsBackup
        = CppCodeModelSettings::settingsForProject(nullptr);
    const QScopeGuard restoreGlobalSettings(
        [&] { CppCodeModelSettings::setGlobal(globalSettingsBackup); });
    CppCodeModelSettingsData settings = globalSettingsBackup;
    settings.skipIndexingBigFiles = true;
    settings.indexerFileSizeLimitInMb = 1;
    CppCodeModelSettings::setGlobal(settings);

    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath small = projectDir / "small.cpp";
    const FilePath tooBig = projectDir / "too_big.cpp";
    QVERIFY(small.writeFileContents("class Small {};\n"));
    QVERIFY(tooBig.writeFileContents("//" + QByteArray(1500 * 1000, 'x') + '\n'));

    const auto project = helper.createProject("test_modelmanager_size_limit",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{small, ProjectFile::CXXSource},
                                           {tooBig, ProjectFile::CXXSource}});
    QCOMPARE(helper.updateProjectInfo(
                 ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part})),
             QSet<FilePath>{small});
}

void ModelManagerTest::testAFileTheIndexerDoesNotDeliverIsReadOnRequest()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "read_on_request.cpp";
    const FilePath header = projectDir / "read_on_request.h";
    QVERIFY(header.writeFileContents("class InTheHeader {};\n"));
    QVERIFY(source.writeFileContents("#include \"read_on_request.h\"\nclass InTheSource {};\n"));

    const auto project = helper.createProject("test_modelmanager_read_on_request",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{source, ProjectFile::CXXSource}});
    const auto projectInfo = ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part});
    QCOMPARE(helper.updateProjectInfo(projectInfo), QSet<FilePath>{source});

    // Like a reparse of the project that finds nothing changed.
    CppModelManager::updateProjectInfo(projectInfo).waitForFinished();
    QCoreApplication::processEvents();

    helper.removeFromSnapshot({source, header});
    QVERIFY(!CppModelManager::document(source, DocumentLookup::SnapshotOnly));

    QSignalSpy announced(CppModelManager::instance(), &CppModelManager::documentUpdated);
    const Document::Ptr doc = CppModelManager::document(source, DocumentLookup::ReadIfNeeded);
    QVERIFY2(doc, "the file of a fully indexed project was not read");
    QCOMPARE(doc->globalSymbolCount(), 1);
    QCOMPARE(doc->globalSymbolAt(0)->name()->identifier()->chars(), "InTheSource");
    QVERIFY2(CppModelManager::document(header, DocumentLookup::SnapshotOnly),
             "the include closure was not kept");
    QCOMPARE(CppModelManager::unannouncedDocuments(), (QSet<FilePath>{source, header}));
    QVERIFY(announced.isEmpty());

    // The next pass over the file reads the documents again and announces them.
    CppModelManager::updateSourceFiles({source}).waitForFinished();
    QTRY_VERIFY(CppModelManager::unannouncedDocuments().isEmpty());
    QVERIFY(Utils::contains(announced, [&source](const QList<QVariant> &arguments) {
        return arguments.first().value<Document::Ptr>()->filePath() == source;
    }));
}

void ModelManagerTest::testAFileIsNotReadOnRequestWhileItsProjectIsBeingIndexed()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "indexed_already.cpp";
    const FilePath added = projectDir / "added_later.cpp";
    QVERIFY(source.writeFileContents("class IndexedAlready {};\n"));
    QVERIFY(added.writeFileContents("class AddedLater {};\n"));

    const auto project = helper.createProject("test_modelmanager_not_read_while_indexing",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto projectInfo = [&](const ProjectFiles &files) {
        return ProjectInfo::create({project, KitInfo(nullptr), {}, {}},
                                   {ProjectPart::create(project->projectFilePath(), rpp, {},
                                                        files)});
    };
    const ProjectFile sourceFile(source, ProjectFile::CXXSource);
    QCOMPARE(helper.updateProjectInfo(projectInfo({sourceFile})), QSet<FilePath>{source});
    helper.removeFromSnapshot({source});

    // The pass for the added file leaves the source alone.
    QFuture<void> pass = CppModelManager::updateProjectInfo(
        projectInfo({sourceFile, {added, ProjectFile::CXXSource}}));
    QVERIFY2(!CppModelManager::document(source, DocumentLookup::ReadIfNeeded),
             "a file was read while its project was being indexed");

    pass.waitForFinished();
    QCoreApplication::processEvents();
    QVERIFY(CppModelManager::document(source, DocumentLookup::ReadIfNeeded));
}

void ModelManagerTest::testAProjectIsFullyIndexedWhenTheEndOfItsIndexingIsReported_data()
{
    QTest::addColumn<bool>("viaTheTask");

    QTest::newRow("end of the indexing task") << true;
    QTest::newRow("sourceFilesRefreshed()") << false;
}

void ModelManagerTest::testAProjectIsFullyIndexedWhenTheEndOfItsIndexingIsReported()
{
    QFETCH(bool, viaTheTask);

    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath source = projectDir / "indexed.cpp";
    QVERIFY(source.writeFileContents("class Indexed {};\n"));

    const auto project = helper.createProject("test_modelmanager_fully_indexed_when_reported",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{source, ProjectFile::CXXSource}});

    // Only a fully indexed project has its files read on request.
    std::optional<bool> readableOnRequest;
    const auto check = [&] {
        if (readableOnRequest)
            return;
        helper.removeFromSnapshot({source});
        readableOnRequest = bool(CppModelManager::document(source, DocumentLookup::ReadIfNeeded));
    };
    QObject receiver;
    if (viaTheTask) {
        connect(Core::ProgressManager::instance(), &Core::ProgressManager::allTasksFinished,
                &receiver, [&](Id type) {
                    if (type == Constants::TASK_INDEX)
                        check();
                });
    } else {
        connect(CppModelManager::instance(), &CppModelManager::sourceFilesRefreshed,
                &receiver, [&](const QSet<FilePath> &files) {
                    if (files.contains(source))
                        check();
                });
    }

    CppModelManager::updateProjectInfo(
        ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    QTRY_VERIFY(readableOnRequest);
    QVERIFY2(*readableOnRequest,
             "the project did not count as fully indexed when the end of its indexing was "
             "reported");
}

void ModelManagerTest::testOnlyTheLastOfTwoProjectUpdatesIsReported()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath first = projectDir / "first.cpp";
    const FilePath second = projectDir / "second.cpp";
    QVERIFY(first.writeFileContents("class First {};\n"));
    QVERIFY(second.writeFileContents("class Second {};\n"));

    const auto project = helper.createProject("test_modelmanager_last_update_reported",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto projectInfo = [&](const ProjectFiles &files) {
        return ProjectInfo::create({project, KitInfo(nullptr), {}, {}},
                                   {ProjectPart::create(project->projectFilePath(), rpp, {},
                                                        files)});
    };
    const ProjectFile firstFile(first, ProjectFile::CXXSource);
    const ProjectFile secondFile(second, ProjectFile::CXXSource);

    // The second update cancels the pass of the first one, whether that is still running
    // or not, as the end of a pass is reported only once the event loop runs.
    QSignalSpy refreshed(CppModelManager::instance(), &CppModelManager::sourceFilesRefreshed);
    QFuture<void> canceledPass = CppModelManager::updateProjectInfo(projectInfo({firstFile}));
    QFuture<void> lastPass
        = CppModelManager::updateProjectInfo(projectInfo({firstFile, secondFile}));
    canceledPass.waitForFinished();
    lastPass.waitForFinished();
    QCoreApplication::processEvents();

    QCOMPARE(refreshed.count(), 1);
    QCOMPARE(refreshed.first().first().value<QSet<FilePath>>(), (QSet<FilePath>{first, second}));
}

void ModelManagerTest::testReadingOnRequestKeepsTheDocumentsThatAreThere()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "forks.h";
    const FilePath definesFirst = projectDir / "defines_first.cpp";
    const FilePath definesNothing = projectDir / "defines_nothing.cpp";
    QVERIFY(header.writeFileContents(
        "#ifdef FIRST\nclass WithFirst {};\n#else\nclass WithoutFirst {};\n#endif\n"));
    QVERIFY(definesFirst.writeFileContents("#define FIRST\n#include \"forks.h\"\n"));
    QVERIFY(definesNothing.writeFileContents("#include \"forks.h\"\n"));

    const auto project = helper.createProject("test_modelmanager_keeps_documents",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{definesFirst, ProjectFile::CXXSource},
                                           {definesNothing, ProjectFile::CXXSource}});
    helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));

    // Which source the header was read for depends on the indexing order. Reading the other
    // one on request reads the header again, as it forks on a macro that source sets
    // differently.
    const Document::Ptr headerBefore = CppModelManager::document(header,
                                                                 DocumentLookup::SnapshotOnly);
    QVERIFY(headerBefore);
    QCOMPARE(headerBefore->globalSymbolCount(), 1);
    const QByteArray readWith = headerBefore->globalSymbolAt(0)->name()->identifier()->chars();
    const FilePath other = readWith == "WithFirst" ? definesNothing : definesFirst;
    helper.removeFromSnapshot({other});

    QVERIFY(CppModelManager::document(other, DocumentLookup::ReadIfNeeded));
    QCOMPARE(CppModelManager::document(header, DocumentLookup::SnapshotOnly).data(),
             headerBefore.data());
    QCOMPARE(CppModelManager::unannouncedDocuments(), QSet<FilePath>{other});
}

void ModelManagerTest::testReadingOnRequestFollowsTheIndexersRules_data()
{
    QTest::addColumn<bool>("enableIndexing");
    QTest::addColumn<bool>("ignoreExcluded");
    QTest::addColumn<bool>("excludedIsBig");

    QTest::newRow("ignore pattern") << true << true << false;
    QTest::newRow("size limit") << true << false << true;
    QTest::newRow("indexing disabled") << false << false << false;
}

void ModelManagerTest::testReadingOnRequestFollowsTheIndexersRules()
{
    QFETCH(bool, enableIndexing);
    QFETCH(bool, ignoreExcluded);
    QFETCH(bool, excludedIsBig);

    // The indexer takes the settings from there, the read path from the project info.
    const CppCodeModelSettingsData globalSettingsBackup
        = CppCodeModelSettings::settingsForProject(nullptr);
    const QScopeGuard restoreGlobalSettings(
        [&] { CppCodeModelSettings::setGlobal(globalSettingsBackup); });
    CppCodeModelSettingsData settings = globalSettingsBackup;
    settings.enableIndexing = enableIndexing;
    settings.ignoreFiles = ignoreExcluded;
    settings.ignorePattern = "*excluded*";
    settings.skipIndexingBigFiles = excludedIsBig;
    settings.indexerFileSizeLimitInMb = 1;
    CppCodeModelSettings::setGlobal(settings);

    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath control = projectDir / "control.cpp";
    const FilePath included = projectDir / "included.h";
    const FilePath excluded = projectDir / "excluded.cpp";
    QVERIFY(control.writeFileContents("#include \"included.h\"\nclass Control {};\n"));
    // The size limit applies to the files to index, not to what they include.
    QByteArray padding;
    if (excludedIsBig)
        padding = "//" + QByteArray(1500 * 1000, 'x') + '\n';
    QVERIFY(included.writeFileContents("class Included {};\n" + padding));
    QVERIFY(excluded.writeFileContents("class Excluded {};\n" + padding));

    const auto project = helper.createProject("test_modelmanager_read_rules",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{control, ProjectFile::CXXSource},
                                           {excluded, ProjectFile::CXXSource}});
    helper.updateProjectInfo(ProjectInfo::cloneWithNewSettings(
        ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}), settings));
    QVERIFY2(!CppModelManager::document(excluded, DocumentLookup::SnapshotOnly),
             "the indexer read the file the rule excludes");
    QCOMPARE(bool(CppModelManager::document(included, DocumentLookup::SnapshotOnly)),
             enableIndexing);

    // Read with what it includes, unless the rule excludes the whole project.
    helper.removeFromSnapshot({control, included});
    QCOMPARE(bool(CppModelManager::document(control, DocumentLookup::ReadIfNeeded)),
             enableIndexing);
    QCOMPARE(bool(CppModelManager::document(included, DocumentLookup::SnapshotOnly)),
             enableIndexing);
    QVERIFY(!CppModelManager::document(excluded, DocumentLookup::ReadIfNeeded));
}

void ModelManagerTest::testADefinitionInAFileTheIndexerDoesNotDeliverIsFound()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath projectDir = tmpDir.filePath();
    const FilePath header = projectDir / "declared.h";
    const FilePath source = projectDir / "defined.cpp";
    QVERIFY(header.writeFileContents("class Declared { public: void theFunction(); };\n"));
    QVERIFY(source.writeFileContents("#include \"declared.h\"\n"
                                     "void Declared::theFunction() {}\n"));

    const auto project = helper.createProject("test_modelmanager_definition_not_delivered",
                                              projectDir / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {},
                                          {{source, ProjectFile::CXXSource},
                                           {header, ProjectFile::CXXHeader}});
    helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));

    // The index still has the definition, the snapshot no longer has its file.
    helper.removeFromSnapshot({source});

    const Document::Ptr headerDocument
        = CppModelManager::document(header, DocumentLookup::SnapshotOnly);
    QVERIFY(headerDocument);
    QCOMPARE(headerDocument->globalSymbolCount(), 1);
    CPlusPlus::Class * const klass = headerDocument->globalSymbolAt(0)->asClass();
    QVERIFY(klass);
    QCOMPARE(klass->memberCount(), 1);
    CPlusPlus::Symbol * const declaration = klass->memberAt(0);

    SymbolFinder finder;
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    CPlusPlus::Symbol * const definition
        = finder.findMatchingDefinition(declaration, snapshot, true);
    QVERIFY2(definition, "the definition in a file the snapshot lacks was not found");
    QCOMPARE(definition->filePath(), source);

    // The snapshot passed now has the document, which must outlive a re-read of it.
    const QWeakPointer<CPlusPlus::Document> definedIn = snapshot.document(source);
    QVERIFY(definedIn);
    CppSourceProcessor processor(CPlusPlus::Snapshot(), [](const Document::Ptr &) {});
    processor.run(source);
    const Document::Ptr readAgain = processor.snapshot().document(source);
    QVERIFY(readAgain);
    readAgain->setRevision(definedIn.toStrongRef()->revision() + 1);
    QVERIFY(CppModelManager::replaceDocument(readAgain));
    QVERIFY2(!definedIn.isNull(),
             "the document behind the definition went with the snapshot's copy of it");
    QCOMPARE(definition->filePath(), source);
}

// The first function declaration in the scope, looking into namespaces and classes.
static CPlusPlus::Symbol *firstFunctionDeclaration(const CPlusPlus::Scope *scope)
{
    for (int i = 0; i < scope->memberCount(); ++i) {
        CPlusPlus::Symbol * const member = scope->memberAt(i);
        if (member->asDeclaration() && member->type()->asFunctionType())
            return member;
        if (const CPlusPlus::Scope * const nested = member->asNamespace()) {
            if (CPlusPlus::Symbol * const declaration = firstFunctionDeclaration(nested))
                return declaration;
        }
        if (const CPlusPlus::Scope * const nested = member->asClass()) {
            if (CPlusPlus::Symbol * const declaration = firstFunctionDeclaration(nested))
                return declaration;
        }
    }
    return nullptr;
}

// Indexes a project of the given header and sources, then removes the sources from the
// snapshot, so that only the locator index still knows them. Returns the header's first
// function declaration.
static CPlusPlus::Symbol *declarationWithSourcesOutsideSnapshot(
    ModelManagerTestHelper &helper, const FilePath &header, const FilePaths &sources)
{
    const auto project = helper.createProject("test_modelmanager_sources_outside_snapshot",
                                              header.parentDir() / "p.pro");
    RawProjectPart rpp;
    rpp.setQtVersion(Utils::QtMajorVersion::None);
    QList<ProjectFile> files{{header, ProjectFile::CXXHeader}};
    for (const FilePath &source : sources)
        files.append({source, ProjectFile::CXXSource});
    const auto part = ProjectPart::create(project->projectFilePath(), rpp, {}, files);
    helper.updateProjectInfo(ProjectInfo::create({project, KitInfo(nullptr), {}, {}}, {part}));
    helper.removeFromSnapshot(Utils::toSet(sources));

    const Document::Ptr headerDocument
        = CppModelManager::document(header, DocumentLookup::SnapshotOnly);
    return headerDocument ? firstFunctionDeclaration(headerDocument->globalNamespace())
                          : nullptr;
}

void ModelManagerTest::testOnlyFilesThatCanHoldTheDefinitionAreRead_data()
{
    QTest::addColumn<QByteArray>("headerContents");
    QTest::addColumn<QByteArray>("sourceContents");
    QTest::addColumn<bool>("found");

    QTest::newRow("destructor")
        << QByteArray("class Declared { public: ~Declared(); };\n")
        << QByteArray("#include \"declared.h\"\n"
                      "Declared::~Declared() {}\n")
        << true;
    QTest::newRow("operator")
        << QByteArray("class Declared { public: bool operator==(const Declared &) const; };\n")
        << QByteArray("#include \"declared.h\"\n"
                      "bool Declared::operator==(const Declared &) const { return true; }\n")
        << true;
    QTest::newRow("class named in a using directive")
        << QByteArray("namespace NS { class Declared { public: void theFunction(); }; }\n")
        << QByteArray("#include \"declared.h\"\n"
                      "using namespace NS;\n"
                      "void Declared::theFunction() {}\n")
        << true;
    QTest::newRow("member of another class")
        << QByteArray("class Declared { public: void theFunction(); };\n")
        << QByteArray("class Other { public: void theFunction(); };\n"
                      "void Other::theFunction() {}\n")
        << false;
    QTest::newRow("member of a class instead of a free function")
        << QByteArray("void theFunction();\n")
        << QByteArray("class Other { public: void theFunction(); };\n"
                      "void Other::theFunction() {}\n")
        << false;
    QTest::newRow("function of another namespace")
        << QByteArray("namespace NS { void theFunction(); }\n")
        << QByteArray("namespace Other { void theFunction() {} }\n")
        << false;
    QTest::newRow("function of an anonymous namespace instead of a global one")
        << QByteArray("void theFunction();\n")
        << QByteArray("namespace { void theFunction() {} }\n")
        << false;
    QTest::newRow("function of an inline namespace defined in the enclosing one")
        << QByteArray("namespace NS { inline namespace V1 { void theFunction(); } }\n")
        << QByteArray("#include \"declared.h\"\n"
                      "void NS::theFunction() {}\n")
        << true;
}

void ModelManagerTest::testOnlyFilesThatCanHoldTheDefinitionAreRead()
{
    QFETCH(QByteArray, headerContents);
    QFETCH(QByteArray, sourceContents);
    QFETCH(bool, found);

    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath header = tmpDir.filePath() / "declared.h";
    const FilePath source = tmpDir.filePath() / "defined.cpp";
    QVERIFY(header.writeFileContents(headerContents));
    QVERIFY(source.writeFileContents(sourceContents));

    CPlusPlus::Symbol * const declaration
        = declarationWithSourcesOutsideSnapshot(helper, header, {source});
    QVERIFY(declaration);

    SymbolFinder finder;
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    CPlusPlus::Function * const definition
        = finder.findMatchingDefinition(declaration, snapshot, true);
    QCOMPARE(definition ? definition->filePath() : FilePath(), found ? source : FilePath());
    QCOMPARE(bool(CppModelManager::document(source, DocumentLookup::SnapshotOnly)), found);

    // Closing the project removes from the index only what is in the snapshot.
    QVERIFY(CppModelManager::document(source, DocumentLookup::ReadIfNeeded));
}

void ModelManagerTest::testAllDefinitionsIncludeThoseInFilesTheIndexerDoesNotDeliver()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath header = tmpDir.filePath() / "declared.h";
    const FilePath inSnapshot = tmpDir.filePath() / "defined_here.cpp";
    const FilePath outsideSnapshot = tmpDir.filePath() / "defined_there.cpp";
    QVERIFY(header.writeFileContents("class Declared { public: void theFunction(); };\n"));
    const QByteArray definition = "#include \"declared.h\"\n"
                                  "void Declared::theFunction() {}\n";
    QVERIFY(inSnapshot.writeFileContents(definition));
    QVERIFY(outsideSnapshot.writeFileContents(definition));

    CPlusPlus::Symbol * const declaration
        = declarationWithSourcesOutsideSnapshot(helper, header, {inSnapshot, outsideSnapshot});
    QVERIFY(declaration);
    QVERIFY(CppModelManager::document(inSnapshot, DocumentLookup::ReadIfNeeded));

    SymbolFinder finder;
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    const QList<CPlusPlus::Function *> definitions
        = finder.findMatchingDefinitions(declaration, snapshot, true, false);
    QCOMPARE(Utils::transform<QSet>(definitions, &CPlusPlus::Symbol::filePath),
             QSet<FilePath>({inSnapshot, outsideSnapshot}));
}

void ModelManagerTest::testACopyTakenBeforeAReadOnRequestStillFindsTheDefinition()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath header = tmpDir.filePath() / "declared.h";
    const FilePath source = tmpDir.filePath() / "defined.cpp";
    QVERIFY(header.writeFileContents("class Declared { public: void theFunction(); };\n"));
    QVERIFY(source.writeFileContents("#include \"declared.h\"\n"
                                     "void Declared::theFunction() {}\n"));

    CPlusPlus::Symbol * const declaration
        = declarationWithSourcesOutsideSnapshot(helper, header, {source});
    QVERIFY(declaration);

    // As when a caller copies its snapshot for each of several searches.
    CPlusPlus::Snapshot first = CppModelManager::snapshot();
    CPlusPlus::Snapshot second = first;
    SymbolFinder finder;
    CPlusPlus::Function *definition = finder.findMatchingDefinition(declaration, first, true);
    QCOMPARE(definition ? definition->filePath() : FilePath(), source);
    QVERIFY(CppModelManager::document(source, DocumentLookup::SnapshotOnly));
    definition = finder.findMatchingDefinition(declaration, second, true);
    QCOMPARE(definition ? definition->filePath() : FilePath(), source);
}

void ModelManagerTest::testTheClosestDefinitionOutsideTheSnapshotIsFound()
{
    ModelManagerTestHelper helper;

    // Defined alike in each directory, as by several applications with a class of the
    // same name.
    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath header = tmpDir.filePath() / "near" / "declared.h";
    QVERIFY(header.parentDir().ensureWritableDir());
    QVERIFY(header.writeFileContents("class Declared { public: void theFunction(); };\n"));
    const FilePath nearSource = header.parentDir() / "defined.cpp";
    FilePaths sources{nearSource};
    for (int i = 0; i < 8; ++i)
        sources.append(tmpDir.filePath() / QString("far%1").arg(i) / "defined.cpp");
    for (const FilePath &source : std::as_const(sources)) {
        QVERIFY(source.parentDir().ensureWritableDir());
        QVERIFY(source.writeFileContents("#include \"" + header.path().toUtf8() + "\"\n"
                                         "void Declared::theFunction() {}\n"));
    }

    CPlusPlus::Symbol * const declaration
        = declarationWithSourcesOutsideSnapshot(helper, header, sources);
    QVERIFY(declaration);

    SymbolFinder finder;
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    CPlusPlus::Function * const definition
        = finder.findMatchingDefinition(declaration, snapshot, true);
    QCOMPARE(definition ? definition->filePath() : FilePath(), nearSource);

    // Closing the project removes from the index only what is in the snapshot.
    for (const FilePath &source : std::as_const(sources))
        QVERIFY(CppModelManager::document(source, DocumentLookup::ReadIfNeeded));
}

void ModelManagerTest::testASourceThatLeftTheSnapshotIsStillSearched()
{
    ModelManagerTestHelper helper;

    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath header = tmpDir.filePath() / "declared.h";
    const FilePath source = tmpDir.filePath() / "defined.cpp";
    QVERIFY(header.writeFileContents("class Declared { public: void theFunction(); };\n"));
    QVERIFY(source.writeFileContents("#include \"declared.h\"\n"
                                     "void Declared::theFunction() {}\n"));

    CPlusPlus::Symbol * const declaration
        = declarationWithSourcesOutsideSnapshot(helper, header, {source});
    QVERIFY(declaration);

    // The finder remembers the files of a first search, among them the source.
    QVERIFY(CppModelManager::document(source, DocumentLookup::ReadIfNeeded));
    SymbolFinder finder;
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    CPlusPlus::Function *definition = finder.findMatchingDefinition(declaration, snapshot, true);
    QCOMPARE(definition ? definition->filePath() : FilePath(), source);

    helper.removeFromSnapshot({source});
    snapshot = CppModelManager::snapshot();
    definition = finder.findMatchingDefinition(declaration, snapshot, true);
    QCOMPARE(definition ? definition->filePath() : FilePath(), source);
}

static int softAssertCount = 0;
static QtMessageHandler previousMessageHandler = nullptr;

static void countSoftAsserts(
    QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (message.contains("SOFT ASSERT"))
        ++softAssertCount;
    if (previousMessageHandler)
        previousMessageHandler(type, context, message);
}

void ModelManagerTest::testAFileThatCannotBeReadOnRequestIsSkipped()
{
    ModelManagerTestHelper helper;

    // The indexer reads the unlisted header as an include, reading on request does not.
    TemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath header = tmpDir.filePath() / "declared.h";
    const FilePath unlisted = tmpDir.filePath() / "unlisted.h";
    const FilePath source = tmpDir.filePath() / "main.cpp";
    QVERIFY(header.writeFileContents("class Declared { public: void theFunction(); };\n"));
    QVERIFY(unlisted.writeFileContents("#include \"declared.h\"\n"
                                       "inline void Declared::theFunction() {}\n"));
    QVERIFY(source.writeFileContents("#include \"unlisted.h\"\n"));

    CPlusPlus::Symbol * const declaration
        = declarationWithSourcesOutsideSnapshot(helper, header, {source});
    QVERIFY(declaration);
    helper.removeFromSnapshot({unlisted});
    QVERIFY(!CppModelManager::document(unlisted, DocumentLookup::ReadIfNeeded));

    softAssertCount = 0;
    previousMessageHandler = qInstallMessageHandler(countSoftAsserts);
    const QScopeGuard restoreMessageHandler(
        [] { qInstallMessageHandler(previousMessageHandler); });
    SymbolFinder finder;
    CPlusPlus::Snapshot snapshot = CppModelManager::snapshot();
    QVERIFY(!finder.findMatchingDefinition(declaration, snapshot, true));
    QCOMPARE(softAssertCount, 0);

    // Closing the project removes from the index only what is in the snapshot.
    QVERIFY(CppModelManager::document(source, DocumentLookup::ReadIfNeeded));
    QVERIFY(CppModelManager::document(unlisted, DocumentLookup::SnapshotOnly));
}

} // CppEditor::Internal
