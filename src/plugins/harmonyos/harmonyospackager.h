// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/commandline.h>
#include <utils/filepath.h>
#include <utils/result.h>

#include <QStringList>

#include <optional>

namespace HarmonyOs::Internal {

class InstalledRunTemplate
{
public:
    QString record;
    QString keyMarker;
    QString uidMarker;
};

inline constexpr qsizetype installedRunKeyBytes = 32;

class InstalledRunInfo
{
public:
    QString bundleName;
    QString scheme;
    QByteArray key;
};

class PackageTemplate
{
public:
    Utils::FilePath directory;
    QString bundleName;
    QString libraryName;
    QString applicationName;
    QStringList substitutedFiles;
    QStringList restrictedPermissions;
    std::optional<QStringList> grantedPermissions;
    int apiVersion = 0;
    std::optional<InstalledRunTemplate> installedRun;
};

class PackageNames
{
public:
    QString bundleName;
    QString libraryName;
    QString applicationName;
};

class PackageLayout
{
public:
    explicit PackageLayout(const Utils::FilePath &work) : work(work) {}

    Utils::FilePath records() const { return work.pathAppended("records"); }
    Utils::FilePath content() const { return work.pathAppended("package"); }
    Utils::FilePath compiledRecords() const { return content().pathAppended("ets/modules.abc"); }
    Utils::FilePath contextInfo() const { return content().pathAppended("pkgContextInfo.json"); }
    Utils::FilePath resourceConfig() const { return work.pathAppended("resConfig.json"); }
    Utils::FilePath resourceOutput() const { return work.pathAppended("restool"); }
    Utils::FilePath resourceIds() const { return resourceOutput().pathAppended("ids_map"); }
    Utils::FilePath qmlResources() const
    {
        return work.pathAppended("resources/module/resfile/qml");
    }
    Utils::FilePath libraries() const { return work.pathAppended("libs"); }
    Utils::FilePath architectureLibraries() const
    {
        return libraries().pathAppended("arm64-v8a");
    }

    Utils::FilePath work;
};

bool isInside(const QString &relativePath);
Utils::FilePath packageTemplateDir(const Utils::FilePath &qtPrefix);
Utils::Result<PackageTemplate> readPackageTemplate(const Utils::FilePath &qtPrefix);
Utils::Result<> checkApiLevel(const PackageTemplate &packageTemplate,
                              const Utils::FilePath &toolchain);
Utils::Result<> substitutePlaceholders(const Utils::FilePath &directory,
                                       const PackageTemplate &packageTemplate,
                                       const PackageNames &names);
Utils::Result<> checkNoLinks(const Utils::FilePath &directory);
Utils::Result<> checkPackageNames(const PackageNames &names);
QByteArray sha256Hex(const QByteArray &data);
QByteArray randomHex(qsizetype byteCount);
QByteArray installedRunInfoContents(const QString &bundleName, const QByteArray &key);
std::optional<InstalledRunInfo> parseInstalledRunInfo(const QByteArray &contents);
QString packageRunScheme(const QString &bundleName);
Utils::Result<> enableInstalledRun(const PackageLayout &layout,
                                    const InstalledRunTemplate &installedRun,
                                    const QString &scheme, const QByteArray &key,
                                    uint callerUid);
Utils::Result<QStringList> dropRequestedPermissions(const Utils::FilePath &moduleJson,
                                                    const QStringList &names);
// Makes the installer keep a file of the package executable.
Utils::Result<> declareExecutableBinary(const Utils::FilePath &moduleJson, const QString &path);
bool declaresExecutableBinary(const Utils::FilePath &moduleJson, const QString &path);
// Only a normal-level permission that the system grants needs neither an ACL in the
// provisioning profile nor a reason that the user is shown.
Utils::Result<QStringList> permissionsToAdd(const Utils::FilePath &deploymentSettings,
                                            const PackageTemplate &packageTemplate);
Utils::Result<> addRequestedPermissions(const Utils::FilePath &moduleJson,
                                        const QStringList &names);
Utils::Result<QByteArray> packageContextInfo(const PackageLayout &layout,
                                             const QStringList &libraries);
QByteArray resourceConfig(const PackageLayout &layout, const QString &bundleName);

Utils::CommandLine es2abcCommand(const Utils::FilePath &tool, const PackageLayout &layout,
                                 int apiVersion);
Utils::CommandLine restoolCommand(const Utils::FilePath &tool, const PackageLayout &layout);
Utils::CommandLine packCommand(const Utils::FilePath &tool, const PackageLayout &layout,
                               const Utils::FilePath &unsignedPackage);

#ifdef WITH_TESTS
QObject *createHarmonyOsPackagerTest();
#endif

} // namespace HarmonyOs::Internal
