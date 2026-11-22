// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "diffeditorcontroller.h"

#include "diffeditorconstants.h"
#include "diffeditordocument.h"

#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/progressmanager/taskprogress.h>

#include <utils/qtcassert.h>

using namespace Core;
using namespace QtTaskTree;
using namespace Utils;

namespace DiffEditor {

DiffEditorController::DiffEditorController(IDocument *document)
    : QObject(document)
    , m_document(qobject_cast<Internal::DiffEditorDocument *>(document))
    , m_reloadRecipe{}
{
    QTC_ASSERT(m_document, return);
    m_document->setController(this);
}

FilePath DiffEditorController::workingDirectory() const
{
    return m_document->workingDirectory();
}

void DiffEditorController::setWorkingDirectory(const FilePath &directory)
{
    m_document->setWorkingDirectory(directory);
}

int DiffEditorController::contextLineCount() const
{
    return m_document->contextLineCount();
}

bool DiffEditorController::ignoreWhitespace() const
{
    return m_document->ignoreWhitespace();
}

Utils::Differ::DiffAlgorithm DiffEditorController::diffAlgorithm() const
{
    return m_document->diffAlgorithm();
}

QString DiffEditorController::makePatch(int fileIndex, int chunkIndex,
                                        const ChunkSelection &selection,
                                        PatchOptions options) const
{
    return m_document->makePatch(fileIndex, chunkIndex, selection,
                                 (options & Revert) ? PatchAction::Revert : PatchAction::Apply,
                                 options & AddPrefix);
}

IDocument *DiffEditorController::findOrCreateDocument(const QString &vcsId,
                                                      const QString &displayName)
{
    QString preferredDisplayName = displayName;
    IEditor *editor = EditorManager::openEditorWithContents(Constants::DIFF_EDITOR_ID,
                                                            &preferredDisplayName, {}, vcsId);
    return editor ? editor->document() : nullptr;
}

DiffEditorController *DiffEditorController::controller(IDocument *document)
{
    auto doc = qobject_cast<Internal::DiffEditorDocument *>(document);
    return doc ? doc->controller() : nullptr;
}

DescriptionEditorProvider DiffEditorController::descriptionEditorProvider() const
{
    return {};
}

QAction *DiffEditorController::createToolBarAction(QObject *)
{
    return nullptr;
}

void DiffEditorController::setDiffFiles(const QList<FileData> &diffFileList)
{
    m_document->setDiffFiles(diffFileList);
}

void DiffEditorController::setAnsiEnabled(bool enabled)
{
    m_document->setDescriptionAnsiEnabled(enabled);
}

void DiffEditorController::setDescription(const QString &description)
{
    m_document->setDescription(description);
}

QString DiffEditorController::description() const
{
    return m_document->description();
}

/**
 * @brief Force the lines of context to the given number.
 *
 * The user will not be able to change the context lines anymore. This needs to be set before
 * starting any operation or the flag will be ignored by the UI.
 *
 * @param lines Lines of context to display.
 */
void DiffEditorController::forceContextLineCount(int lines)
{
    m_document->forceContextLineCount(lines);
}

void DiffEditorController::setDiffAlgorithmEnabled(bool enabled)
{
    m_document->setDiffAlgorithmEnabled(enabled);
}

IDocument *DiffEditorController::document() const
{
    return m_document;
}

/**
 * @brief Request the diff data to be re-read.
 */
void DiffEditorController::requestReload()
{
    m_document->beginReload();
    const auto onTaskTreeSetup = [this](QTaskTree &taskTree) {
        auto progress = new TaskProgress(&taskTree);
        progress->setDisplayName(m_displayName);
    };
    const auto onTaskTreeDone = [this](DoneWith result) {
        m_document->endReload(result == DoneWith::Success);
    };
    m_taskTreeRunner.start(m_reloadRecipe, onTaskTreeSetup, onTaskTreeDone);
}

void DiffEditorController::addExtraActions(QMenu *menu, int fileIndex, int chunkIndex,
                                           const ChunkSelection &selection)
{
    Q_UNUSED(menu)
    Q_UNUSED(fileIndex)
    Q_UNUSED(chunkIndex)
    Q_UNUSED(selection)
}

void DiffEditorController::resolveCurrentLine(const QString &relativeFilePath,
                                              int originalLine,
                                              const std::function<void(const QString &, int)> &callback)
{
    Q_UNUSED(relativeFilePath);

    callback(relativeFilePath, originalLine);
}

void DiffEditorController::requestLineAnnotation(
    const QString &relativeFilePath, DiffSide side, int originalLine,
    const AnnotationCallback &callback)
{
    Q_UNUSED(relativeFilePath)
    Q_UNUSED(side)
    Q_UNUSED(originalLine)
    callback({});
}

void DiffEditorController::setStartupFile(const QString &startupFile)
{
    m_document->setStartupFile(startupFile);
}

bool DiffEditorController::chunkExists(int fileIndex, int chunkIndex) const
{
    if (!m_document)
        return false;

    if (fileIndex < 0 || chunkIndex < 0)
        return false;

    if (fileIndex >= m_document->diffFiles().count())
        return false;

    const FileData fileData = m_document->diffFiles().at(fileIndex);
    if (chunkIndex >= fileData.chunks.count())
        return false;

    return true;
}

} // namespace DiffEditor
