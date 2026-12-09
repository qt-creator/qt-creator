// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "cppindexingsupport.h"

#include "builtineditordocumentparser.h"
#include "cppchecksymbols.h"
#include "cppsourceprocessor.h"
#include "searchsymbols.h"

#include <cplusplus/LookupContext.h>

#include <utils/async.h>
#include <utils/filepath.h>
#include <utils/searchresultitem.h>
#include <utils/stringutils.h>
#include <utils/temporarydirectory.h>

#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QRegularExpression>

#include <algorithm>

using namespace Utils;

namespace CppEditor::Internal {

static Q_LOGGING_CATEGORY(indexerLog, "qtc.cppeditor.indexer", QtWarningMsg)

class ParseParams
{
public:
    ProjectExplorer::HeaderPaths headerPaths;
    WorkingCopy workingCopy;
    QSet<FilePath> sourceFiles;
};

class WriteTaskFileForDiagnostics
{
    Q_DISABLE_COPY(WriteTaskFileForDiagnostics)

public:
    WriteTaskFileForDiagnostics()
    {
        const QString fileName = TemporaryDirectory::masterDirectoryPath()
                                 + "/qtc_findErrorsIndexing.diagnostics."
                                 + QDateTime::currentDateTime().toString("yyMMdd_HHmm") + ".tasks";

        m_file.setFileName(fileName);
        Q_ASSERT(m_file.open(QIODevice::WriteOnly | QIODevice::Text));
        m_out.setDevice(&m_file);

        qDebug("FindErrorsIndexing: Task file for diagnostics is \"%s\".",
               qPrintable(m_file.fileName()));
    }

    ~WriteTaskFileForDiagnostics()
    {
        qDebug("FindErrorsIndexing: %d diagnostic messages written to \"%s\".",
               m_processedDiagnostics, qPrintable(m_file.fileName()));
    }

