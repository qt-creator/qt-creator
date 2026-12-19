// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "acpfilesystemhandler.h"
#include "acpclientobject.h"

#include <coreplugin/documentmanager.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/textdocument.h>

#include <texteditor/formattexteditor.h>
#include <texteditor/textdocument.h>

#include <utils/filepath.h>
#include <utils/result.h>
#include <utils/textfileformat.h>

#include <QLoggingCategory>
#include <QTextDocument>

static Q_LOGGING_CATEGORY(logFs, "qtc.acpclient.filesystem", QtWarningMsg);

using namespace Acp;
using namespace Utils;

namespace AcpClient::Internal {

// Whether the editor's text holds the content as sent.
static bool editorTextHolds(const QString &content)
{
    QTextDocument probe;
    probe.setPlainText(content);
    return TextEditor::TextDocument::convertToPlainText(probe.toRawText()) == content;
}

// Decided before the document is touched where possible: an undo brings back the text, not the
// marks on the lines the content removed.
static bool canTakeContent(TextEditor::TextDocument *document, const QString &content)
{
    const TextEncoding encoding = document->encoding();
    if (encoding.decode(encoding.encode(content)) != content)
        return false;
    if (!editorTextHolds(content))
        return false;
    const QString text = document->plainText();
    if (text.contains(QChar::Nbsp)) // the update compares texts that read it as a space
        return false;
    if (document->contents() != text.toUtf8()) // a model of its own, as a form in Qt Designer
        return false;
    return document->filePath().isWritableFile();
}

// One undo step that changes only the parts that differ, saved without the editor's clean-up.
// A document whose save would not be the content is left as it is, and the caller writes the file.
static bool writeIntoOpenDocument(TextEditor::TextDocument *document, const QString &content)
{
    const QString wanted = QString(content).replace("\r\n", "\n");
    if (!canTakeContent(document, wanted))
        return false;

    QTextDocument *text = document->document();
    const int undoStepsBefore = text->availableUndoSteps();
    TextEditor::updateDocumentText(text, wanted);
    if (document->contents() == wanted.toUtf8()
        && Core::DocumentManager::saveDocument(document, {}, Core::IDocument::SaveOption::PreserveContent)) {
        return true;
    }
    if (text->availableUndoSteps() > undoStepsBefore)
        text->undo();
    return false;
}

AcpFilesystemHandler::AcpFilesystemHandler(AcpClientObject *client, QObject *parent)
    : QObject(parent)
    , m_client(client)
{
    connect(client, &AcpClientObject::readTextFileRequested,
            this, &AcpFilesystemHandler::handleReadTextFile);
    connect(client, &AcpClientObject::writeTextFileRequested,
            this, &AcpFilesystemHandler::handleWriteTextFile);
}

void AcpFilesystemHandler::handleReadTextFile(const QJsonValue &id, const ReadTextFileRequest &request)
{
    const FilePath filePath = FilePath::fromUserInput(request.path());
    qCDebug(logFs) << "Reading file:" << filePath;

    QString text;
    if (auto *doc = qobject_cast<Core::BaseTextDocument *>(Core::DocumentModel::documentForFilePath(filePath))) {
        text = doc->plainText();
    } else {
        TextFileFormat::ReadResult result
            = TextFileFormat().readFile(filePath, TextEncoding::encodingForLocale());
        if (result.code != TextFileFormat::ReadSuccess) {
            m_client->sendErrorResponse(
                id,
                ErrorCode::Internal_error,
                QStringLiteral("Cannot read file: %1. %2")
                    .arg(filePath.toUserOutput())
                    .arg(result.error));
            return;
        }

        text = result.content;
    }

    // Apply line offset and limit if specified
    const auto startLine = request.line();
    const auto lineLimit = request.limit();

    if (startLine || lineLimit) {
        const QStringList lines = text.split('\n');
        const int start = startLine.value_or(0);
        const int count = lineLimit.value_or(lines.size() - start);
        const QStringList subset = lines.mid(start, count);
        text = subset.join('\n');
    }

    ReadTextFileResponse response;
    response.content(text);
    m_client->sendResponse(id, Acp::toJson(response));
}

void AcpFilesystemHandler::handleWriteTextFile(const QJsonValue &id, const WriteTextFileRequest &request)
{
    const FilePath filePath = FilePath::fromUserInput(request.path());
    qCDebug(logFs) << "Writing file:" << filePath;

    if (auto document = TextEditor::TextDocument::textDocumentForFilePath(filePath)) {
        if (writeIntoOpenDocument(document, request.content())) {
            m_client->sendResponse(id, Acp::toJson(WriteTextFileResponse()));
            return;
        }
    }

    // try to detect file encoding by reading the file contents first, if it exists
    TextFileFormat format;
    if (const Result<QByteArray> contents = filePath.fileContents(); contents)
        format.detectFromData(*contents);
    if (!format.encoding().isValid())
        format.setEncoding(TextEncoding::encodingForLocale());

    if (format.writeFile(filePath, request.content())) {
        WriteTextFileResponse response;
        m_client->sendResponse(id, Acp::toJson(response));
        return;
    }
    m_client->sendErrorResponse(id, ErrorCode::Internal_error,
                                QStringLiteral("Cannot write file: %1").arg(filePath.toUserOutput()));
    return;

}

} // namespace AcpClient::Internal
