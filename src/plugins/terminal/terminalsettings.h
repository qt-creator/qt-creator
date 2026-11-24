// Copyright (C) 2022 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#pragma once

#include "shellprofilesaspect.h"

#include <utils/aspects.h>

namespace Terminal {

class TerminalSettings : public Utils::AspectContainer
{
public:
    TerminalSettings();

    Utils::BoolAspect enableTerminal{this};

    Utils::FontFamilyAspect fontFamily{this};
    Utils::IntegerAspect fontSize{this};
    Internal::ShellProfilesAspect shellProfiles{this};

    Utils::ColorAspect foregroundColor;
    Utils::ColorAspect backgroundColor;
    Utils::ColorAspect selectionColor;
    Utils::ColorAspect findMatchColor;

    Utils::ColorAspect colors[16];

    Utils::BoolAspect allowBlinkingCursor{this};

    Utils::ToggleAspect sendEscapeToTerminal{this};
    Utils::BoolAspect audibleBell{this};
    Utils::ToggleAspect lockKeyboard{this};

    Utils::BoolAspect enableMouseTracking{this};

    Utils::BoolAspect allowClipboardWrite{this};
    Utils::BoolAspect confirmUnsafePaste{this};

    Utils::BoolAspect saveOutputInSessions{this};

    // Windows only, see consolehost.h
    Utils::FilePathAspect consoleHostDirectory{this};
};

TerminalSettings &settings();

} // Terminal
