// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "searchresultitem.h"

namespace Utils {

SearchResultColor::SearchResultColor(const QColor &textBg, const QColor &textFg,
                                     const QColor &highlightBg, const QColor &highlightFg,
                                     const QColor &functionBg, const QColor &functionFg)
    : textBackground(textBg)
    , textForeground(textFg)
    , highlightBackground(highlightBg)
    , highlightForeground(highlightFg)
    , containingFunctionBackground(functionBg)
    , containingFunctionForeground(functionFg)
{
    if (!highlightBackground.isValid())
        highlightBackground = textBackground;
    if (!highlightForeground.isValid())
        highlightForeground = textForeground;
    if (!containingFunctionBackground.isValid())
        containingFunctionBackground = textBackground;
    if (!containingFunctionForeground.isValid())
        containingFunctionForeground = textForeground;
}

void SearchResultItem::setMainRange(int line, int column, int length)
{
    m_mainRange = {{line, column}, {line, column + length}};
}

QTCREATOR_UTILS_EXPORT size_t qHash(SearchResultColor::Style style, size_t seed)
{
    return qHashMulti(seed, int(style));
}

bool SearchResultItem::operator==(const SearchResultItem &other) const
{
    return m_path == other.m_path && m_lineText == other.m_lineText
        && m_userData == other.m_userData && m_mainRange == other.m_mainRange
        && m_useTextEditorFont == other.m_useTextEditorFont
        && m_selectForReplacement == other.m_selectForReplacement && m_style == other.m_style
        && m_containingFunctionName == other.m_containingFunctionName
        && m_bytes == other.m_bytes;
}

} // namespace Utils
