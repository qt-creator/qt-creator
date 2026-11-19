// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <coreplugin/editormanager/ieditorfactory.h>

#include <utils/filepath.h>
#include <utils/infobar.h>
#include <utils/result.h>

#include <QHash>
#include <QDialog>
#include <QKeySequence>
#include <QSet>
#include <QStringList>

#include <functional>
#include <optional>

QT_BEGIN_NAMESPACE
class QDialogButtonBox;
class QInputDialog;
class QJsonArray;
class QListWidget;
QT_END_NAMESPACE

namespace Alien::Internal {

enum class MessageLevel;
class VscodeKeybinding;
class VscodeManifest;

// No answer yet means the folder is still being searched.
using WorkspaceContainsCache = QHash<std::pair<Utils::FilePath, QString>, std::optional<bool>>;

QKeySequence keySequenceOf(const VscodeKeybinding &binding);
// Whether a file under the folder matches the glob. Asks canceled() on every
// file it passes, so a walk through a large tree can be stopped.
bool folderContains(const Utils::FilePath &folder, const QString &pattern,
                    const std::function<bool()> &canceled = {});

bool activationEventFired(const VscodeManifest &manifest,
                          const QStringList &openLanguageIds,
                          const Utils::FilePaths &workspaceFolders,
                          const QSet<QString> &commandRequested,
                          const QSet<QString> &kindRequested,
                          WorkspaceContainsCache *workspaceContains = nullptr);
bool startsWithoutFolder(const VscodeManifest &manifest);
QStringList customEditorMimeTypes(const QJsonArray &selector);

class CustomEditorFactory final : public Core::IEditorFactory
{
public:
    CustomEditorFactory(const QString &viewType,
                        const std::function<void(const Utils::FilePath &)> &open);

    void update(const QString &displayName, const QStringList &mimeTypes);
};

Utils::Result<QString> installFolderName(const VscodeManifest &manifest);
void reportCommandNotRun(const QString &id, const QString &reason);
QListWidget *createMultiPickList(const QStringList &items, const QList<int> &picked);
QList<int> pickedRows(const QListWidget *list);
void setPickItems(QListWidget *list, const QStringList &items);
void filterPickList(QListWidget *list, const QString &text);

// Quitting accepts every dialog that is up, which is no answer. The user's
// Ok finishes a dialog that answers an extension with this result instead.
constexpr int answeredResult = QDialog::Accepted + 1;
void answerWithOk(QDialog *dialog, QDialogButtonBox *box);
void showInputValidation(QInputDialog *dialog, const QString &message, MessageLevel level,
                         bool blocking);
Utils::InfoBarEntry messageEntry(Utils::Id id, MessageLevel level, const QString &message,
                                 const QStringList &items,
                                 const std::function<void(int)> &answer);

} // namespace Alien::Internal
