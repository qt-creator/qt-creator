// Copyright (C) 2017 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "iossettingspage.h"

#include "iosconfigurations.h"
#include "iosconstants.h"
#include "iostr.h"

#include <coreplugin/dialogs/ioptionspage.h>

#include <projectexplorer/projectexplorerconstants.h>

#include <utils/guiutils.h>
#include <utils/layoutbuilder.h>

#include <QCheckBox>
#include <QLabel>

using namespace std::placeholders;

namespace Ios::Internal {

class IosSettingsWidget final : public Core::IOptionsPageWidget
{
public:
    IosSettingsWidget();
    ~IosSettingsWidget() final;

private:
    void apply() final;

    void saveSettings();

private:
    QCheckBox *m_deviceAskCheckBox;
    QCheckBox *m_showSimulatorsCheckBox;
};

IosSettingsWidget::IosSettingsWidget()
{
    setWindowTitle(Tr::tr("iOS Configuration"));

    m_deviceAskCheckBox = new QCheckBox(Tr::tr("Ask about devices not in developer mode"));
    m_deviceAskCheckBox->setChecked(!IosConfigurations::ignoreAllDevices());

    m_showSimulatorsCheckBox = new QCheckBox(
        Tr::tr("Show simulators in Qt Creator when running applications"));
    m_showSimulatorsCheckBox->setToolTip(
        Tr::tr("Shows the simulator in the iOS Simulator view, or among the debugger views when "
               "debugging, instead of opening Simulator or Device Hub."));
    m_showSimulatorsCheckBox->setChecked(IosConfigurations::showSimulatorsInCreator());

    auto xcodeLabel = new QLabel(
        Tr::tr("Configure available simulator devices in <a href=\"%1\">Xcode</a>.")
            .arg("https://developer.apple.com/documentation/xcode/"
                 "running-your-app-in-simulator-or-on-a-device/"
                 "#Configure-the-list-of-simulated-devices"));
    xcodeLabel->setOpenExternalLinks(true);

    // clang-format off
    using namespace Layouting;
    Column {
        Group {
            title(Tr::tr("Devices")),
            Row { m_deviceAskCheckBox }
        },
        Group {
            title(Tr::tr("Simulator")),
            Column { m_showSimulatorsCheckBox, xcodeLabel }
        },
        st
    }.attachTo(this);
    // clang-format on

    Utils::installMarkSettingsDirtyTriggerRecursively(this);
}

IosSettingsWidget::~IosSettingsWidget() = default;

void IosSettingsWidget::apply()
{
    saveSettings();
    IosConfigurations::updateAutomaticKitList();
}

void IosSettingsWidget::saveSettings()
{
    IosConfigurations::setIgnoreAllDevices(!m_deviceAskCheckBox->isChecked());
    IosConfigurations::setShowSimulatorsInCreator(m_showSimulatorsCheckBox->isChecked());
}

// IosSettingsPage

class IosSettingsPage final : public Core::IOptionsPage
{
public:
    IosSettingsPage()
    {
        setId(Constants::IOS_SETTINGS_ID);
        setDisplayName(Tr::tr("iOS"));
        setCategory(ProjectExplorer::Constants::DEVICE_SETTINGS_CATEGORY);
        setWidgetCreator([] { return new IosSettingsWidget; });
    }
};

void setupIosSettingsPage()
{
    static IosSettingsPage theIosSettingsPage;
}

} // Ios::Internal

