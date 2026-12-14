// Copyright (C) 2019 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/changeset.h>
#include <utils/result.h>

#include <QtGlobal>

#include <functional>

QT_BEGIN_NAMESPACE
class QTextCursor;
QT_END_NAMESPACE

namespace TextEditor {

class TabSettingsData;

using FormatCallback = std::function<void(const Utils::ChangeSet &)>;
using FormatDocumentCallback = std::function<void(const Utils::Result<Utils::ChangeSet> &)>;

class Formatter
{
public:
    enum class FormatMode {
        Range, // default
        FullDocument,
    };
    Formatter() = default;
    virtual ~Formatter() = default;

    virtual void format(const QTextCursor & /*cursor*/,
                        const TabSettingsData & /*tabSettings*/,
                        const FormatCallback & /*callback*/) {}
    virtual void setMode(FormatMode) {}

    // Asks for the edits that format the whole document. Returns false, without
    // calling onDone, if this formatter cannot do that for the document.
    // Otherwise calls onDone exactly once, after returning.
    virtual bool formatDocument(const TabSettingsData & /*tabSettings*/,
                                const FormatDocumentCallback & /*onDone*/)
    {
        return false;
    }
};

} // namespace TextEditor