    void process(const CPlusPlus::Document::Ptr document)
    {
        using namespace CPlusPlus;
        const QString fileName = document->filePath().toUrlishString();

        const QList<DiagnosticMessage> messages = document->diagnosticMessages();
        for (const DiagnosticMessage &message : messages) {
            ++m_processedDiagnostics;

            QString type;
            switch (message.level()) {
            case DiagnosticMessage::Warning:
                type = QLatin1String("warn"); break;
            case DiagnosticMessage::Error:
            case DiagnosticMessage::Fatal:
                type = QLatin1String("err"); break;
            default:
                break;
            }

            // format: file\tline\ttype\tdescription
            m_out << fileName << "\t"
                  << message.line() << "\t"
                  << type << "\t"
                  << message.text() << "\n";
        }
    }

private:
    QFile m_file;
    QTextStream m_out;
    int m_processedDiagnostics = 0;
};

static void classifyFiles(const QSet<FilePath> &files, ProjectFiles *headers, ProjectFiles *sources)
{
    for (const FilePath &file : files) {
        const ProjectFile projectFile(file, ProjectFile::classify(file));
        if (projectFile.isSource())
            sources->append(projectFile);
        else
            headers->append(projectFile);
    }
}

static void indexFindErrors(QPromise<QSet<FilePath>> &promise, const ParseParams params)
{
    ProjectFiles sources, headers;
    classifyFiles(params.sourceFiles, &headers, &sources);
    static const auto cmp = [](const ProjectFile &pf1, const ProjectFile &pf2) {
        return pf1.path < pf2.path;
    };
    Utils::sort(sources, cmp);
    Utils::sort(headers, cmp);
    ProjectFiles files = sources + headers;

    WriteTaskFileForDiagnostics taskFileWriter;
    QElapsedTimer timer;
    timer.start();

    for (int i = 0, end = files.size(); i < end ; ++i) {
        if (promise.isCanceled())
            break;

        const FilePath file = files.at(i).path;
        qDebug("FindErrorsIndexing: \"%s\"", qPrintable(file.toUserOutput()));

        // Parse the file as precisely as possible
        BuiltinEditorDocumentParser parser(file);
        parser.setReleaseSourceAndAST(false);
        parser.update({CppModelManager::workingCopy(), nullptr, Language::Cxx, false});
        CPlusPlus::Document::Ptr document = parser.document();
        QTC_ASSERT(document, return);

        // Write diagnostic messages
        taskFileWriter.process(document);

        // Look up symbols
        CPlusPlus::LookupContext context(document, parser.snapshot());
        CheckSymbols::go(document, {}, context, QList<CheckSymbols::Result>()).waitForFinished();

        document->releaseSourceAndAST();

        promise.setProgressValue(i + 1);
    }

    const QString elapsedTime = Utils::formatElapsedTime(timer.elapsed());
    qDebug("FindErrorsIndexing: %s", qPrintable(elapsedTime));
}

static void index(QPromise<QSet<FilePath>> &promise, const ParseParams params)
{
    ProjectFiles sources;
    ProjectFiles headers;
    classifyFiles(params.sourceFiles, &headers, &sources);

    const FilePath &conf = CppModelManager::configurationFileName();
    // The source processor reuses a document of its global snapshot instead of announcing
    // another revision where a reading comes out the same. Only for the configuration: the
    // files of the pass must be announced. A configuration read before in this pass is given
    // as its own reading.
    CPlusPlus::Snapshot globalConfiguration;
    if (const CPlusPlus::Document::Ptr doc = CppModelManager::snapshot().document(conf))
        globalConfiguration.insert(doc);
    QHash<int, CPlusPlus::Document::Ptr> configurationsRead;

    // Each file is read with the configuration of its own project part. The sources come
    // before the headers, and both are grouped by configuration, so that each configuration
    // is read once per phase and the headers of a configuration can share an environment.
    struct File
    {
        ProjectFile projectFile;
        ProjectPart::ConstPtr part;  // null for a file no part lists
        int configuration;           // index into configurations
        bool isSource;
    };
    QList<File> files;
    files.reserve(sources.size() + headers.size());
    QByteArrayList configurations;
    QHash<QByteArray, int> indexOfConfiguration;
    QHash<ProjectPart::ConstPtr, int> configurationOfPart;
    // A file that no part lists keeps the working copy's configuration, which has the macros of
    // all projects as they are now. The fallback part is updated only some time later.
    const QByteArray unlistedConfiguration = params.workingCopy.source(conf).value_or(
        QByteArray());
    const auto configurationOf = [&](const ProjectPart::ConstPtr &part) {
        auto known = configurationOfPart.constFind(part);
        if (known == configurationOfPart.cend()) {
            const QByteArray configuration = part ? CppModelManager::configurationFor(*part)
                                                  : unlistedConfiguration;
            int index = indexOfConfiguration.value(configuration, -1);
            if (index < 0) {
                index = configurations.size();
                configurations.append(configuration);
                indexOfConfiguration.insert(configuration, index);
            }
            known = configurationOfPart.insert(part, index);
        }
        return *known;
    };
    const auto add = [&](const ProjectFiles &projectFiles, bool isSource) {
        for (const ProjectFile &projectFile : projectFiles) {
            const QList<ProjectPart::ConstPtr> parts = CppModelManager::projectPart(
                projectFile.path);
            const ProjectPart::ConstPtr part = parts.isEmpty() ? ProjectPart::ConstPtr()
                                                               : parts.first();
            files.append({projectFile, part, configurationOf(part), isSource});
        }
    };
    add(sources, true);
    add(headers, false);
    std::stable_sort(files.begin(), files.end(), [](const File &a, const File &b) {
        if (a.isSource != b.isSource)
            return a.isSource;
        return a.configuration < b.configuration;
    });

    bool processingHeaders = false;
    int currentConfiguration = -1;

    // A file that a part lists and that is read with another part's configuration, as when
    // a file of that part includes it, is marked as such, so that the model manager keeps the
    // file's own reading. The reading is also kept per configuration of the file's own parts.
    // When the pass gets to one of them, it is dropped, so that no file of that configuration
    // takes it as is instead of reading the file with its own configuration.
    QHash<int, FilePaths> foreignReadingsFor;
    const auto readsWithForeignConfiguration = [&](const FilePath &filePath) {
        const QList<ProjectPart::ConstPtr> parts = CppModelManager::projectPart(filePath);
        if (parts.isEmpty())
            return false;
        QList<int> ownConfigurations;
        for (const ProjectPart::ConstPtr &part : parts) {
            const int configuration = configurationOf(part);
            if (configuration == currentConfiguration)
                return false;
            ownConfigurations.append(configuration);
        }
        for (const int configuration : std::as_const(ownConfigurations))
            foreignReadingsFor[configuration].append(filePath);
        return true;
    };
    QScopedPointer<Internal::CppSourceProcessor> sourceProcessor(
        CppModelManager::createSourceProcessor(readsWithForeignConfiguration));
    sourceProcessor->setHeaderPaths(params.headerPaths);
    WorkingCopy workingCopy = params.workingCopy;
    sourceProcessor->setWorkingCopy(workingCopy);

    for (const FilePath &file : std::as_const(params.sourceFiles))
        sourceProcessor->removeFromCache(file);

    // Documents that document() read were never announced, so read them again to get them
    // into the index.
    const QSet<FilePath> unannounced = CppModelManager::unannouncedDocuments();
    for (const FilePath &file : unannounced)
        sourceProcessor->removeFromCache(file);

    sourceProcessor->setTodo(params.sourceFiles);

    const ProjectExplorer::HeaderPaths fallbackHeaderPaths = CppModelManager::headerPaths();
    const CPlusPlus::LanguageFeatures defaultFeatures =
        CPlusPlus::LanguageFeatures::defaultFeatures();
    const CPlusPlus::LanguageFeatures cFeatures = CPlusPlus::LanguageFeatures::cFeatures();

    qCDebug(indexerLog) << "About to index" << files.size() << "files.";
    for (int i = 0; i < files.size(); ++i) {
        if (promise.isCanceled())
            break;

        const File &file = files.at(i);
        const FilePath &filePath = file.projectFile.path;
        const CPlusPlus::LanguageFeatures languageFeatures = !file.part
            ? file.projectFile.isC() ? cFeatures : defaultFeatures
            : file.part->languageFeatures;
        sourceProcessor->setLanguageFeatures(languageFeatures);

        if (file.configuration != currentConfiguration) {
            currentConfiguration = file.configuration;
            workingCopy.insert(conf, configurations.at(currentConfiguration));
            sourceProcessor->setWorkingCopy(workingCopy);
            CPlusPlus::Snapshot global = globalConfiguration;
            if (const CPlusPlus::Document::Ptr read
                = configurationsRead.value(currentConfiguration)) {
                global.insert(read);
            }
            sourceProcessor->setGlobalSnapshot(global);
            // The snapshot may hold another part's configuration, which would be taken as is.
            sourceProcessor->removeFromCache(conf);
            for (const FilePath &foreignReading : foreignReadingsFor.take(currentConfiguration))
                sourceProcessor->removeFromCache(foreignReading);
            // The headers share an environment while their configuration stays the same.
            if (processingHeaders)
                sourceProcessor->resetEnvironment();
            processingHeaders = false;
        }

        if (file.isSource || !processingHeaders) {
            sourceProcessor->run(conf);
            processingHeaders = !file.isSource;
            if (!configurationsRead.contains(currentConfiguration)) {
                configurationsRead.insert(currentConfiguration,
                                          sourceProcessor->snapshot().document(conf));
            }
        }

        qCDebug(indexerLog) << "  Indexing" << i + 1 << "of" << files.size() << ":" << filePath;
        ProjectExplorer::HeaderPaths headerPaths = !file.part ? fallbackHeaderPaths
                                                              : file.part->headerPaths;
        sourceProcessor->setHeaderPaths(headerPaths);
        sourceProcessor->run(filePath);

        promise.setProgressValue(files.size() - sourceProcessor->todo().size());

        if (file.isSource)
            sourceProcessor->resetEnvironment();
    }
    qCDebug(indexerLog) << "Indexing finished.";
}

static void parse(QPromise<QSet<FilePath>> &promise,
                  const std::function<QSet<FilePath>()> &sourceFiles,
                  const ProjectExplorer::HeaderPaths &headerPaths,
                  const WorkingCopy &workingCopy)
{
    ParseParams params{headerPaths, workingCopy, sourceFiles()};
    promise.addResult(params.sourceFiles);
    promise.setProgressRange(0, params.sourceFiles.size());

    if (isFindErrorsIndexingActive())
        indexFindErrors(promise, params);
    else
        index(promise, params);

    promise.setProgressValue(params.sourceFiles.size());
}

void searchForSymbols(QPromise<SearchResultItem> &promise,
                      const CPlusPlus::Snapshot &snapshot,
                      const SearchParameters &parameters,
                      const QSet<Utils::FilePath> &filePaths)
{
    promise.setProgressRange(0, snapshot.size());
    promise.setProgressValue(0);
    int progress = 0;

    SearchSymbols symbolSearch;
    symbolSearch.setSymbolsToSearchFor(parameters.types);

    QString findString = (parameters.flags & FindRegularExpression
                              ? parameters.text : QRegularExpression::escape(parameters.text));
    if (parameters.flags & FindWholeWords)
        findString = QString::fromLatin1("\\b%1\\b").arg(findString);
    QRegularExpression matcher(findString, (parameters.flags & FindCaseSensitively
                                                ? QRegularExpression::NoPatternOption
                                                : QRegularExpression::CaseInsensitiveOption));
    matcher.optimize();

    const auto search = [&matcher, &promise](const IndexItem::Ptr &entries) {
        SearchResultItems resultItems;
        auto filter = [&](const IndexItem::Ptr &info) -> IndexItem::VisitorResult {
            if (matcher.match(info->symbolName()).hasMatch()) {
                QString text = info->symbolName();
                QString scope = info->symbolScope();
                if (info->type() == IndexItem::Function) {
                    QString name;
                    info->unqualifiedNameAndScope(info->symbolName(), &name, &scope);
                    text = name + info->symbolType();
                } else if (info->type() == IndexItem::Declaration){
                    text = info->representDeclaration();
                }

                SearchResultItem item;
                item.setPath(scope.split(QLatin1String("::"), Qt::SkipEmptyParts));
                item.setLineText(text);
                item.setIcon(info->icon());
                item.setUserData(QVariant::fromValue(info));
                resultItems << item;
            }

            return IndexItem::Recurse;
        };
        entries->visitAllChildren(filter);
        for (const SearchResultItem &item : std::as_const(resultItems))
            promise.addResult(item);
    };

    for (const CPlusPlus::Document::Ptr &doc : snapshot) {
        promise.suspendIfRequested();
        if (promise.isCanceled())
            break;
        if (filePaths.isEmpty() || filePaths.contains(doc->filePath()))
            search(symbolSearch(doc));
        promise.setProgressValue(++progress);
    }
    promise.suspendIfRequested();
}

bool isFindErrorsIndexingActive()
{
    return Utils::qtcEnvironmentVariable("QTC_FIND_ERRORS_INDEXING") == "1";
}

QFuture<QSet<FilePath>> refreshSourceFiles(const std::function<QSet<FilePath>()> &sourceFiles)
{
    return Utils::asyncRun(
        CppModelManager::sharedThreadPool(),
        parse,
        sourceFiles,
        CppModelManager::headerPaths(),
        CppModelManager::workingCopy());
}

} // namespace CppEditor::Internal
