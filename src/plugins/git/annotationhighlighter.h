// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <vcsbase/baseannotationhighlighter.h>

#include <KSyntaxHighlighting/AbstractHighlighter>

namespace Utils { class FilePath; }

namespace Git::Internal {

class GitAnnotationHighlighter final : public VcsBase::BaseAnnotationHighlighter,
                                       private KSyntaxHighlighting::AbstractHighlighter
{
    Q_OBJECT
public:
    GitAnnotationHighlighter(const VcsBase::Annotation &annotation,
                             const Utils::FilePath &source, const QList<int> &sourceColumns);

    void setSourceColumns(const QList<int> &columns);

private:
    QString changeNumber(const QString &block) const override;
    void highlightBlock(const QString &text) override;
    void applyFormat(int offset, int length, const KSyntaxHighlighting::Format &format) override;

    QList<int> m_sourceColumns;
    int m_sourceColumn = 0;
};

} // namespace Git::Internal
