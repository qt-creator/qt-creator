// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/filesearch.h>

#include <QFuture>

#include <functional>

namespace CPlusPlus { class Snapshot; }
namespace Utils { class SearchResultItem; }

namespace CppEditor::Internal {

enum class SymbolType {
    Classes      = 0x1,
    Functions    = 0x2,
    Enums        = 0x4,
    Declarations = 0x8,
    TypeAliases  = 0x10,
    AllTypes     = Classes | Functions | Enums | Declarations | TypeAliases
};
Q_DECLARE_FLAGS(SymbolTypes, SymbolType)
Q_DECLARE_OPERATORS_FOR_FLAGS(SymbolTypes)

enum SearchScope {
    SearchProjectsOnly,
    SearchGlobal
};

struct SearchParameters
{
    QString text;
    Utils::FindFlags flags;
    SymbolTypes types;
    SearchScope scope;
};

void searchForSymbols(
    QPromise<Utils::SearchResultItem> &promise,
    const CPlusPlus::Snapshot &snapshot,
    const SearchParameters &parameters,
    const QSet<Utils::FilePath> &filePaths);

bool isFindErrorsIndexingActive();

// The result is the set of files the pass reads, known once it has started.
QFuture<QSet<Utils::FilePath>> refreshSourceFiles(
    const std::function<QSet<Utils::FilePath>()> &sourceFiles);

} // namespace CppEditor::Internal

Q_DECLARE_METATYPE(CppEditor::Internal::SearchScope)
Q_DECLARE_METATYPE(CppEditor::Internal::SearchParameters)
Q_DECLARE_METATYPE(CppEditor::Internal::SymbolTypes)
