// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "serialdisconnectstep.h"

#include "serialterminalconstants.h"
#include "serialterminaltr.h"

#include <projectexplorer/buildstep.h>
#include <projectexplorer/projectexplorerconstants.h>

#include <QtTaskTree/QTaskTree>

using namespace ProjectExplorer;
using namespace QtTaskTree;

namespace SerialTerminal::Internal {

static std::function<QStringList()> &disconnectAllFunction()
{
    static std::function<QStringList()> theFunction;
    return theFunction;
}

class SerialDisconnectStep final : public BuildStep
{
public:
    SerialDisconnectStep(BuildStepList *bsl, Utils::Id id)
        : BuildStep(bsl, id)
    {
        setWidgetExpandedByDefault(false);
        setSummaryText(Tr::tr("<b>Disconnect Serial Terminal</b>: "
                              "Releases all ports the serial terminal has open."));
    }

private:
    bool init() final { return true; }

    GroupItem runRecipe() final
    {
        return QSyncTask([this] {
            const QStringList portNames = disconnectAllFunction()();
            if (portNames.isEmpty()) {
                emit addOutput(Tr::tr("The serial terminal has no open ports."),
                               OutputFormat::NormalMessage);
            } else {
                emit addOutput(Tr::tr("Disconnected the serial terminal from %1.")
                                   .arg(portNames.join(", ")),
                               OutputFormat::NormalMessage);
            }
        });
    }
};

class SerialDisconnectStepFactory final : public BuildStepFactory
{
public:
    SerialDisconnectStepFactory()
    {
        registerStep<SerialDisconnectStep>(Constants::DISCONNECT_STEP_ID);
        setDisplayName(Tr::tr("Disconnect Serial Terminal"));
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
    }
};

void setupSerialDisconnectStep(const std::function<QStringList()> &disconnectAll)
{
    disconnectAllFunction() = disconnectAll;
    static SerialDisconnectStepFactory theSerialDisconnectStepFactory;
}

} // SerialTerminal::Internal
