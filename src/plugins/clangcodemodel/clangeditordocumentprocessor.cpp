// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "clangeditordocumentprocessor.h"

#include "clangdclient.h"
#include "clangmodelmanagersupport.h"

#include <cppeditor/cppmodelmanager.h>

#include <languageclient/languageclientmanager.h>

#include <projectexplorer/projectmanager.h>

#include <texteditor/textdocument.h>

namespace ClangCodeModel::Internal {

bool ClangEditorDocumentProcessor::isSemanticHighlightingEnabled() const
{
    return !ClangModelManagerSupport::clientForFile(filePath());
}

ClangEditorDocumentProcessor *ClangEditorDocumentProcessor::get(const Utils::FilePath &filePath)
{
    return qobject_cast<ClangEditorDocumentProcessor*>(
                CppEditor::CppModelManager::cppEditorDocumentProcessor(filePath));
}

void ClangEditorDocumentProcessor::forceUpdate(TextEditor::TextDocument *doc)
{
    if (const auto client = qobject_cast<ClangdClient *>(
            LanguageClient::LanguageClientManager::clientForDocument(doc))) {
        const ClangdSettings::Data settings = clangdSettingsForProject(
                ProjectExplorer::ProjectManager::projectForFile(doc->filePath()));
        if (settings.updateDependentSources)
            client->documentContentsChanged(doc, 0, 0, 0);
    }
}

} // namespace ClangCodeModel::Internal
