// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QChar>
#include <QString>

#include <optional>

namespace Ios::Internal {

// macOS virtual key codes, which are what the simulator's keyboard event reads.
inline constexpr ushort shiftKeyCode = 56;

class KeyStroke
{
public:
    ushort keyCode = 0;
    bool shift = false;
};

std::optional<KeyStroke> keyStrokeForCharacter(QChar character);
std::optional<ushort> keyCodeForName(const QString &name);

} // Ios::Internal
