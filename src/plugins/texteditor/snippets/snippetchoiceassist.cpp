// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "snippetchoiceassist.h"

#include "../codeassist/assistinterface.h"
#include "../codeassist/assistproposalitem.h"
#include "../codeassist/genericproposal.h"
#include "../codeassist/genericproposalmodel.h"
#include "../codeassist/iassistprocessor.h"

namespace TextEditor::Internal {

class SnippetChoiceProposalItem final : public AssistProposalItem
{
public:
    SnippetChoiceProposalItem(const QString &choice,
                              const SnippetChoiceAssistProvider::ApplyFunction &apply)
        : m_apply(apply)
    {
        setText(choice);
    }

    void apply(TextEditorWidget *, int) const final { m_apply(text()); }

private:
    SnippetChoiceAssistProvider::ApplyFunction m_apply;
};

class SnippetChoiceProposalModel final : public GenericProposalModel
{
public:
    // The placeholder text is selected, expanding a prefix would append to it.
    bool supportsPrefixExpansion() const final { return false; }
};

class SnippetChoiceAssistProcessor final : public IAssistProcessor
{
public:
    SnippetChoiceAssistProcessor(const QStringList &choices,
                                 const SnippetChoiceAssistProvider::ApplyFunction &apply)
        : m_choices(choices)
        , m_apply(apply)
    {}

    IAssistProposal *perform() final
    {
        QList<AssistProposalItemInterface *> items;
        items.reserve(m_choices.size());
        for (int i = 0; i < m_choices.size(); ++i) {
            auto item = new SnippetChoiceProposalItem(m_choices.at(i), m_apply);
            item->setOrder(m_choices.size() - i);
            items.append(item);
        }
        GenericProposalModelPtr model(new SnippetChoiceProposalModel);
        model->loadContent(items);
        return new GenericProposal(interface()->position(), model);
    }

private:
    const QStringList m_choices;
    const SnippetChoiceAssistProvider::ApplyFunction m_apply;
};

SnippetChoiceAssistProvider::SnippetChoiceAssistProvider(const ApplyFunction &apply)
    : m_apply(apply)
{}

void SnippetChoiceAssistProvider::setChoices(const QStringList &choices)
{
    m_choices = choices;
}

IAssistProcessor *SnippetChoiceAssistProvider::createProcessor(const AssistInterface *) const
{
    return new SnippetChoiceAssistProcessor(m_choices, m_apply);
}

} // TextEditor::Internal
