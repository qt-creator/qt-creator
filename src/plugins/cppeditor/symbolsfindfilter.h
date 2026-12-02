// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "cppindexingsupport.h"

#include <coreplugin/find/ifindfilter.h>
#include <coreplugin/find/searchresultwindow.h>

#include <QtTaskTree/QParallelTaskTreeRunner>

#include <QCheckBox>
#include <QPointer>
#include <QRadioButton>
#include <QWidget>

namespace Core { class SearchResult; }
namespace Utils { class SearchResultItem; }

namespace CppEditor::Internal {

class SymbolsFindFilter : public Core::IFindFilter
{
    Q_OBJECT

public:
    SymbolsFindFilter();

    QString id() const override;
    QString displayName() const override;
    bool isEnabled() const override;

    void findAll(const QString &txt, Utils::FindFlags findFlags) override;

    QWidget *createConfigWidget() override;
    Utils::Store save() const override;
    void restore(const Utils::Store &s) override;

    void setSymbolsToSearch(const SymbolTypes &types) { m_symbolsToSearch = types; }
    SymbolTypes symbolsToSearch() const { return m_symbolsToSearch; }

    void setSearchScope(SearchScope scope) { m_scope = scope; }
    SearchScope searchScope() const { return m_scope; }

    // deprecated
    QByteArray settingsKey() const override;

signals:
    void symbolsToSearchChanged();

private:
    void openEditor(const Utils::SearchResultItem &item);

    void onTaskStarted(Utils::Id type);
    void onAllTasksFinished(Utils::Id type);

    QString label() const;
    QString toolTip(Utils::FindFlags findFlags) const;
    void startSearch(Core::SearchResult *search, const SearchParameters &parameters);

    bool m_enabled;
    QPointer<Core::SearchResult> m_currentSearch;
    SymbolTypes m_symbolsToSearch;
    SearchScope m_scope;
    QtTaskTree::QParallelTaskTreeRunner m_taskTreeRunner;
};

class SymbolsFindFilterConfigWidget : public QWidget
{
    Q_OBJECT

public:
    explicit SymbolsFindFilterConfigWidget(SymbolsFindFilter *filter);

private:
    void setState() const;
    void getState();

    SymbolsFindFilter *m_filter;

    QCheckBox *m_typeClasses;
    QCheckBox *m_typeMethods;
    QCheckBox *m_typeEnums;
    QCheckBox *m_typeDeclarations;
    QCheckBox *m_typeAliases;

    QRadioButton *m_searchGlobal;
    QRadioButton *m_searchProjectsOnly;
    QButtonGroup *m_searchGroup;
};

} // CppEditor::Internal
