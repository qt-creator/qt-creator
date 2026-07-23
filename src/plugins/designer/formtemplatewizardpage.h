// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <projectexplorer/jsonwizard/jsonwizardpagefactory.h>

#include <utils/wizard.h>

QT_BEGIN_NAMESPACE
class QListWidget;
QT_END_NAMESPACE

namespace Designer::Internal {

class FormPageFactory : public ProjectExplorer::JsonWizardPageFactory
{
public:
    FormPageFactory();

    Utils::WizardPage *create(ProjectExplorer::JsonWizard *wizard, Utils::Id typeId, const QVariant &data) override;

    Utils::Result<> validateData(Utils::Id typeId, const QVariant &data) override;
};

// A wizard page offering a curated set of Qt Widgets Designer form templates
// shipped with Qt Creator (share/qtcreator/templates/wizards/files/form/forms),
// followed by the user's own templates from Qt Widgets Designer's template paths.
// Sets the FormContents property to the selected template's .ui contents.

class FormTemplateWizardPage : public Utils::WizardPage
{
    Q_OBJECT

public:
    explicit FormTemplateWizardPage(QWidget *parent = nullptr);

    bool isComplete () const override;
    bool validatePage() override;

    QString templateContents() const { return  m_templateContents; }

    static QString stripNamespaces(const QString &className);

signals:
    void templateActivated();

private:
    QString m_templateContents;
    QListWidget *m_templateList = nullptr;
};

} // namespace Designer::Internal
