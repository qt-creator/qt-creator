// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qmlprofilerfindings.h"

#include "profilertr.h"

#include <utils/aiassistance.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

using namespace Utils;
using namespace std::chrono;

namespace Profiler::Internal {

static QString severityString(Finding::Severity severity)
{
    switch (severity) {
    case Finding::Critical:
        return "critical";
    case Finding::Warning:
        return "warning";
    case Finding::Info:
        break;
    }
    return "info";
}

static void insertPosition(QJsonObject &object, const QmlDebug::QmlEventLocation &location)
{
    // Only report a position where there is one: pixmap events and Compiling ranges
    // carry no line, and the trace reports 0 for them.
    if (location.line() > 0) {
        object.insert("line", location.line());
        object.insert("column", location.column());
    }
}

QJsonObject findingsToJson(const QList<Finding> &findings, nanoseconds traceStart,
                           nanoseconds traceEnd)
{
    QJsonArray array;
    for (const Finding &finding : findings) {
        QJsonObject object{
            {"ruleId", finding.ruleId},
            {"severity", severityString(finding.severity)},
            {"file", finding.location.filename()},
            {"what", finding.what},
            {"why", finding.why},
            {"suggestion", finding.suggestion},
            {"costNs", qint64(finding.cost.count())},
            {"occurrences", finding.occurrences},
        };
        insertPosition(object, finding.location);

        if (!finding.details.isEmpty()) {
            QJsonArray details;
            for (const FindingDetail &detail : finding.details) {
                QJsonObject detailObject{
                    {"text", detail.text},
                    {"file", detail.location.filename()},
                    {"costNs", qint64(detail.cost.count())},
                    {"occurrences", detail.occurrences},
                };
                insertPosition(detailObject, detail.location);
                details.append(detailObject);
            }
            object.insert("details", details);
        }
        array.append(object);
    }

    return QJsonObject{
        // Consumers outside Qt Creator read this: keep the version explicit from the
        // start, so a later change to the shape is something they can detect.
        {"version", 1},
        {"traceStartNs", qint64(traceStart.count())},
        {"traceEndNs", qint64(traceEnd.count())},
        {"findings", array},
    };
}

/*
    Returns a request that asks an AI to explain \a finding and to suggest a fix.
    \a sourceFile is the local file at the location of the finding, or empty if
    there is none.
*/
AiRequest explainFindingRequest(const Finding &finding, const FilePath &sourceFile)
{
    AiRequest request;
    request.id = "Profiler.ExplainQmlFinding";
    request.title = Tr::tr("Explain Profiler Finding");
    request.prompt = AiAssistance::explainPrompt("QML Profiler finding in a Qt Quick app");
    // As the export writes it, without the trace around it.
    const QJsonObject findingJson
        = findingsToJson({finding}, {}, {}).value("findings").toArray().first().toObject();
    request.context.append(AiContextItem::fromText(
        "Finding", QString::fromUtf8(QJsonDocument(findingJson).toJson(QJsonDocument::Compact))));
    if (!sourceFile.isEmpty())
        request.context.append(AiContextItem::fromFileAround(sourceFile, finding.location.line()));
    return request;
}

} // namespace Profiler::Internal
