// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "../codeassist/iassistprovider.h"

#include <QStringList>

#include <functional>

namespace TextEditor::Internal {

class SnippetChoiceAssistProvider final : public IAssistProvider
{
public:
    using ApplyFunction = std::function<void(const QString &choice)>;

    explicit SnippetChoiceAssistProvider(const ApplyFunction &apply);

    void setChoices(const QStringList &choices);

    IAssistProcessor *createProcessor(const AssistInterface *) const final;

private:
    ApplyFunction m_apply;
    QStringList m_choices;
};

} // TextEditor::Internal
