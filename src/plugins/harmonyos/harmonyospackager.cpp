// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyospackager.h"

#include "harmonyostr.h"

#include <utils/algorithm.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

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

static bool isInside(const QString &relativePath)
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
    result.substitutedFiles = stringList(object->value("substitutedFiles"));
    result.restrictedPermissions = stringList(object->value("restrictedPermissions"));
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

static QStringList permissionNames(const QJsonArray &permissions)
{
    return Utils::transform<QStringList>(permissions, [](const QJsonValue &permission) {
        return permission.toObject().value("name").toString();
    });
}

Result<QStringList> permissionsBeyondTemplate(const FilePath &deploymentSettings,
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
Result<QStringList> dropRequestedPermissions(const FilePath &moduleJson,
                                             const QStringList &names)
{
    Result<QJsonObject> object = readJsonObject(moduleJson);
    if (!object)
        return ResultError(object.error());
    QJsonObject module = object->value("module").toObject();
    QJsonArray kept;
    QStringList dropped;
    for (const QJsonValue &permission : module.value("requestPermissions").toArray()) {
        const QString name = permission.toObject().value("name").toString();
        if (names.contains(name))
            dropped.append(name);
        else
            kept.append(permission);
    }
    if (dropped.isEmpty())
        return dropped;
    module.insert("requestPermissions", kept);
    object->insert("module", module);
    const Result<qint64> written = moduleJson.writeFileContents(QJsonDocument(*object).toJson());
    if (!written)
        return ResultError(written.error());
    return dropped;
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

    static QByteArray description(const QString &buildMode)
    {
        return QJsonDocument(QJsonObject{
                                 {"bundleName", bundle},
                                 {"libraryName", library},
                                 {"applicationName", application},
                                 {"substitutedFiles", QJsonArray{"records/QtAppConstants.ts"}},
                                 {"restrictedPermissions",
                                  QJsonArray{"ohos.permission.READ_PASTEBOARD"}},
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
