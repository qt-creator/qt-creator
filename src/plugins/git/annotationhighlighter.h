// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <vcsbase/baseannotationhighlighter.h>

#include <KSyntaxHighlighting/AbstractHighlighter>

#include <QColor>
#include <QHash>
#include <QList>
#include <QtGlobal>

namespace Utils { class FilePath; }

namespace Git::Internal {

class GitAnnotationHighlighter final : public VcsBase::BaseAnnotationHighlighter,
                                       private KSyntaxHighlighting::AbstractHighlighter
{
    Q_OBJECT
    Q_INTERFACES(KSyntaxHighlighting::AbstractHighlighter)
public:
    GitAnnotationHighlighter(const VcsBase::Annotation &annotation,
                             const Utils::FilePath &source, const QList<int> &sourceColumns,
                             const QList<qint64> &dates);

    void setBlameInfo(const QList<int> &sourceColumns, const QList<qint64> &dates);

private:
    QString changeNumber(const QString &block) const override;
    void setFontSettings(const TextEditor::FontSettingsData &fontSettings) override;
    void highlightBlock(const QString &text) override;
    void applyFormat(int offset, int length, const KSyntaxHighlighting::Format &format) override;
    QColor colorForDate(qint64 date) const;

    QHash<qint64, QColor> m_ageColors;
    double m_backgroundLuminance = 0.05;

    QList<int> m_sourceColumns;
    QList<qint64> m_dates;
    qint64 m_oldestDate = -1;
    qint64 m_newestDate = -1;
    int m_sourceColumn = 0;
};

} // namespace Git::Internal
