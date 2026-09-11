// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0
#pragma once

#include <QtGlobal>

namespace TextEditor { class TextDocument; }

namespace LanguageClient {
class Client;

namespace Internal {

class InlayHintSupportImpl;

class InlayHintSupport
{
    Q_DISABLE_COPY_MOVE(InlayHintSupport)

public:
    InlayHintSupport(Client *client);
    ~InlayHintSupport();

    void requestInlayHints(TextEditor::TextDocument *doc);
    void deactivate(TextEditor::TextDocument *doc);
    void refresh();

private:
    InlayHintSupportImpl * const d;
};

} // namespace Internal
} // namespace LanguageClient
