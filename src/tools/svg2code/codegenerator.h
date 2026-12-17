// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QString>
#include <QStringList>

#include <optional>

QT_BEGIN_NAMESPACE
class QByteArray;
class QSvgRenderer;
QT_END_NAMESPACE

struct GeneratedCode
{
    QString header;
    QString source;
    // Says which elements use features that svg2code does not support. The code is not usable
    // unless this is empty.
    QStringList errors;
};

GeneratedCode generateCode(QSvgRenderer &svg, const QStringList &elementIds,
                           const QString &nameSpace, const QString &headerFileName,
                           const QStringList &licenseLines);

std::optional<QStringList> licenseLines(const QByteArray &svg, QString *errorString);
