// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <cplusplus/CPlusPlusForwardDeclarations.h>

#include <QSharedPointer>

namespace CPlusPlus {
class DiagnosticMessage;
class Document;
class Snapshot;
using DocumentPtr = QSharedPointer<Document>;
} // namespace CPlusPlus
