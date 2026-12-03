// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "simulatorkeys.h"

#include <QHash>

namespace Ios::Internal {

std::optional<KeyStroke> keyStrokeForCharacter(QChar character)
{
    static const QHash<QChar, KeyStroke> strokes = [] {
        QHash<QChar, KeyStroke> result;
        const auto add = [&result](const char *characters, const char *shifted,
                                   std::initializer_list<ushort> codes) {
            int i = 0;
            for (ushort code : codes) {
                result.insert(QChar::fromLatin1(characters[i]), {code, false});
                if (shifted)
                    result.insert(QChar::fromLatin1(shifted[i]), {code, true});
                ++i;
            }
        };
        add("asdfhgzxcvbqweryt", "ASDFHGZXCVBQWERYT",
            {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 17});
        add("123465=97-80]ou[ip", "!@#$^%+(&_*)}OU{IP",
            {18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35});
        add("lj'k;\\,/nm.`", "LJ\"K:|<?NM>~", {37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 50});
        result.insert(' ', {49, false});
        result.insert('\n', {36, false});
        result.insert('\t', {48, false});
        return result;
    }();
    const auto it = strokes.constFind(character);
    if (it == strokes.constEnd())
        return {};
    return *it;
}

std::optional<ushort> keyCodeForName(const QString &name)
{
    static const QHash<QString, ushort> codes = {
        {"return", 36},  {"enter", 36},       {"tab", 48},      {"space", 49},
        {"backspace", 51}, {"delete", 51},    {"escape", 53},   {"forwarddelete", 117},
        {"home", 115},   {"end", 119},        {"pageup", 116},  {"pagedown", 121},
        {"left", 123},   {"right", 124},      {"down", 125},    {"up", 126},
    };
    const auto it = codes.constFind(name.toLower());
    if (it == codes.constEnd())
        return {};
    return *it;
}

} // Ios::Internal
