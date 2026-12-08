// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "utils_global.h"

#include "filepath.h"
#include "hostosinfo.h"
#include "textutils.h"

#include <QColor>
#include <QHash>
#include <QIcon>
#include <QStringList>
#include <QVariant>

#include <optional>

namespace Utils {

class QTCREATOR_UTILS_EXPORT SearchResultColor
{
public:
    enum class Style { Default, Alt1, Alt2 };

    SearchResultColor() = default;
    SearchResultColor(const QColor &textBg, const QColor &textFg,
                      const QColor &highlightBg, const QColor &highlightFg,
                      const QColor &functionBg, const QColor &functionFg);

    QColor textBackground;
    QColor textForeground;
    QColor highlightBackground;
    QColor highlightForeground;
    QColor containingFunctionBackground;
    QColor containingFunctionForeground;

private:
    QTCREATOR_UTILS_EXPORT friend size_t qHash(Style style, size_t seed);
};

using SearchResultColors = QHash<SearchResultColor::Style, SearchResultColor>;

class QTCREATOR_UTILS_EXPORT SearchResultItem
{
public:
    // A match in a file that is not text: the bytes it covers, from begin up to end, and the
    // bytes around it, one character for each, starting at contextBegin.
    class Bytes
    {
    public:
        qint64 begin = 0;
        qint64 end = 0;
        qint64 contextBegin = 0;
        QString context;

        friend bool operator==(const Bytes &, const Bytes &) = default;
    };

    QStringList path() const { return m_path; }
    void setPath(const QStringList &path) { m_path = path; }
    void setFilePath(const Utils::FilePath &filePath)
    {
        m_filePath = filePath;
        m_path = {filePath.toUserOutput()};
    }
    std::optional<FilePath> filePath() const { return m_filePath; }

    // For a match spanning several lines this is the text of the lines
    // mainRange().begin.line to mainRange().end.line, joined by '\n'.
    QString lineText() const { return m_lineText; }
    void setLineText(const QString &text) { m_lineText = text; }

    QIcon icon() const { return m_icon; }
    void setIcon(const QIcon &icon) { m_icon = icon; }

    QVariant userData() const { return m_userData; }
    void setUserData(const QVariant &userData) { m_userData = userData; }

    Text::Range mainRange() const { return m_mainRange; }
    void setMainRange(const Text::Range &mainRange) { m_mainRange = mainRange; }
    void setMainRange(int line, int column, int length);

    bool useTextEditorFont() const { return m_useTextEditorFont; }
    void setUseTextEditorFont(bool useTextEditorFont) { m_useTextEditorFont = useTextEditorFont; }

    SearchResultColor::Style style() const { return m_style; }
    void setStyle(SearchResultColor::Style style) { m_style = style; }

    bool selectForReplacement() const { return m_selectForReplacement; }
    void setSelectForReplacement(bool select) { m_selectForReplacement = select; }

    std::optional<QString> containingFunctionName() const { return m_containingFunctionName; }

    void setContainingFunctionName(const std::optional<QString> &containingFunctionName)
    {
        m_containingFunctionName = containingFunctionName;
    }

    std::optional<Bytes> bytes() const { return m_bytes; }
    void setBytes(const std::optional<Bytes> &bytes) { m_bytes = bytes; }

    bool operator==(const SearchResultItem &other) const;

private:
    friend inline size_t qHash(const SearchResultItem &item, size_t seed = 0)
    {
        return qHashMulti(seed, item.mainRange().begin.line, item.mainRange().begin.column);
    }

    std::optional<FilePath> m_filePath;
    QStringList m_path; // hierarchy to the parent item of this item
    QString m_lineText; // text to show for the item itself
    QIcon m_icon; // icon to show in front of the item (by be null icon to hide)
    QVariant m_userData; // user data for identification of the item
    Text::Range m_mainRange;
    bool m_useTextEditorFont = false;
    bool m_selectForReplacement = true;
    SearchResultColor::Style m_style = SearchResultColor::Style::Default;
    std::optional<QString> m_containingFunctionName;
    std::optional<Bytes> m_bytes;
};

using SearchResultItems = QList<SearchResultItem>;

} // namespace Utils

Q_DECLARE_METATYPE(Utils::SearchResultItem)
Q_DECLARE_METATYPE(Utils::SearchResultItems)
