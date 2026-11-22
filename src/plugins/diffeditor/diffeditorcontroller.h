// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "diffeditor_global.h"
#include "diffutils.h"

#include <utils/differ.h>

#include <QtTaskTree/QTaskTree>
#include <QtTaskTree/QSingleTaskTreeRunner>

#include <QObject>

#include <functional>
#include <memory>

QT_BEGIN_NAMESPACE
class QAction;
class QMenu;
class QWidget;
QT_END_NAMESPACE

namespace Core { class IDocument; }
namespace Utils { class FilePath; }
namespace TextEditor {
class TextDocument;
class TextMark;
}

namespace DiffEditor {

namespace Internal {
class DiffEditorDocument;
class DiffEditorWidgetController;
}

class ChunkSelection;

using LineAnnotation = std::function<std::unique_ptr<TextEditor::TextMark>(
    TextEditor::TextDocument *, int)>;
using AnnotationCallback = std::function<void(const LineAnnotation &)>;

struct DescriptionEditorProvider
{
    std::function<QWidget *(QWidget *parent)> create;
    std::function<void(QWidget *editor, const QString &text, bool ansiEnabled)> setText;

    bool isValid() const { return create && setText; }
};

class DIFFEDITOR_EXPORT DiffEditorController : public QObject
{
public:
    explicit DiffEditorController(Core::IDocument *document);

    void requestReload();

    Utils::FilePath workingDirectory() const;
    void setWorkingDirectory(const Utils::FilePath &directory);

    enum PatchOption {
        NoOption = 0,
        Revert = 1,
        AddPrefix = 2
    };
    Q_DECLARE_FLAGS(PatchOptions, PatchOption)

    static Core::IDocument *findOrCreateDocument(const QString &vcsId, const QString &displayName);
    static DiffEditorController *controller(Core::IDocument *document);

    // Provides an optional replacement for the change description editor.
    // The default provider is used when no controller-specific provider is set.
    virtual DescriptionEditorProvider descriptionEditorProvider() const;
    virtual QAction *createToolBarAction(QObject *parent);

protected:
    bool isReloading() const { return m_taskTreeRunner.isRunning(); }
    int contextLineCount() const;
    bool ignoreWhitespace() const;
    Utils::Differ::DiffAlgorithm diffAlgorithm() const;
    bool chunkExists(int fileIndex, int chunkIndex) const;
    Core::IDocument *document() const;
    QString makePatch(int fileIndex, int chunkIndex, const ChunkSelection &selection,
                      PatchOptions options) const;

    // Core functions:
    void setReloadRecipe(const QtTaskTree::Group &recipe) { m_reloadRecipe = recipe; }
    void setDiffFiles(const QList<FileData> &diffFileList);
    // Optional:
    void setDisplayName(const QString &name) { m_displayName = name; }
    void setAnsiEnabled(bool enabled);
    void setDescription(const QString &description);
    QString description() const;
    void setStartupFile(const QString &startupFile);
    void forceContextLineCount(int lines);
    void setDiffAlgorithmEnabled(bool enabled);

private:
    friend class Internal::DiffEditorWidgetController;
    virtual void addExtraActions(QMenu *menu, int fileIndex, int chunkIndex,
                                 const ChunkSelection &selection);
    virtual void resolveCurrentLine(const QString &relativeFilePath,
                                    int originalLine,
                                    const std::function<void(const QString &, int)> &callback);
    virtual void requestLineAnnotation(const QString &relativeFilePath, DiffSide side,
                                       int originalLine,
                                       const AnnotationCallback &callback);

    Internal::DiffEditorDocument *const m_document;
    QString m_displayName;
    QtTaskTree::QSingleTaskTreeRunner m_taskTreeRunner;
    QtTaskTree::Group m_reloadRecipe;
};

Q_DECLARE_OPERATORS_FOR_FLAGS(DiffEditorController::PatchOptions)

} // namespace DiffEditor
