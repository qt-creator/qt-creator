// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyospackager.h"

#include "harmonyostr.h"

#include <utils/algorithm.h>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QRegularExpression>

#include <algorithm>
#include <functional>

#ifdef WITH_TESTS
#include <utils/hostosinfo.h>

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#endif

using namespace Utils;

namespace HarmonyOs::Internal {

FilePath packageTemplateDir(const FilePath &qtPrefix)
{
    return qtPrefix.pathAppended("harmonyos/template");
}

static Result<QJsonObject> parseJsonObject(const QByteArray &contents, const FilePath &file)
{
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(contents, &error);
    if (error.error != QJsonParseError::NoError) {
        return ResultError(Tr::tr("\"%1\" is not valid JSON: %2.")
                               .arg(file.toUserOutput(), error.errorString()));
    }
    if (!document.isObject())
        return ResultError(Tr::tr("\"%1\" does not hold a JSON object.").arg(file.toUserOutput()));
    return document.object();
}

static Result<QJsonObject> readJsonObject(const FilePath &file)
{
    const Result<QByteArray> contents = file.fileContents();
    if (!contents)
        return ResultError(contents.error());
    return parseJsonObject(*contents, file);
}

static QStringList stringList(const QJsonValue &value)
{
    return Utils::transform<QStringList>(value.toArray(),
                                         [](const QJsonValue &item) { return item.toString(); });
}

bool isInside(const QString &relativePath)
{
    if (relativePath.isEmpty() || FilePath::fromString(relativePath).isAbsolutePath())
        return false;
    return !relativePath.split('/').contains("..");
}

Result<PackageTemplate> readPackageTemplate(const FilePath &qtPrefix)
{
    const FilePath directory = packageTemplateDir(qtPrefix);
    const FilePath description = directory.pathAppended("template.json");
    if (!description.exists()) {
        return ResultError(Tr::tr("The Qt in \"%1\" has no application template to package "
                                  "with on the device. Add the Qt tools that were built "
                                  "with it.").arg(qtPrefix.toUserOutput()));
    }
    const Result<QJsonObject> object = readJsonObject(description);
    if (!object)
        return ResultError(object.error());

    PackageTemplate result;
    result.directory = directory;
    result.bundleName = object->value("bundleName").toString();
    result.libraryName = object->value("libraryName").toString();
    result.applicationName = object->value("applicationName").toString();
    result.apiVersion = object->value("apiVersion").toInt();
    if (object->contains("installedRun")) {
        const QJsonObject installedRun = object->value("installedRun").toObject();
        InstalledRunTemplate run{installedRun.value("record").toString(),
                                 installedRun.value("keyMarker").toString(),
                                 installedRun.value("uidMarker").toString()};
        if (!isInside(run.record) || run.keyMarker.isEmpty() || run.uidMarker.isEmpty()
            || run.keyMarker == run.uidMarker) {
            return ResultError(Tr::tr("\"%1\" does not describe how to start the application "
                                      "from Qt Creator.").arg(description.toUserOutput()));
        }
        result.installedRun = run;
    }
    result.substitutedFiles = stringList(object->value("substitutedFiles"));
    result.restrictedPermissions = stringList(object->value("restrictedPermissions"));
    if (object->contains("grantedPermissions"))
        result.grantedPermissions = stringList(object->value("grantedPermissions"));
    if (result.bundleName.isEmpty() || result.libraryName.isEmpty()
        || result.applicationName.isEmpty() || result.apiVersion <= 0
        || result.substitutedFiles.isEmpty() || !object->contains("restrictedPermissions")) {
        return ResultError(Tr::tr("\"%1\" does not describe an application template.")
                               .arg(description.toUserOutput()));
    }
    for (const QString &file : std::as_const(result.substitutedFiles)) {
        if (!isInside(file)) {
            return ResultError(Tr::tr("\"%1\" names \"%2\", which is not a file of the "
                                      "template.").arg(description.toUserOutput(), file));
        }
    }
    const QString buildMode = object->value("buildMode").toString();
    if (buildMode != "debug") {
        return ResultError(Tr::tr("The application template in \"%1\" is for a %2 build, and "
                                  "only one for a debug build can be packaged on the device.")
                               .arg(directory.toUserOutput(), buildMode));
    }
    return result;
}

Result<> checkApiLevel(const PackageTemplate &packageTemplate, const FilePath &toolchain)
{
    const Result<QJsonObject> package = readJsonObject(
        toolchain.pathAppended("oh-uni-package.json"));
    if (!package)
        return ResultError(package.error());
    bool isNumber = false;
    const int toolchainApi = package->value("apiVersion").toString().toInt(&isNumber);
    if (!isNumber) {
        return ResultError(Tr::tr("\"%1\" names no API level.")
                               .arg(toolchain.pathAppended("oh-uni-package.json")
                                        .toUserOutput()));
    }
    if (toolchainApi != packageTemplate.apiVersion) {
        return ResultError(Tr::tr("The application template is for API %1 and the toolchain "
                                  "on this device for API %2. Add the Qt tools and the "
                                  "toolchain of the same release.")
                               .arg(packageTemplate.apiVersion).arg(toolchainApi));
    }
    return ResultOk;
}

// Each match is replaced whole, so the application name inside the library name is not
// replaced again.
static QList<std::pair<QString, QString>> replacements(const PackageTemplate &packageTemplate,
                                                       const PackageNames &names)
{
    return {{packageTemplate.libraryName, names.libraryName},
            {packageTemplate.applicationName, names.applicationName},
            {packageTemplate.bundleName, names.bundleName}};
}

// One pass, so that no new name is taken for a placeholder.
static QString replacePlaceholders(const QString &text,
                                   const QList<std::pair<QString, QString>> &pairs)
{
    QString result;
    qsizetype position = 0;
    while (position < text.size()) {
        const QStringView rest = QStringView(text).mid(position);
        const auto match = std::find_if(pairs.cbegin(), pairs.cend(), [rest](const auto &pair) {
            return rest.startsWith(pair.first);
        });
        if (match == pairs.cend()) {
            result.append(text.at(position));
            ++position;
            continue;
        }
        result.append(match->second);
        position += match->first.size();
    }
    return result;
}

Result<> substitutePlaceholders(const FilePath &directory, const PackageTemplate &packageTemplate,
                                const PackageNames &names)
{
    const QList<std::pair<QString, QString>> pairs = replacements(packageTemplate, names);
    for (const QString &relativePath : packageTemplate.substitutedFiles) {
        const FilePath file = directory.pathAppended(relativePath);
        const Result<QByteArray> contents = file.fileContents();
        if (!contents)
            return ResultError(contents.error());
        const QString text = replacePlaceholders(QString::fromUtf8(*contents), pairs);
        if (const Result<qint64> written = file.writeFileContents(text.toUtf8()); !written)
            return ResultError(written.error());
    }
    return ResultOk;
}

// A link in the template would have the names written, or the packer read, outside of what
// is packaged, and copying may keep it or replace it by what it points to.
Result<> checkNoLinks(const FilePath &directory)
{
    const FilePaths entries = directory.dirEntries(
        FileFilter({}, DirFilterFlag::AllEntries | DirFilterFlag::System
                           | DirFilterFlag::Hidden | DirFilterFlag::NoDotAndDotDot,
                   DirIteratorFlag::Subdirectories));
    for (const FilePath &entry : entries) {
        if (entry.isSymLink()) {
            return ResultError(Tr::tr("\"%1\" is a link, which the application template "
                                      "may not have.").arg(entry.toUserOutput()));
        }
    }
    return ResultOk;
}

// What bm accepts: a letter, then letters, digits, underscores and dots, 7 to 128 of them.
static bool isValidBundleName(const QString &name)
{
    static const QRegularExpression pattern("^[A-Za-z][A-Za-z0-9_.]{6,127}$");
    return pattern.match(name).hasMatch();
}

// The names go into ArkTS string literals and JSON as they are, so they may only hold
// characters that need no quoting in either.
Result<> checkPackageNames(const PackageNames &names)
{
    static const QRegularExpression plain("^[A-Za-z0-9_.+-]+$");
    if (names.bundleName.isEmpty())
        return ResultError(Tr::tr("The provisioning profile names no bundle."));
    if (!isValidBundleName(names.bundleName))
        return ResultError(Tr::tr("\"%1\" is not a valid bundle name.").arg(names.bundleName));
    if (!plain.match(names.libraryName).hasMatch() || !names.libraryName.endsWith(".so")
        || names.libraryName.startsWith(".") || names.libraryName.startsWith("-")) {
        return ResultError(Tr::tr("The application library \"%1\" has a name that cannot be "
                                  "packaged on the device.").arg(names.libraryName));
    }
    if (!plain.match(names.applicationName).hasMatch()
        || names.applicationName.endsWith(".") || names.applicationName.startsWith(".")
        || names.applicationName.startsWith("-")) {
        return ResultError(Tr::tr("The build target \"%1\" has a name that cannot be packaged "
                                  "on the device.").arg(names.applicationName));
    }
    return ResultOk;
}

QByteArray sha256Hex(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

QByteArray randomHex(qsizetype byteCount)
{
    QByteArray bytes(byteCount, Qt::Uninitialized);
    std::generate(bytes.begin(), bytes.end(),
                  [] { return char(QRandomGenerator::system()->generate()); });
    return bytes.toHex();
}

static bool isInstalledRunKey(const QByteArray &key)
{
    const QByteArray decodedKey = QByteArray::fromHex(key);
    return decodedKey.size() == installedRunKeyBytes && decodedKey.toHex() == key;
}

QString packageRunScheme(const QString &bundleName)
{
    if (!isValidBundleName(bundleName))
        return {};
    constexpr qsizetype schemeHexLength = 32;
    return "qtcreator-run-"
           + QString::fromLatin1(sha256Hex(bundleName.toUtf8()).first(schemeHexLength));
}

Result<> enableInstalledRun(const PackageLayout &layout, const InstalledRunTemplate &installedRun,
                            const QString &scheme, const QByteArray &key, uint callerUid)
{
    if (!isInstalledRunKey(key))
        return ResultError(Tr::tr("The key for starting the application is not valid."));
    const FilePath record = layout.work.pathAppended(installedRun.record);
    auto source = record.fileContents();
    if (!source)
        return ResultError(source.error());
    const QByteArray keyMarker = installedRun.keyMarker.toUtf8();
    const QByteArray uidMarker = installedRun.uidMarker.toUtf8();
    if (source->count(keyMarker) != 1 || source->count(uidMarker) != 1)
        return ResultError(Tr::tr("The application template has invalid launch placeholders."));
    source->replace(keyMarker, key).replace(uidMarker, QByteArray::number(callerUid));
    const Result<qint64> patched = record.writeFileContents(*source);
    if (!patched)
        return ResultError(patched.error());

    const FilePath moduleJson = layout.work.pathAppended("module.json");
    auto root = readJsonObject(moduleJson);
    if (!root)
        return ResultError(root.error());

    QJsonObject module = root->value("module").toObject();
    QJsonArray abilities = module.value("abilities").toArray();
    const QString mainElement = module.value("mainElement").toString();
    if (mainElement.isEmpty())
        return ResultError(Tr::tr("The application template names no main ability."));

    for (qsizetype i = 0; i < abilities.size(); ++i) {
        QJsonObject ability = abilities.at(i).toObject();
        if (ability.value("name").toString() != mainElement)
            continue;

        QJsonArray skills = ability.value("skills").toArray();
        skills.append(QJsonObject{
            {"actions", QJsonArray{"ohos.want.action.viewData"}},
            {"entities", QJsonArray{"entity.system.browsable"}},
            {"uris", QJsonArray{QJsonObject{{"scheme", scheme}, {"host", "run"}}}}
        });
        ability.insert("skills", skills);
        abilities.replace(i, ability);
        module.insert("abilities", abilities);
        root->insert("module", module);
        const Result<qint64> written = moduleJson.writeFileContents(QJsonDocument(*root).toJson());
        return written ? ResultOk : ResultError(written.error());
    }
    return ResultError(Tr::tr("The application template is missing its main ability."));
}

QByteArray installedRunInfoContents(const QString &bundleName, const QByteArray &key)
{
    return QJsonDocument(QJsonObject{{"bundleName", bundleName},
                                     {"key", QString::fromLatin1(key)}})
        .toJson(QJsonDocument::Compact);
}

std::optional<InstalledRunInfo> parseInstalledRunInfo(const QByteArray &contents)
{
    const QJsonDocument document = QJsonDocument::fromJson(contents);
    if (!document.isObject())
        return {};
    const QJsonObject object = document.object();
    const QString bundleName = object.value("bundleName").toString();
    const QString scheme = packageRunScheme(bundleName);
    const QByteArray key = object.value("key").toString().toLatin1();
    if (scheme.isEmpty() || !isInstalledRunKey(key))
        return {};
    return InstalledRunInfo{bundleName, scheme, key};
}

static QStringList permissionNames(const QJsonArray &permissions)
{
    return Utils::transform<QStringList>(permissions, [](const QJsonValue &permission) {
        return permission.toObject().value("name").toString();
    });
}

static Result<QStringList> permissionsBeyondTemplate(const FilePath &deploymentSettings,
                                                     const FilePath &templateModuleJson)
{
    const Result<QJsonObject> settings = readJsonObject(deploymentSettings);
    if (!settings)
        return ResultError(settings.error());
    const Result<QJsonObject> module = readJsonObject(templateModuleJson);
    if (!module)
        return ResultError(module.error());
    const QStringList requested = permissionNames(
        module->value("module").toObject().value("requestPermissions").toArray());
    return Utils::filtered(permissionNames(settings->value("permissions").toArray()),
                           [&requested](const QString &name) {
                               return !requested.contains(name);
                           });
}

// restool reads module.json as strict JSON, which the text editing that serves module.json5
// can leave with a trailing comma.
static Result<QJsonArray> rewriteModuleArray(
    const FilePath &moduleJson, const QString &key,
    const std::function<QJsonArray(const QJsonArray &)> &rewrite)
{
    Result<QJsonObject> object = readJsonObject(moduleJson);
    if (!object)
        return ResultError(object.error());
    if (!object->value("module").isObject())
        return ResultError(Tr::tr("No module object in \"%1\".").arg(moduleJson.toUserOutput()));
    QJsonObject module = object->value("module").toObject();
    const QJsonArray original = module.value(key).toArray();
    const QJsonArray rewritten = rewrite(original);
    if (rewritten == original)
        return original;
    module.insert(key, rewritten);
    object->insert("module", module);
    const Result<qint64> written = moduleJson.writeFileContents(QJsonDocument(*object).toJson());
    if (!written)
        return ResultError(written.error());
    return original;
}

Result<QStringList> dropRequestedPermissions(const FilePath &moduleJson,
                                             const QStringList &names)
{
    const Result<QJsonArray> original = rewriteModuleArray(
        moduleJson, "requestPermissions", [&names](const QJsonArray &permissions) {
            QJsonArray kept;
            for (const QJsonValue &permission : permissions) {
                if (!names.contains(permission.toObject().value("name").toString()))
                    kept.append(permission);
            }
            return kept;
        });
    if (!original)
        return ResultError(original.error());
    return Utils::filtered(permissionNames(*original), [&names](const QString &name) {
        return names.contains(name);
    });
}

static bool listsPath(const QJsonArray &binaries, const QString &path)
{
    return Utils::anyOf(binaries, [&path](const QJsonValue &binary) {
        return binary.toObject().value("path").toString() == path;
    });
}

Result<> declareExecutableBinary(const FilePath &moduleJson, const QString &path)
{
    const Result<QJsonArray> original = rewriteModuleArray(
        moduleJson, "executableBinaryPaths", [&path](QJsonArray binaries) {
            if (!listsPath(binaries, path))
                binaries.append(QJsonObject{{"path", path}});
            return binaries;
        });
    return original ? ResultOk : ResultError(original.error());
}

bool declaresExecutableBinary(const FilePath &moduleJson, const QString &path)
{
    const Result<QJsonObject> object = readJsonObject(moduleJson);
    return object
           && listsPath(
               object->value("module").toObject().value("executableBinaryPaths").toArray(), path);
}

Result<QStringList> permissionsToAdd(const FilePath &deploymentSettings,
                                     const PackageTemplate &packageTemplate)
{
    Result<QStringList> beyond = permissionsBeyondTemplate(
        deploymentSettings, packageTemplate.directory.pathAppended("module.json"));
    if (!beyond)
        return beyond;
    beyond->removeDuplicates();
    if (beyond->isEmpty())
        return beyond;
    if (!packageTemplate.grantedPermissions) {
        return ResultError(Tr::tr("The application asks for %1, which the application template "
                                  "does not request. The template was made by older Qt tools, "
                                  "which do not list the permissions that the system grants. "
                                  "Build the Qt tools again and add them.")
                               .arg(beyond->join(", ")));
    }
    const QStringList refused = Utils::filtered(*beyond, [&packageTemplate](const QString &name) {
        return !packageTemplate.grantedPermissions->contains(name);
    });
    if (!refused.isEmpty()) {
        return ResultError(Tr::tr("The application asks for %1, which the application template "
                                  "does not request and the system does not grant to every "
                                  "application, so it cannot be packaged on the device.")
                               .arg(refused.join(", ")));
    }
    return beyond;
}

Result<> addRequestedPermissions(const FilePath &moduleJson, const QStringList &names)
{
    const Result<QJsonArray> original
        = rewriteModuleArray(moduleJson, "requestPermissions", [&names](QJsonArray permissions) {
              QStringList present = permissionNames(permissions);
              for (const QString &name : names) {
                  if (!present.contains(name)) {
                      permissions.append(QJsonObject{{"name", name}});
                      present.append(name);
                  }
              }
              return permissions;
          });
    return original ? ResultOk : ResultError(original.error());
}

// The runtime resolves the records through the module entries hvigor wrote, which the
// template keeps. Each library is an entry by itself, with no module of its own.
Result<QByteArray> packageContextInfo(const PackageLayout &layout, const QStringList &libraries)
{
    const Result<QByteArray> templateInfo = layout.contextInfo().fileContents();
    if (!templateInfo)
        return ResultError(templateInfo.error());
    Result<QJsonObject> object = parseJsonObject(*templateInfo, layout.contextInfo());
    if (!object)
        return ResultError(object.error());
    for (const QString &library : libraries) {
        object->insert(library, QJsonObject{{"isSO", true},
                                           {"moduleName", ""},
                                           {"bundleName", ""},
                                           {"dependencyAlias", ""},
                                           {"packageName", library},
                                           {"entryPath", ""},
                                           {"version", ""}});
    }
    return QJsonDocument(*object).toJson(QJsonDocument::Compact);
}

// The configuration hvigor gives restool, with the template's resources and the
// resource ids it compiled the records against. restool refuses to create the directory
// of the ids.
QByteArray resourceConfig(const PackageLayout &layout, const QString &bundleName)
{
    const FilePath output = layout.resourceOutput();
    const QJsonObject config{
        {"configPath", layout.work.pathAppended("module.json").path()},
        {"packageName", bundleName},
        {"output", output.path()},
        {"moduleNames", "entry"},
        {"ResourceTable", QJsonArray{output.pathAppended("ResourceTable.h").path()}},
        {"applicationResource", layout.work.pathAppended("resources/app").path()},
        {"moduleResources", QJsonArray{layout.work.pathAppended("resources/module").path()}},
        {"dependencies", QJsonArray()},
        {"iconCheck", true},
        {"ids", layout.resourceIds().path()},
        {"definedIds", layout.work.pathAppended("id_defined.json").path()},
        {"definedSysIds", layout.work.pathAppended("system_id_defined.json").path()}};
    return QJsonDocument(config).toJson(QJsonDocument::Indented);
}

// filesInfo.txt names the records relative to their directory, which the command runs in.
CommandLine es2abcCommand(const FilePath &tool, const PackageLayout &layout, int apiVersion)
{
    return {tool,
            {"--debug-info", "@filesInfo.txt", "--npm-module-entry-list", "npmEntries.txt",
             "--merge-abc", QString("--target-api-version=%1").arg(apiVersion), "--output",
             layout.compiledRecords().path()}};
}

CommandLine restoolCommand(const FilePath &tool, const PackageLayout &layout)
{
    return {tool, {"-l", layout.resourceConfig().path()}};
}

CommandLine packCommand(const FilePath &tool, const PackageLayout &layout,
                        const FilePath &unsignedPackage)
{
    const FilePath resources = layout.resourceOutput();
    return {tool,
            {"pack", "--mode", "hap",
             "--json-path", resources.pathAppended("module.json").path(),
             "--resources-path", resources.pathAppended("resources").path(),
             "--index-path", resources.pathAppended("resources.index").path(),
             "--pack-info-path", layout.content().pathAppended("pack.info").path(),
             "--ets-path", layout.content().pathAppended("ets").path(),
             "--lib-path", layout.libraries().path(),
             "--pkg-context-path", layout.contextInfo().path(),
             "--out-path", unsignedPackage.path(),
             "--force", "true"}};
}

#ifdef WITH_TESTS

class HarmonyOsPackagerTest final : public QObject
{
    Q_OBJECT

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        m_prefix = FilePath::fromString(m_dir->path()).pathAppended("qt");
        m_template = packageTemplateDir(m_prefix);
        QVERIFY(m_template.ensureWritableDir());
    }

    void testReadsTemplate()
    {
        QVERIFY(write("template.json", description("debug")));

        const Result<PackageTemplate> read = readPackageTemplate(m_prefix);
        if (!read)
            QFAIL(qPrintable(read.error()));
        QCOMPARE(read->directory, m_template);
        QCOMPARE(read->bundleName, QString(bundle));
        QCOMPARE(read->libraryName, QString(library));
        QCOMPARE(read->applicationName, QString(application));
        QCOMPARE(read->apiVersion, 26);
        QCOMPARE(read->substitutedFiles, QStringList({"records/QtAppConstants.ts"}));
        QCOMPARE(read->restrictedPermissions,
                 QStringList({"ohos.permission.READ_PASTEBOARD"}));
        QCOMPARE(read->grantedPermissions.value_or(QStringList()),
                 QStringList({"ohos.permission.GET_NETWORK_INFO"}));
    }

    void testReadsInstalledRunDescription()
    {
        QVERIFY(write("template.json", description("debug")));
        const Result<PackageTemplate> without = readPackageTemplate(m_prefix);
        QVERIFY(without);
        QVERIFY(!without->installedRun);

        QJsonObject object = QJsonDocument::fromJson(description("debug")).object();
        object.insert("installedRun", installedRunDescription());
        QVERIFY(write("template.json", QJsonDocument(object).toJson()));
        const Result<PackageTemplate> read = readPackageTemplate(m_prefix);
        if (!read)
            QFAIL(qPrintable(read.error()));
        QVERIFY(read->installedRun);
        QCOMPARE(read->installedRun->record, QString("records/QAbility.ts"));
        QCOMPARE(read->installedRun->keyMarker, QString("KEY_MARKER"));
        QCOMPARE(read->installedRun->uidMarker, QString("UID_MARKER"));
    }

    void testRefusesBadInstalledRunDescription()
    {
        const QList<std::pair<QString, QJsonValue>> changes{
            {"record", "../QAbility.ts"}, {"record", ""}, {"keyMarker", ""}, {"uidMarker", ""},
            {"uidMarker", "KEY_MARKER"}};
        for (const auto &[name, value] : changes) {
            QJsonObject run = installedRunDescription();
            run.insert(name, value);
            QJsonObject object = QJsonDocument::fromJson(description("debug")).object();
            object.insert("installedRun", run);
            QVERIFY(write("template.json", QJsonDocument(object).toJson()));
            QVERIFY2(!readPackageTemplate(m_prefix), qPrintable(name + "=" + value.toString()));
        }
    }

    void testRefusesFilesOutsideTemplate()
    {
        const QStringList outside{"../outside.ts", "records/../../outside.ts", "/etc/hosts"};
        for (const QString &file : outside) {
            QJsonObject object = QJsonDocument::fromJson(description("debug")).object();
            object.insert("substitutedFiles", QJsonArray{file});
            QVERIFY(write("template.json", QJsonDocument(object).toJson()));
            const Result<PackageTemplate> read = readPackageTemplate(m_prefix);
            QVERIFY2(!read, qPrintable(file));
            QVERIFY(read.error().contains(file));
        }
    }

    void testRefusesMissingTemplate()
    {
        const Result<PackageTemplate> read = readPackageTemplate(m_prefix);
        QVERIFY(!read);
        QVERIFY(read.error().contains("Qt tools"));
    }

    void testRefusesReleaseTemplate()
    {
        QVERIFY(write("template.json", description("release")));

        const Result<PackageTemplate> read = readPackageTemplate(m_prefix);
        QVERIFY(!read);
        QVERIFY(read.error().contains("release"));
    }

    void testRefusesIncompleteTemplate()
    {
        QVERIFY(write("template.json", R"({"bundleName": "a", "buildMode": "debug"})"));
        QVERIFY(!readPackageTemplate(m_prefix));

        QJsonObject object = QJsonDocument::fromJson(description("debug")).object();
        object.remove("restrictedPermissions");
        QVERIFY(write("template.json", QJsonDocument(object).toJson()));
        QVERIFY(!readPackageTemplate(m_prefix));

        object = QJsonDocument::fromJson(description("debug")).object();
        object.remove("grantedPermissions");
        QVERIFY(write("template.json", QJsonDocument(object).toJson()));
        const Result<PackageTemplate> older = readPackageTemplate(m_prefix);
        QVERIFY(older);
        QVERIFY(!older->grantedPermissions);
    }

    void testChecksApiLevel()
    {
        const FilePath toolchain = FilePath::fromString(m_dir->path()).pathAppended("toolchain");
        QVERIFY(toolchain.ensureWritableDir());
        PackageTemplate packageTemplate;
        packageTemplate.apiVersion = 26;

        QVERIFY(toolchain.pathAppended("oh-uni-package.json")
                    .writeFileContents(R"({"apiVersion": "26"})"));
        QVERIFY(checkApiLevel(packageTemplate, toolchain));

        QVERIFY(toolchain.pathAppended("oh-uni-package.json")
                    .writeFileContents(R"({"apiVersion": "23"})"));
        const Result<> mismatch = checkApiLevel(packageTemplate, toolchain);
        QVERIFY(!mismatch);
        QVERIFY(mismatch.error().contains("API 26"));
        QVERIFY(mismatch.error().contains("API 23"));

        QVERIFY(toolchain.pathAppended("oh-uni-package.json").writeFileContents("{}"));
        const Result<> missing = checkApiLevel(packageTemplate, toolchain);
        QVERIFY(!missing);
        QVERIFY(missing.error().contains("no API level"));
    }

    void testSubstitutesPlaceholders()
    {
        QVERIFY(write("records/QtAppConstants.ts",
                      "APP_LIBRARY_NAME = 'libQtcHarmonyOsTemplate.so';"));
        QVERIFY(write("records/QAbility.ts",
                      "@normalized:N&&&entry/src/main/ets/qability/QAbility&\n"
                      "bundle org.qtproject.qtcreator.harmonyostemplate"));
        QVERIFY(write("resources/module/base/element/string.json",
                      R"({"string": [{"name": "app_name", "value": "QtcHarmonyOsTemplate"}]})"));
        QVERIFY(write("package/pack.info",
                      R"({"bundleName": "org.qtproject.qtcreator.harmonyostemplate"})"));
        const QByteArray image("\x89PNG QtcHarmonyOsTemplate", 25);
        QVERIFY(write("resources/app/base/media/app_icon.png", image));

        QVERIFY(write("records/Unlisted.ts", "'libQtcHarmonyOsTemplate.so'"));

        PackageTemplate packageTemplate = placeholders();
        packageTemplate.substitutedFiles = {"records/QtAppConstants.ts", "records/QAbility.ts",
                                            "resources/module/base/element/string.json",
                                            "package/pack.info"};
        QVERIFY(substitutePlaceholders(m_template, packageTemplate, newNames()));

        QCOMPARE(read("records/Unlisted.ts"), QByteArray("'libQtcHarmonyOsTemplate.so'"));
        QCOMPARE(read("records/QtAppConstants.ts"),
                 QByteArray("APP_LIBRARY_NAME = 'libhello.so';"));
        QCOMPARE(read("records/QAbility.ts"),
                 QByteArray("@normalized:N&&&entry/src/main/ets/qability/QAbility&\n"
                            "bundle com.example.hello"));
        QCOMPARE(read("resources/module/base/element/string.json"),
                 QByteArray(R"({"string": [{"name": "app_name", "value": "Hello"}]})"));
        QCOMPARE(read("package/pack.info"), QByteArray(R"({"bundleName": "com.example.hello"})"));
        QCOMPARE(read("resources/app/base/media/app_icon.png"), image);
    }

    void testSubstitutesNamesThatHoldPlaceholders()
    {
        QVERIFY(write("records/QtAppConstants.ts", "'libQtcHarmonyOsTemplate.so'"));
        PackageNames names = newNames();
        names.libraryName = "libQtcHarmonyOsTemplateDemo.so";

        PackageTemplate packageTemplate = placeholders();
        packageTemplate.substitutedFiles = {"records/QtAppConstants.ts"};

        QVERIFY(substitutePlaceholders(m_template, packageTemplate, names));
        QCOMPARE(read("records/QtAppConstants.ts"),
                 QByteArray("'libQtcHarmonyOsTemplateDemo.so'"));
    }

    void testRefusesMissingSubstitutedFile()
    {
        PackageTemplate packageTemplate = placeholders();
        packageTemplate.substitutedFiles = {"records/Missing.ts"};
        QVERIFY(!substitutePlaceholders(m_template, packageTemplate, newNames()));
    }

    void testRefusesLinks()
    {
        if (HostOsInfo::isWindowsHost())
            QSKIP("QFile::link makes a shortcut file on Windows, not a link");
        QVERIFY(write("records/QtAppConstants.ts", "'libQtcHarmonyOsTemplate.so'"));
        QVERIFY(checkNoLinks(m_template));
        const QStringList links{"records/escape", "records/.hidden", "records/dangling"};
        const QStringList targets{m_dir->path(), m_dir->path() + "/qt/harmonyos/template",
                                  m_dir->path() + "/missing"};
        for (qsizetype index = 0; index < links.size(); ++index) {
            const FilePath link = m_template.pathAppended(links.at(index));
            QVERIFY(QFile::link(targets.at(index), link.path()));
            const Result<> found = checkNoLinks(m_template);
            QVERIFY2(!found, qPrintable(links.at(index)));
            QVERIFY(found.error().contains(link.fileName()));
            QVERIFY(link.removeFile());
        }
    }

    void testPackageNames()
    {
        QVERIFY(checkPackageNames(newNames()));
        QVERIFY(checkPackageNames({"com.example.hello", "libhello-1.2_x+y.so", "hello-1.2"}));
        for (const QString &library :
             QStringList{"lib'x.so", "libx", "lib/../x.so", "lib\"x.so", ".so", "-x.so"})
            QVERIFY2(!checkPackageNames({"com.example.hello", library, "Hello"}),
                     qPrintable(library));
        for (const QString &application :
             QStringList{"a'b", "a\"b", "a/b", "a b", "", ".", "..", ".hidden", "name.", "-x"})
            QVERIFY2(!checkPackageNames({"com.example.hello", "libhello.so", application}),
                     qPrintable(application));
    }

    void testEnablesInstalledRun()
    {
        const InstalledRunTemplate installedRun = installedRunTemplate();
        const QString record = installedRun.record;
        QVERIFY(write(record, "startOutput(uri, 'KEY_MARKER');Number('UID_MARKER');"));
        QVERIFY(write("module.json", R"({"module":{"mainElement":"QAbility","abilities":[)"
                                     R"({"name":"OtherAbility"},{"name":"QAbility","skills":[{})"
                                     R"(]}],"requestPermissions":)"
                                     R"([{"name":"ohos.permission.INTERNET"}]}})"));
        const QString scheme = packageRunScheme("com.example.Hello");
        QVERIFY(scheme.startsWith("qtcreator-run-"));
        QVERIFY(scheme != packageRunScheme("com.example.hello"));
        QVERIFY(packageRunScheme("bad name").isEmpty());
        const QByteArray key = randomHex(installedRunKeyBytes);
        const Result<> enabled = enableInstalledRun(PackageLayout(m_template), installedRun,
                                                    scheme, key, 20010001);
        if (!enabled)
            QFAIL(qPrintable(enabled.error()));
        QCOMPARE(read(record), "startOutput(uri, '" + key + "');Number('20010001');");

        const QJsonObject module = QJsonDocument::fromJson(read("module.json"))
                                       .object().value("module").toObject();
        QCOMPARE(module.value("requestPermissions").toArray().size(), 1);
        const QJsonArray abilities = module.value("abilities").toArray();
        QVERIFY(!abilities.first().toObject().contains("skills"));
        const QJsonArray skills = abilities.last().toObject().value("skills").toArray();
        QCOMPARE(skills.size(), 2);
        QCOMPARE(skills.last().toObject().value("uris").toArray().first().toObject()
                     .value("scheme").toString(), scheme);
    }

    void testRefusesWrongLaunchMarkers()
    {
        const InstalledRunTemplate installedRun = installedRunTemplate();
        const QByteArray module = R"({"module":{"mainElement":"QAbility","abilities":[)"
                                  R"({"name":"QAbility"}]}})";
        const QByteArray key = randomHex(installedRunKeyBytes);
        const QByteArrayList sources{
            "Number('UID_MARKER');",
            "'KEY_MARKER''KEY_MARKER';Number('UID_MARKER');",
            "'KEY_MARKER';Number('UID_MARKER');Number('UID_MARKER');"};
        for (const QByteArray &source : sources) {
            QVERIFY(write(installedRun.record, source));
            QVERIFY(write("module.json", module));
            QVERIFY2(!enableInstalledRun(PackageLayout(m_template), installedRun, "scheme", key,
                                         20010001),
                     source.constData());
            QCOMPARE(read(installedRun.record), source);
        }
    }

    void testRefusesBadInstalledRunKey()
    {
        const InstalledRunTemplate installedRun = installedRunTemplate();
        const QByteArray source = "'KEY_MARKER';Number('UID_MARKER');";
        const QByteArray key = randomHex(installedRunKeyBytes);
        const QByteArrayList badKeys{{}, "k'ey\n", key.toUpper(), key.first(key.size() - 2)};
        for (const QByteArray &badKey : badKeys) {
            QVERIFY(write(installedRun.record, source));
            QVERIFY2(!enableInstalledRun(PackageLayout(m_template), installedRun, "scheme",
                                         badKey, 20010001),
                     badKey.constData());
            QCOMPARE(read(installedRun.record), source);
        }
    }

    void testRunInfoRoundTrip()
    {
        const QByteArray key = randomHex(installedRunKeyBytes);
        QCOMPARE(key.size(), installedRunKeyBytes * 2);
        const QByteArray contents = installedRunInfoContents("com.example.hello", key);
        const std::optional<InstalledRunInfo> info = parseInstalledRunInfo(contents);
        QVERIFY(info);
        QCOMPARE(info->bundleName, QString("com.example.hello"));
        QCOMPARE(info->key, key);
        QCOMPARE(info->scheme, packageRunScheme("com.example.hello"));
    }

    void testRefusesBadRunInfo()
    {
        const QByteArray key = randomHex(installedRunKeyBytes);
        QVERIFY(!parseInstalledRunInfo({}));
        QVERIFY(!parseInstalledRunInfo("com.example.hello\n" + key));
        QVERIFY(!parseInstalledRunInfo(installedRunInfoContents("bad name", key)));
        QVERIFY(!parseInstalledRunInfo(installedRunInfoContents("com.example.hello",
                                                                key.first(key.size() - 2))));
        QVERIFY(!parseInstalledRunInfo(installedRunInfoContents("com.example.hello",
                                                                key.toUpper())));
        QVERIFY(!parseInstalledRunInfo(installedRunInfoContents("com.example.hello",
                                                                QByteArray(key.size(), 'g'))));
    }

    void testRandomHexIsNotRepeated()
    {
        QVERIFY(randomHex(16) != randomHex(16));
        QCOMPARE(randomHex(0), QByteArray());
    }

    void testSha256Hex()
    {
        QCOMPARE(sha256Hex("abc"),
                 QByteArray("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    }

    void testDropsRequestedPermissions()
    {
        const QByteArray module = R"({"app": {"bundleName": "b"}, "module": {)"
                                  R"("requestPermissions": [)"
                                  R"({"name": "ohos.permission.GET_FILE_ICON"},)"
                                  R"({"usedScene": {"when": "always"},)"
                                  R"( "name": "ohos.permission.READ_PASTEBOARD"}]}})";
        QVERIFY(write("module.json", module));
        const FilePath file = m_template.pathAppended("module.json");

        const Result<QStringList> dropped = dropRequestedPermissions(
            file, {"ohos.permission.READ_PASTEBOARD", "ohos.permission.CAMERA"});
        if (!dropped)
            QFAIL(qPrintable(dropped.error()));
        QCOMPARE(*dropped, QStringList({"ohos.permission.READ_PASTEBOARD"}));
        QJsonParseError error;
        const QJsonObject object = QJsonDocument::fromJson(read("module.json"), &error).object();
        QCOMPARE(error.error, QJsonParseError::NoError);
        QCOMPARE(object.value("app").toObject().value("bundleName").toString(), QString("b"));
        const QJsonArray kept
            = object.value("module").toObject().value("requestPermissions").toArray();
        QCOMPARE(kept.size(), 1);
        QCOMPARE(kept.at(0).toObject().value("name").toString(),
                 QString("ohos.permission.GET_FILE_ICON"));

        const QByteArray before = read("module.json");
        QVERIFY(dropRequestedPermissions(file, {"ohos.permission.CAMERA"}));
        QCOMPARE(read("module.json"), before);
    }

    void testDeclaresExecutableBinary()
    {
        const QString server = "libs/arm64-v8a/libserver.so";
        const FilePath file = m_template.pathAppended("module.json");
        QVERIFY(write("module.json", R"({"app": {"bundleName": "b"}, "module": {"name": "e"}})"));
        QVERIFY(!declaresExecutableBinary(file, server));
        QVERIFY(declareExecutableBinary(file, server));
        QVERIFY(declaresExecutableBinary(file, server));
        QJsonParseError error;
        QJsonObject object = QJsonDocument::fromJson(read("module.json"), &error).object();
        QCOMPARE(error.error, QJsonParseError::NoError);
        QCOMPARE(object.value("app").toObject().value("bundleName").toString(), QString("b"));
        QCOMPARE(object.value("module").toObject().value("name").toString(), QString("e"));

        const QByteArray before = read("module.json");
        QVERIFY(declareExecutableBinary(file, server));
        QCOMPARE(read("module.json"), before);

        QVERIFY(write(
            "module.json",
            R"({"module": {"executableBinaryPaths": )"
            R"([{"path": "libs/arm64-v8a/libother.so"}]}})"));
        QVERIFY(declareExecutableBinary(file, server));
        object = QJsonDocument::fromJson(read("module.json"), &error).object();
        QCOMPARE(error.error, QJsonParseError::NoError);
        const QJsonArray binaries
            = object.value("module").toObject().value("executableBinaryPaths").toArray();
        QCOMPARE(binaries.size(), 2);
        QCOMPARE(
            binaries.at(0).toObject().value("path").toString(),
            QString("libs/arm64-v8a/libother.so"));
        QCOMPARE(binaries.at(1).toObject().value("path").toString(), server);

        QVERIFY(write("module.json", R"({"app": {}})"));
        QVERIFY(!declareExecutableBinary(file, server));
        QVERIFY(write("module.json", R"({"module": {},})"));
        QVERIFY(!declareExecutableBinary(file, server));
        QVERIFY(!declaresExecutableBinary(file, server));
    }

    void testAddsRequestedPermissions()
    {
        QVERIFY(write("module.json", R"({"app": {"bundleName": "b"}, "module": {)"
                                     R"("requestPermissions": [)"
                                     R"({"name": "ohos.permission.INTERNET"}]}})"));
        const FilePath file = m_template.pathAppended("module.json");

        QVERIFY(addRequestedPermissions(file, {"ohos.permission.GET_NETWORK_INFO",
                                               "ohos.permission.INTERNET",
                                               "ohos.permission.GET_NETWORK_INFO"}));
        const QJsonObject object = QJsonDocument::fromJson(read("module.json")).object();
        QCOMPARE(object.value("app").toObject().value("bundleName").toString(), QString("b"));
        QCOMPARE(permissionNames(
                     object.value("module").toObject().value("requestPermissions").toArray()),
                 QStringList({"ohos.permission.INTERNET", "ohos.permission.GET_NETWORK_INFO"}));

        const QByteArray before = read("module.json");
        QVERIFY(addRequestedPermissions(file, {"ohos.permission.GET_NETWORK_INFO"}));
        QCOMPARE(read("module.json"), before);
    }

    void testPermissionsToAdd()
    {
        QVERIFY(write("module.json", R"({"module": {"requestPermissions": [)"
                                     R"({"name": "ohos.permission.READ_PASTEBOARD"}]}})"));
        QVERIFY(write("settings.json", R"({"permissions": [)"
                                       R"({"name": "ohos.permission.READ_PASTEBOARD"},)"
                                       R"({"name": "ohos.permission.GET_NETWORK_INFO"},)"
                                       R"({"name": "ohos.permission.GET_NETWORK_INFO"}]})"));
        const FilePath settings = m_template.pathAppended("settings.json");
        PackageTemplate packageTemplate;
        packageTemplate.directory = m_template;
        packageTemplate.restrictedPermissions = {"ohos.permission.READ_PASTEBOARD"};
        packageTemplate.grantedPermissions = {"ohos.permission.GET_NETWORK_INFO"};

        QCOMPARE(permissionsToAdd(settings, packageTemplate).value_or(QStringList{"failed"}),
                 QStringList({"ohos.permission.GET_NETWORK_INFO"}));

        QVERIFY(write("settings.json", R"({"permissions": [)"
                                       R"({"name": "ohos.permission.GET_NETWORK_INFO"},)"
                                       R"({"name": "ohos.permission.GET_BUNDLE_INFO"}]})"));
        const Result<QStringList> restricted = permissionsToAdd(settings, packageTemplate);
        QVERIFY(!restricted);
        QVERIFY(restricted.error().contains("ohos.permission.GET_BUNDLE_INFO"));
        QVERIFY(!restricted.error().contains("ohos.permission.GET_NETWORK_INFO"));

        QVERIFY(write("settings.json", R"({"permissions": [)"
                                       R"({"name": "ohos.permission.GET_NETWORK_INFO"}]})"));
        QVERIFY(permissionsToAdd(settings, packageTemplate));
        packageTemplate.grantedPermissions.reset();
        const Result<QStringList> denied = permissionsToAdd(settings, packageTemplate);
        QVERIFY(!denied);
        QVERIFY(denied.error().contains("ohos.permission.GET_NETWORK_INFO"));
        QVERIFY(denied.error().contains("older Qt tools"));

        QVERIFY(write("settings.json", R"({"permissions": [)"
                                       R"({"name": "ohos.permission.READ_PASTEBOARD"}]})"));
        QCOMPARE(permissionsToAdd(settings, packageTemplate).value_or(QStringList{"failed"}),
                 QStringList());
    }

    void testBundleNames()
    {
        const auto valid = [](const QString &bundle) {
            return bool(checkPackageNames({bundle, "libhello.so", "Hello"}));
        };
        QVERIFY(valid("com.example.hello"));
        QVERIFY(valid("org.qtproject.qtcreator.harmonyostemplate"));
        const Result<> empty = checkPackageNames({"", "libhello.so", "Hello"});
        QVERIFY(!empty);
        QVERIFY(empty.error().contains("profile"));
        QVERIFY(!valid("com.ex"));
        QVERIFY(!valid("1com.example.hello"));
        QVERIFY(!valid("com.example/hello"));
        QVERIFY(!valid("com.example.\"hello"));
        QVERIFY(!valid(QString(129, 'a')));
    }

    void testPermissionsBeyondTemplate()
    {
        QVERIFY(write("module.json", R"({"module": {"requestPermissions": [)"
                                     R"({"name": "ohos.permission.READ_PASTEBOARD"},)"
                                     R"({"name": "ohos.permission.GET_FILE_ICON"}]}})"));
        QVERIFY(write("settings.json", R"({"permissions": [)"
                                       R"({"name": "ohos.permission.GET_FILE_ICON"},)"
                                       R"({"name": "ohos.permission.INTERNET"}]})"));
        const Result<QStringList> beyond
            = permissionsBeyondTemplate(m_template.pathAppended("settings.json"),
                                        m_template.pathAppended("module.json"));
        if (!beyond)
            QFAIL(qPrintable(beyond.error()));
        QCOMPARE(*beyond, QStringList({"ohos.permission.INTERNET"}));

        QVERIFY(write("settings.json", R"({"permissions": []})"));
        QCOMPARE(permissionsBeyondTemplate(m_template.pathAppended("settings.json"),
                                           m_template.pathAppended("module.json"))
                     .value_or(QStringList{"failed"}),
                 QStringList());
    }

    void testPackageContextInfo()
    {
        const PackageLayout layout(m_template);
        QVERIFY(write("package/pkgContextInfo.json",
                      R"({"entry":{"isSO":false,"packageName":"entry",)"
                      R"("entryPath":"src/main/"}})"));
        const Result<QByteArray> info
            = packageContextInfo(layout, {"libhello.so", "libQt6Core.so"});
        if (!info)
            QFAIL(qPrintable(info.error()));
        const QJsonObject object = QJsonDocument::fromJson(*info).object();
        QCOMPARE(object.keys(), QStringList({"entry", "libQt6Core.so", "libhello.so"}));
        QCOMPARE(object.value("entry").toObject().value("entryPath").toString(),
                 QString("src/main/"));
        const QJsonObject entry = object.value("libhello.so").toObject();
        QCOMPARE(entry.value("isSO").toBool(), true);
        QCOMPARE(entry.value("packageName").toString(), QString("libhello.so"));
        QCOMPARE(entry.value("bundleName").toString(), QString());

        QVERIFY(write("package/pkgContextInfo.json", "not json"));
        QVERIFY(!packageContextInfo(layout, {"libhello.so"}));
    }

    void testResourceConfig()
    {
        const PackageLayout layout(FilePath::fromString("/work"));
        const QJsonObject config
            = QJsonDocument::fromJson(resourceConfig(layout, "com.example.hello")).object();
        QCOMPARE(config.value("packageName").toString(), QString("com.example.hello"));
        QCOMPARE(config.value("configPath").toString(), QString("/work/module.json"));
        QCOMPARE(config.value("output").toString(), QString("/work/restool"));
        QCOMPARE(config.value("applicationResource").toString(),
                 QString("/work/resources/app"));
        QCOMPARE(config.value("moduleResources").toArray(),
                 QJsonArray({"/work/resources/module"}));
        QCOMPARE(config.value("ids").toString(), QString("/work/restool/ids_map"));
        QCOMPARE(config.value("definedIds").toString(), QString("/work/id_defined.json"));
        QCOMPARE(config.value("definedSysIds").toString(),
                 QString("/work/system_id_defined.json"));
    }

    void testCommandLines()
    {
        const PackageLayout layout(FilePath::fromString("/work"));
        QCOMPARE(es2abcCommand(FilePath::fromString("/bin/es2abc"), layout, 26).arguments(),
                 QString("--debug-info @filesInfo.txt --npm-module-entry-list npmEntries.txt "
                         "--merge-abc --target-api-version=26 "
                         "--output /work/package/ets/modules.abc"));
        QCOMPARE(restoolCommand(FilePath::fromString("/bin/restool"), layout).arguments(),
                 QString("-l /work/resConfig.json"));
        const QStringList pack
            = packCommand(FilePath::fromString("/bin/ohos_packing_tool"), layout,
                          FilePath::fromString("/out/hello-unsigned.hap"))
                  .splitArguments();
        QCOMPARE(pack.mid(0, 3), QStringList({"pack", "--mode", "hap"}));
        QCOMPARE(argumentAfter(pack, "--json-path"), QString("/work/restool/module.json"));
        QCOMPARE(argumentAfter(pack, "--index-path"), QString("/work/restool/resources.index"));
        QCOMPARE(argumentAfter(pack, "--ets-path"), QString("/work/package/ets"));
        QCOMPARE(argumentAfter(pack, "--lib-path"), QString("/work/libs"));
        QCOMPARE(argumentAfter(pack, "--pkg-context-path"),
                 QString("/work/package/pkgContextInfo.json"));
        QCOMPARE(argumentAfter(pack, "--out-path"), QString("/out/hello-unsigned.hap"));
    }

private:
    static constexpr char bundle[] = "org.qtproject.qtcreator.harmonyostemplate";
    static constexpr char library[] = "libQtcHarmonyOsTemplate.so";
    static constexpr char application[] = "QtcHarmonyOsTemplate";

    static InstalledRunTemplate installedRunTemplate()
    {
        return {"records/QAbility.ts", "KEY_MARKER", "UID_MARKER"};
    }

    static QJsonObject installedRunDescription()
    {
        const InstalledRunTemplate run = installedRunTemplate();
        return {{"record", run.record}, {"keyMarker", run.keyMarker}, {"uidMarker", run.uidMarker}};
    }

    static QByteArray description(const QString &buildMode)
    {
        return QJsonDocument(QJsonObject{
                                 {"bundleName", bundle},
                                 {"libraryName", library},
                                 {"applicationName", application},
                                 {"substitutedFiles", QJsonArray{"records/QtAppConstants.ts"}},
                                 {"restrictedPermissions",
                                  QJsonArray{"ohos.permission.READ_PASTEBOARD"}},
                                 {"grantedPermissions",
                                  QJsonArray{"ohos.permission.GET_NETWORK_INFO"}},
                                 {"sdkVersion", "26.0.0"},
                                 {"apiVersion", 26},
                                 {"buildMode", buildMode}})
            .toJson();
    }

    static PackageTemplate placeholders()
    {
        PackageTemplate packageTemplate;
        packageTemplate.bundleName = bundle;
        packageTemplate.libraryName = library;
        packageTemplate.applicationName = application;
        return packageTemplate;
    }

    static PackageNames newNames() { return {"com.example.hello", "libhello.so", "Hello"}; }

    static QString argumentAfter(const QStringList &arguments, const QString &option)
    {
        const qsizetype index = arguments.indexOf(option);
        return index >= 0 && index + 1 < arguments.size() ? arguments.at(index + 1) : QString();
    }

    bool write(const QString &relative, const QByteArray &contents)
    {
        const FilePath file = m_template.pathAppended(relative);
        return file.parentDir().ensureWritableDir() && file.writeFileContents(contents);
    }

    QByteArray read(const QString &relative) const
    {
        return m_template.pathAppended(relative).fileContents().value_or(QByteArray());
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    FilePath m_prefix;
    FilePath m_template;
};

QObject *createHarmonyOsPackagerTest()
{
    return new HarmonyOsPackagerTest;
}

#endif // WITH_TESTS

} // namespace HarmonyOs::Internal

#ifdef WITH_TESTS
#include "harmonyospackager.moc"
#endif
