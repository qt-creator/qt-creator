// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanagermanifest.h"

#include "appmanagertr.h"

#include <yaml-cpp/yaml.h>

#include <QSet>

using namespace ProjectExplorer;

namespace AppManager::Internal {

static int lineOf(const YAML::Node &node)
{
    if (!node.IsDefined() || node.Mark().is_null())
        return -1;
    return node.Mark().line + 1;
}

static void addIssue(ManifestParseResult *result, Task::TaskType type, const QString &message,
                     int line = -1)
{
    result->issues.append({type, message, line});
}

static QString scalarOf(const YAML::Node &node, const char *key)
{
    return QString::fromStdString(node[key].Scalar());
}

static void addApplication(ManifestParseResult *result, const YAML::Node &node, int index,
                           QSet<QString> *knownIds)
{
    if (!node.IsMap()) {
        addIssue(result, Task::Error, Tr::tr("Application %1 is not a mapping.").arg(index),
                 lineOf(node));
        return;
    }

    const auto hasScalar = [&node](const char *key) {
        const YAML::Node value = node[key];
        return value.IsDefined() && value.IsScalar();
    };

    const QString label = hasScalar("id") ? QString("\"%1\"").arg(scalarOf(node, "id"))
                                          : QString::number(index);
    bool complete = true;
    for (const char *key : {"id", "code", "runtime"}) {
        if (hasScalar(key))
            continue;
        complete = false;
        const QString message = node[key].IsDefined()
            ? Tr::tr("The \"%2\" key of application %1 is not a string.")
            : Tr::tr("Application %1 has no \"%2\" key.");
        addIssue(result, Task::Error, message.arg(label, QString::fromLatin1(key)),
                 lineOf(node));
    }
    if (!complete)
        return;

    ManifestApplication application;
    application.id = scalarOf(node, "id");
    application.code = scalarOf(node, "code");
    application.runtime = scalarOf(node, "runtime");
    if (knownIds->contains(application.id)) {
        addIssue(result, Task::Warning,
                 Tr::tr("Application ID \"%1\" is declared more than once.").arg(application.id),
                 lineOf(node));
        return;
    }
    knownIds->insert(application.id);
    result->applications.append(application);
}

ManifestParseResult parseManifest(const QByteArray &contents)
{
    ManifestParseResult result;
    try {
        const std::vector<YAML::Node> documents = YAML::LoadAll(contents.toStdString());
        if (documents.size() != 2) {
            addIssue(&result, Task::Error,
                     Tr::tr("The manifest must contain exactly two YAML documents (a header and "
                            "a body), but contains %1.").arg(documents.size()));
            return result;
        }
        const YAML::Node header = documents[0];
        const YAML::Node body = documents[1];

        if (!header.IsMap() || !header["formatType"].IsDefined()
            || !header["formatType"].IsScalar()) {
            addIssue(&result, Task::Error, Tr::tr("The manifest header has no \"formatType\"."),
                     lineOf(header));
            return result;
        }
        const QString formatType = scalarOf(header, "formatType");
        if (formatType != "am-package" && formatType != "am-application") {
            addIssue(&result, Task::Error,
                     Tr::tr("Unsupported formatType \"%1\". Expected \"am-package\" or "
                            "\"am-application\".").arg(formatType),
                     lineOf(header["formatType"]));
            return result;
        }

        const YAML::Node version = header["formatVersion"];
        if (!version.IsDefined()) {
            addIssue(&result, Task::Warning,
                     Tr::tr("The manifest header has no \"formatVersion\"."), lineOf(header));
        } else if (!version.IsScalar() || version.Scalar() != "1") {
            addIssue(&result, Task::Warning,
                     Tr::tr("Unsupported formatVersion \"%1\".")
                         .arg(QString::fromStdString(version.IsScalar() ? version.Scalar()
                                                                        : std::string())),
                     lineOf(version));
        }

        if (!body.IsMap()) {
            addIssue(&result, Task::Error, Tr::tr("The manifest body must be a mapping."),
                     lineOf(body));
            return result;
        }

        QSet<QString> knownIds;
        if (formatType == "am-application") {
            addApplication(&result, body, 1, &knownIds);
            return result;
        }

        const YAML::Node applications = body["applications"];
        if (!applications.IsDefined() || !applications.IsSequence() || applications.size() == 0) {
            addIssue(&result, Task::Warning, Tr::tr("The package declares no applications."),
                     lineOf(body));
            return result;
        }
        int index = 0;
        for (const YAML::Node &application : applications)
            addApplication(&result, application, ++index, &knownIds);
    } catch (const YAML::Exception &e) {
        addIssue(&result, Task::Error, QString::fromStdString(e.msg),
                 e.mark.is_null() ? -1 : e.mark.line + 1);
    } catch (const std::exception &e) {
        addIssue(&result, Task::Error, QString::fromUtf8(e.what()));
    }
    return result;
}

} // namespace AppManager::Internal
