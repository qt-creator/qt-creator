// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "designertr.h"
#include "formtemplatewizardpage.h"
#include "settingsmanager.h"

#include <coreplugin/icore.h>

#include <projectexplorer/jsonwizard/jsonwizard.h>

#include <utils/filepath.h>
#include <utils/fileutils.h>
#include <utils/qtcassert.h>
#include <utils/wizard.h>

#include <QCoreApplication>
#include <QListWidget>
#include <QMessageBox>
#include <QVBoxLayout>

using namespace Utils;

namespace Designer::Internal {

FormPageFactory::FormPageFactory()
{
    setTypeIdsSuffix("Form");
}

Utils::WizardPage *FormPageFactory::create(ProjectExplorer::JsonWizard *wizard, Utils::Id typeId,
                                           const QVariant &data)
{
    Q_UNUSED(wizard)
    Q_UNUSED(data)

    QTC_ASSERT(canCreate(typeId), return nullptr);

    return new FormTemplateWizardPage;
}

Result<> FormPageFactory::validateData(Id typeId, const QVariant &data)
{
    QTC_ASSERT(canCreate(typeId), return ResultError(ResultAssert));

    if (!data.isNull() && (data.typeId() != QMetaType::QVariantMap || !data.toMap().isEmpty())) {
        return ResultError(
            Tr::tr("\"data\" for a \"Form\" page needs to be unset or an empty object."));
    }

    return ResultOk;
}

// ----------------- FormTemplateWizardPage

static FilePath formTemplatesPath()
{
    return Core::ICore::resourcePath("templates/wizards/files/form/forms");
}

// The template paths set in Qt Widgets Designer's settings page, with the
// defaults Qt Designer uses when none are set.
static FilePaths userFormTemplatePaths()
{
    const QStringList defaultPaths = {
        FileUtils::homePath().pathAppended(".designer/templates").toFSPathString(),
        QCoreApplication::applicationDirPath() + "/templates"};
    return FilePaths::fromStrings(
        SettingsManager().value("FormTemplatePaths", defaultPaths).toStringList());
}

FormTemplateWizardPage::FormTemplateWizardPage(QWidget *parent) :
    Utils::WizardPage(parent),
    m_templateList(new QListWidget(this))
{
    setTitle(Tr::tr("Choose a Form Template"));

    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_templateList);

    // The curated templates and their display order. Keep the file names in
    // Qt Creator's lower-case template convention and the labels here.
    const struct { const char *fileName; QString label; } templates[] = {
        {"widget.ui", Tr::tr("Widget")},
        {"dialog_without_buttons.ui", Tr::tr("Dialog without Buttons")},
        {"dialog_with_buttons_bottom.ui", Tr::tr("Dialog with Buttons Bottom")},
        {"dialog_with_buttons_right.ui", Tr::tr("Dialog with Buttons Right")},
        {"main_window.ui", Tr::tr("Main Window")},
    };
    const FilePath dir = formTemplatesPath();
    for (const auto &tmpl : templates) {
        const FilePath file = dir.pathAppended(QLatin1String(tmpl.fileName));
        if (!file.exists())
            continue;
        auto item = new QListWidgetItem(tmpl.label, m_templateList);
        item->setData(Qt::UserRole, file.toFSPathString());
    }
    for (const FilePath &userDir : userFormTemplatePaths()) {
        const FilePaths files = userDir.dirEntries(FileFilter({"*.ui"}, DirFilterFlag::Files),
                                                   DirSortFlag::Name);
        for (const FilePath &file : files) {
            auto item = new QListWidgetItem(file.completeBaseName().replace('_', ' '),
                                            m_templateList);
            item->setData(Qt::UserRole, file.toFSPathString());
            item->setToolTip(file.toUserOutput());
        }
    }
    if (m_templateList->count() > 0)
        m_templateList->setCurrentRow(0);

    connect(m_templateList, &QListWidget::currentRowChanged,
            this, [this] { emit completeChanged(); });
    connect(m_templateList, &QListWidget::itemDoubleClicked,
            this, [this] { emit templateActivated(); });

    setProperty(Utils::SHORT_TITLE_PROPERTY, Tr::tr("Form Template"));
}

bool FormTemplateWizardPage::isComplete() const
{
    return m_templateList->currentItem() != nullptr;
}

bool FormTemplateWizardPage::validatePage()
{
    QListWidgetItem *item = m_templateList->currentItem();
    QTC_ASSERT(item, return false);

    const FilePath tmpl = FilePath::fromString(item->data(Qt::UserRole).toString());
    const Result<QByteArray> contents = tmpl.fileContents();
    if (!contents) {
        QMessageBox::critical(this, Tr::tr("%1 - Error").arg(title()),
                              Tr::tr("Cannot read \"%1\": %2")
                                  .arg(tmpl.toUserOutput(), contents.error()));
        return false;
    }
    m_templateContents = QString::fromUtf8(*contents);
    wizard()->setProperty("FormContents", m_templateContents);
    return true;
}

QString FormTemplateWizardPage::stripNamespaces(const QString &className)
{
    QString rc = className;
    const int namespaceIndex = rc.lastIndexOf("::");
    if (namespaceIndex != -1)
        rc.remove(0, namespaceIndex + 2);
    return rc;
}

} // namespace Designer::Internal
