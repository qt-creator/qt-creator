// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyossettings.h"

#include "harmonyosconfigurations.h"
#include "harmonyosconstants.h"
#include "harmonyosrunconfiguration.h"
#include "harmonyossdk.h"
#include "harmonyostr.h"

#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/icore.h>

#include <extensionsystem/pluginmanager.h>

#include <projectexplorer/kitaspect.h>
#include <projectexplorer/projectexplorerconstants.h>

#include <qtsupport/qtversionfactory.h>
#include <qtsupport/qtversionmanager.h>

#include <QtTaskTree/QNetworkReplyWrapper>
#include <QtTaskTree/qtasktree.h>

#include <updateinfo/updateinfoservice.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/elfreader.h>
#include <utils/fileutils.h>
#include <utils/hostosinfo.h>
#include <utils/infolabel.h>
#include <utils/layoutbuilder.h>
#include <utils/networkaccessmanager.h>
#include <utils/pathchooser.h>
#include <utils/qtcassert.h>
#include <utils/temporarydirectory.h>
#include <utils/unarchiver.h>
#include <utils/widgets.h>

#include <QCryptographicHash>
#include <QFile>
#include <QLabel>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QtEndian>

#include <algorithm>

#ifdef WITH_TESTS
#include <QLibraryInfo>
#include <QTest>
#endif

using namespace Utils;

namespace HarmonyOs::Internal {

bool isRunWithoutInstalling()
{
    return !HostOsInfo::isHarmonyHost() && settings().runWithoutInstalling();
}

HarmonyOsSettings &settings()
{
    static HarmonyOsSettings theSettings;
    return theSettings;
}

// SDK download

static QString downloadTitle()
{
    return Tr::tr("Download HarmonyOS SDK");
}

static void reportDownloadError(const QString &error, const QString &title = downloadTitle())
{
    QMessageBox::warning(Core::ICore::dialogParent(), title, error);
}

static void verifyArchive(QPromise<Result<>> &promise, const FilePath &archive,
                          const QByteArray &checksum, QCryptographicHash::Algorithm algorithm)
{
    QFile file(archive.toFSPathString());
    QCryptographicHash hash(algorithm);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file)) {
        promise.addResult(ResultError(Tr::tr("Cannot read \"%1\": %2.")
                                          .arg(archive.toUserOutput(), file.errorString())));
        return;
    }
    if (hash.result() != checksum) {
        promise.addResult(ResultError(
            Tr::tr("The checksum of the downloaded archive is not the published one.")));
        return;
    }
    promise.addResult(ResultOk);
}

// Gigabytes neither fit the progress dialog's int range nor memory, so the dialog counts
// megabytes and the reply is drained into the file as it arrives.
static constexpr qint64 megaByte = 1024 * 1024;

static void setupDownload(QtTaskTree::QNetworkReplyWrapper &query, const QUrl &url,
                          QProgressDialog *progressDialog, QFile *file,
                          const std::function<void(const QString &)> &report)
{
    using namespace QtTaskTree;

    query.setRequest(QNetworkRequest(url));
    query.setNetworkAccessManager(NetworkAccessManager::instance());

    QObject::connect(&query, &QNetworkReplyWrapper::downloadProgress, progressDialog,
                     [progressDialog](qint64 received, qint64 total) {
        progressDialog->setRange(0, total / megaByte);
        progressDialog->setValue(received / megaByte);
    });
    QObject::connect(&query, &QNetworkReplyWrapper::started, &query, [file, queryPtr = &query] {
        QNetworkReply *reply = queryPtr->reply();
        QObject::connect(reply, &QNetworkReply::readyRead, reply, [file, reply] {
            if (file->write(reply->readAll()) < 0)
                reply->abort();
        });
    });
#if QT_CONFIG(ssl)
    QObject::connect(&query, &QNetworkReplyWrapper::sslErrors, &query,
                     [report, queryPtr = &query](const QList<QSslError> &errors) {
        report(Tr::tr("The download was canceled: %1").arg(errors.constFirst().errorString()));
        queryPtr->reply()->abort();
    });
#endif
}

// Installs the components of the public OpenHarmony SDK that Qt Creator reads into sdkPath.
// The archive they come in holds one directory per host and one zip per component in it,
// and is a few gigabytes, so it is streamed to disk and only the wanted zips are unpacked
// out of it.
static QtTaskTree::GroupItem downloadSdkRecipe(const FilePath &sdkPath)
{
    using namespace QtTaskTree;

    struct DownloadStorage
    {
        DownloadStorage()
        {
            progressDialog.reset(createProgressDialog(0, downloadTitle(),
                                                      Tr::tr("Downloading the SDK...")));
        }
        std::unique_ptr<QProgressDialog> progressDialog;
        std::unique_ptr<QFile> file;
        FilePath archive;
        QByteArray sha256;
        QMap<QString, FilePath> components;
    };

    const Storage<DownloadStorage> storage;
    const Sdk::PublicSdk sdk = Sdk::publicSdk();
    const QStringList wanted = Sdk::publicSdkComponents();
    const FilePath workPath = sdkPath / "download";

    const auto onSetup = [storage, sdk, workPath] {
        if (sdk.url.isEmpty()) {
            reportDownloadError(Tr::tr("The public OpenHarmony SDK is published for Linux, "
                                       "Windows and macOS only."));
            return SetupResult::StopWithError;
        }
        if (const Result<> writable = workPath.ensureWritableDir(); !writable) {
            reportDownloadError(writable.error());
            return SetupResult::StopWithError;
        }
        storage->archive = workPath / sdk.url.fileName();
        storage->file.reset(new QFile(storage->archive.toFSPathString()));
        if (!storage->file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            reportDownloadError(Tr::tr("Cannot write \"%1\": %2.")
                                    .arg(storage->archive.toUserOutput(),
                                         storage->file->errorString()));
            return SetupResult::StopWithError;
        }
        return SetupResult::Continue;
    };

    const auto onReplyDone = [](const QNetworkReplyWrapper &query, DoneWith result) {
        QNetworkReply *reply = query.reply();
        QTC_ASSERT(reply, return false);
        if (result == DoneWith::Success)
            return true;
        if (result == DoneWith::Error) {
            reportDownloadError(Tr::tr("Downloading \"%1\" failed: %2.")
                                    .arg(reply->url().toString(), reply->errorString()));
        }
        return false;
    };

    const auto onChecksumSetup = [sdk](QNetworkReplyWrapper &query) {
        query.setRequest(QNetworkRequest(QUrl(sdk.url.toString() + ".sha256")));
        query.setNetworkAccessManager(NetworkAccessManager::instance());
    };
    const auto onChecksumDone = [storage, onReplyDone](const QNetworkReplyWrapper &query,
                                                       DoneWith result) {
        if (!onReplyDone(query, result))
            return DoneResult::Error;
        const QByteArray published = query.reply()->readAll().simplified();
        storage->sha256 = QByteArray::fromHex(published.split(' ').constFirst());
        if (storage->sha256.size()
            != QCryptographicHash::hashLength(QCryptographicHash::Sha256)) {
            reportDownloadError(Tr::tr("Cannot read the published checksum of the SDK archive."));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onDownloadSetup = [storage, sdk](QNetworkReplyWrapper &query) {
        setupDownload(query, sdk.url, storage->progressDialog.get(), storage->file.get(),
                      [](const QString &error) { reportDownloadError(error); });
    };
    const auto onDownloadDone = [storage, onReplyDone](const QNetworkReplyWrapper &query,
                                                       DoneWith result) {
        const bool written = storage->file->flush();
        storage->file->close();
        if (!onReplyDone(query, result))
            return DoneResult::Error;
        if (!written) {
            reportDownloadError(Tr::tr("Cannot write \"%1\": %2.")
                                    .arg(storage->archive.toUserOutput(),
                                         storage->file->errorString()));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onVerifySetup = [storage](Async<Result<>> &async) {
        storage->progressDialog->setRange(0, 0);
        storage->progressDialog->setLabelText(Tr::tr("Verifying the downloaded archive..."));
        async.setConcurrentCallData(verifyArchive, storage->archive, storage->sha256,
                                    QCryptographicHash::Sha256);
    };
    const auto onVerifyDone = [](const Async<Result<>> &async, DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        if (!async.isResultAvailable()) {
            reportDownloadError(Tr::tr("Verifying the downloaded archive failed."));
            return DoneResult::Error;
        }
        if (const Result<> verified = async.result(); !verified) {
            reportDownloadError(verified.error());
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onSelectSetup = [storage, sdk, wanted, workPath](Unarchiver &task) {
        storage->progressDialog->setRange(0, 0);
        storage->progressDialog->setLabelText(Tr::tr("Reading the archive..."));
        task.setArchive(storage->archive);
        task.setDestination(workPath);
        // Where the host directory sits inside the archive differs between SDK versions,
        // so the entries are matched by name rather than by depth.
        const QRegularExpression pattern("(?:^|/)" + QRegularExpression::escape(sdk.hostDirectory)
                                         + "/(\\w+)-[^/]*\\.zip$");
        // The filter runs in the unarchiver's thread, which cannot reach the storage, and
        // nothing on this thread reads the components before the unarchiver is done.
        QMap<QString, FilePath> * const components = &storage->components;
        task.setFilter([components, wanted, workPath, pattern](const QString &entry) {
            const QRegularExpressionMatch match = pattern.match(entry);
            if (!match.hasMatch() || !wanted.contains(match.captured(1)))
                return false;
            components->insert(match.captured(1), workPath.resolvePath(entry));
            return true;
        });
    };
    const auto onSelectDone = [storage, wanted](const Unarchiver &task, DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        if (const Result<> unpacked = task.result(); !unpacked) {
            reportDownloadError(Tr::tr("Unpacking the archive failed: %1").arg(unpacked.error()));
            return DoneResult::Error;
        }
        const QStringList missing = Utils::filtered(wanted, [storage](const QString &name) {
            return !storage->components.contains(name);
        });
        if (!missing.isEmpty()) {
            reportDownloadError(Tr::tr("The archive holds no %1 for this computer.")
                                    .arg(missing.join(", ")));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    // Which components there are is known only once the archive has been read, so the loop
    // asks the storage how far to go instead of iterating a list captured here.
    const UntilIterator componentIterator([storage](qsizetype iteration) {
        return iteration < storage->components.size();
    });

    const auto onComponentSetup = [storage, sdkPath, componentIterator](Unarchiver &task) {
        const FilePath component = storage->components.values().at(componentIterator.iteration());
        storage->progressDialog->setLabelText(Tr::tr("Unpacking %1...").arg(component.fileName()));
        task.setArchive(component);
        task.setDestination(sdkPath);
    };
    const auto onComponentDone = [](const Unarchiver &task, DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        if (const Result<> unpacked = task.result(); !unpacked) {
            reportDownloadError(Tr::tr("Unpacking a component failed: %1").arg(unpacked.error()));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onCancel = [storage] {
        return makeObjectSignal(storage->progressDialog.get(), &QProgressDialog::canceled);
    };

    return Group {
        storage,
        Group {
            onGroupSetup(onSetup),
            QNetworkReplyWrapperTask(onChecksumSetup, onChecksumDone),
            QNetworkReplyWrapperTask(onDownloadSetup, onDownloadDone),
            AsyncTask<Result<>>(onVerifySetup, onVerifyDone),
            UnarchiverTask(onSelectSetup, onSelectDone),
            For (componentIterator) >> Do {
                UnarchiverTask(onComponentSetup, onComponentDone),
            },
        }.withCancel(onCancel),
        onGroupDone([workPath] { workPath.removeRecursively(); }),
    };
}

// Qt installation

// Qt for HarmonyOS comes from the Qt installer, so installing one means driving the
// maintenance tool, which the updateinfo plugin owns. Taking its service out of the
// object pool keeps that a run-time rather than a build-time dependency, and leaves
// the tool's own location to the only place that knows it.
static UpdateInfo::Service *installerService()
{
    return ExtensionSystem::PluginManager::getObject<UpdateInfo::Service>();
}

// The packages the installer publishes Qt for HarmonyOS as, e.g.
// "qt.qt6.6120.harmonyos_arm64_v8a".
static QString qtPackageFilter()
{
    return "qt\\.qt6\\..*harmonyos.*";
}

static QtSupport::QtVersions harmonyOsQtVersions()
{
    return QtSupport::QtVersionManager::versions([](const QtSupport::QtVersion *version) {
        return version->type() == QLatin1String(Constants::HARMONYOS_QT_TYPE);
    });
}

struct ScanResult
{
    QtSupport::QtVersions added;
    // Registered, but not as a Qt for HarmonyOS, which is what the installer's own
    // registration leaves behind: it names no device type, so nothing builds a
    // HarmonyOS kit from such a Qt.
    QtSupport::QtVersions mistyped;
};

// A Qt whose qmake runs describes itself best, but one that was downloaded for the device
// Qt Creator itself runs on has a qmake that cannot run here, and then its files have to do.
static QtSupport::QtVersion *createQtVersion(const FilePath &prefix, const FilePath &qmake)
{
    const ProjectExplorer::DetectionSource source = ProjectExplorer::DetectionSource::FromSystem;
    QtSupport::QtVersion *version = qmake.isExecutableFile()
        ? QtSupport::QtVersionFactory::createQtVersionFromQMakePath(qmake, source)
        : nullptr;
    if (version && !version->isValid()) {
        delete version;
        version = nullptr;
    }
    if (!version)
        version = QtSupport::QtVersionFactory::createQtVersionFromPrefix(prefix, source);
    if (version && !version->isValid()) {
        delete version;
        return nullptr;
    }
    return version;
}

static FilePath qmakeIn(const FilePath &prefix)
{
    return (prefix / "bin" / "qmake").withExecutableSuffix();
}

static QtSupport::QtVersion *registeredQtVersion(const FilePath &prefix)
{
    return QtSupport::QtVersionManager::version(
        [qmake = qmakeIn(prefix), &prefix](const QtSupport::QtVersion *version) {
            return version->qmakeFilePath() == qmake || version->qtFilePath() == prefix;
        });
}

static void registerQtVersion(const FilePath &prefix, ScanResult *result)
{
    if (QtSupport::QtVersion *known = registeredQtVersion(prefix)) {
        if (known->type() != QLatin1String(Constants::HARMONYOS_QT_TYPE))
            result->mistyped.append(known);
        return;
    }
    QtSupport::QtVersion *version = createQtVersion(prefix, qmakeIn(prefix));
    if (!version)
        return;
    QtSupport::QtVersionManager::addVersion(version);
    result->added.append(version);
}

// Registers the Qt for HarmonyOS installations in root that are not known here yet.
static ScanResult registerQtVersions(const FilePath &root)
{
    ScanResult result;
    const DirFilterFlags dirs = DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot;
    for (const FilePath &versionDir : root.dirEntries({{"*"}, dirs})) {
        for (const FilePath &prefix : versionDir.dirEntries({{"harmonyos*"}, dirs})) {
            registerQtVersion(prefix, &result);
        }
    }
    return result;
}

static QString versionNames(const QtSupport::QtVersions &versions)
{
    return Utils::transform<QStringList>(versions,
        [](const QtSupport::QtVersion *version) { return version->displayName(); }).join(", ");
}

// Qt repository download

static QString qtDownloadTitle()
{
    return Tr::tr("Download Qt for HarmonyOS");
}

// Where a Qt Creator that has no maintenance tool puts a downloaded Qt: beside its own
// settings, the one directory it is sure to be allowed to write to.
static FilePath downloadedQtRoot()
{
    return Core::ICore::userResourcePath("harmonyos/qt");
}

// The configuration a Qt package carries names host paths of the machine it was built on,
// which the Qt installer replaces on installation. A downloaded Qt is used on the device it
// was built for, so it is its own host.
static Result<> makeSelfHosted(const FilePath &prefix)
{
    const FilePath conf = prefix / "bin" / "target_qt.conf";
    if (!conf.exists())
        return ResultOk;
    const Result<QByteArray> contents = conf.fileContents();
    if (!contents)
        return ResultError(contents.error());
    QByteArrayList lines = contents->split('\n');
    for (QByteArray &line : lines) {
        if (line.startsWith("HostPrefix="))
            line = "HostPrefix=../";
        else if (line.startsWith("HostData="))
            line = "HostData=.";
    }
    if (const Result<qint64> written = conf.writeFileContents(lines.join('\n')); !written)
        return ResultError(written.error());
    return ResultOk;
}

// What a download put into a prefix, as one "<package> <version>" line per package, so
// that asking for a package that is there already costs nothing.
static FilePath packagesRecord(const FilePath &prefix)
{
    return prefix / "qtcreator-packages.txt";
}

static bool isInstalled(const FilePath &prefix, const Sdk::QtPackage &package)
{
    const QByteArray contents = packagesRecord(prefix).fileContents().value_or(QByteArray());
    return contents.split('\n').contains((package.name + ' ' + package.version).toUtf8());
}

static Result<> recordInstalled(const FilePath &prefix, const Sdk::QtPackage &package)
{
    const FilePath record = packagesRecord(prefix);
    const QByteArray name = package.name.toUtf8() + ' ';
    QByteArrayList lines = Utils::filtered(
        record.fileContents().value_or(QByteArray()).split('\n'),
        [name](const QByteArray &line) { return !line.isEmpty() && !line.startsWith(name); });
    lines.append(name + package.version.toUtf8());
    if (const Result<qint64> written = record.writeFileContents(lines.join('\n') + '\n');
        !written) {
        return ResultError(written.error());
    }
    return ResultOk;
}

// Installs the newest Qt for HarmonyOS a repository offers into "<root>/<version>/<target>",
// which is the layout the Qt installer produces as well, and then the documentation of its
// QML types. A repository is plain files over HTTP, so this way needs no installer.
// Whatever goes wrong with the documentation is passed to reportDocumentationError rather
// than stopping the installation.
static QtTaskTree::GroupItem downloadQtRecipe(
    const QUrl &repository,
    const FilePath &root,
    const std::function<void(const QString &)> &reportDocumentationError)
{
    using namespace QtTaskTree;

    struct QtDownloadStorage
    {
        QtDownloadStorage()
        {
            progressDialog.reset(createProgressDialog(0, qtDownloadTitle(),
                                                      Tr::tr("Reading the repository...")));
        }
        std::unique_ptr<QProgressDialog> progressDialog;
        std::unique_ptr<QFile> file;
        Sdk::QtPackage qt;
        FilePath prefix;
        // The Qt, and then its documentation, with where they come from and go to.
        QUrl repository;
        Sdk::QtPackage package;
        FilePath destination;
        Unarchiver::Filter filter;
        bool documentation = false;
        FilePath archive;
        QByteArray sha1;
    };

    const Storage<QtDownloadStorage> storage;
    const FilePath workPath = root / "download";

    const auto report = [storage, reportDocumentationError](const QString &error) {
        if (storage->documentation)
            reportDocumentationError(error);
        else
            reportDownloadError(error, qtDownloadTitle());
    };

    const auto onSetup = [workPath] {
        // Archives that an interrupted installation left would count against the free disk
        // space.
        workPath.removeRecursively();
        if (const Result<> writable = workPath.ensureWritableDir(); !writable) {
            reportDownloadError(writable.error(), qtDownloadTitle());
            return SetupResult::StopWithError;
        }
        return SetupResult::Continue;
    };

    const auto onReplyDone = [report](const QNetworkReplyWrapper &query, DoneWith result) {
        QNetworkReply *reply = query.reply();
        QTC_ASSERT(reply, return false);
        if (result == DoneWith::Success)
            return true;
        if (result == DoneWith::Error) {
            report(Tr::tr("Downloading \"%1\" failed: %2.")
                       .arg(reply->url().toString(), reply->errorString()));
        }
        return false;
    };

    const auto onUpdatesSetup = [repository](QNetworkReplyWrapper &query) {
        query.setRequest(QNetworkRequest(Sdk::updatesXmlUrl(repository)));
        query.setNetworkAccessManager(NetworkAccessManager::instance());
    };
    const auto onUpdatesDone = [storage, onReplyDone, repository, root](
                                   const QNetworkReplyWrapper &query, DoneWith result) {
        if (!onReplyDone(query, result))
            return DoneResult::Error;
        const QList<Sdk::QtPackage> packages = Sdk::harmonyOsQtPackages(query.reply()->readAll());
        if (packages.isEmpty()) {
            reportDownloadError(Tr::tr("This repository publishes no Qt for HarmonyOS."),
                                qtDownloadTitle());
            return DoneResult::Error;
        }
        storage->qt = packages.constFirst();
        // The archives of a Qt package carry the contents of the installation itself, so
        // they unpack into the prefix rather than into the root.
        storage->prefix = root / storage->qt.qtVersion() / storage->qt.target();
        storage->repository = repository;
        if (!isInstalled(storage->prefix, storage->qt))
            storage->package = storage->qt;
        storage->destination = storage->prefix;
        return DoneResult::Success;
    };

    // What an earlier installation or an interrupted one left in the prefix gets unpacked
    // over, so it does not count against the free disk space. The documentation is small,
    // and a Qt works without it, so it is not checked.
    const auto onMeasureSetup = [storage](Async<Result<qint64>> &async) {
        if (storage->package.archives.isEmpty())
            return SetupResult::StopWithSuccess;
        storage->progressDialog->setLabelText(Tr::tr("Checking the free disk space..."));
        async.setConcurrentCallData(Sdk::directorySize, storage->prefix);
        return SetupResult::Continue;
    };
    const auto onMeasureDone = [storage, root](const Async<Result<qint64>> &async,
                                               DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        const qint64 installedBytes = async.isResultAvailable() ? async.result().value_or(0) : 0;
        if (const Result<> space = Sdk::checkDiskSpace(storage->qt, root.bytesAvailable(),
                                                       installedBytes);
            !space) {
            reportDownloadError(space.error(), qtDownloadTitle());
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    // Without the documentation the Qt works, but hovering QML shows nothing.
    const auto onDocsUpdatesSetup = [storage, repository](QNetworkReplyWrapper &query) {
        storage->documentation = true;
        storage->package = {};
        storage->repository = Sdk::documentationRepository(repository, storage->qt);
        if (storage->repository.isEmpty())
            return SetupResult::StopWithSuccess;
        storage->progressDialog->setLabelText(Tr::tr("Reading the documentation repository..."));
        query.setRequest(QNetworkRequest(Sdk::updatesXmlUrl(storage->repository)));
        query.setNetworkAccessManager(NetworkAccessManager::instance());
        return SetupResult::Continue;
    };
    const auto onDocsUpdatesDone = [storage, onReplyDone](const QNetworkReplyWrapper &query,
                                                          DoneWith result) {
        if (!onReplyDone(query, result))
            return DoneResult::Error;
        const std::optional<Sdk::QtPackage> docs
            = Sdk::qmlDocumentationPackage(query.reply()->readAll(), storage->qt);
        if (!docs || isInstalled(storage->prefix, *docs))
            return DoneResult::Success;
        storage->package = *docs;
        storage->destination = storage->prefix / "doc";
        // The archives hold the documentation as HTML as well, which Qt Creator does
        // not read.
        storage->filter = [](const QString &entry) {
            return !entry.contains('/') && entry.endsWith(".qch");
        };
        return DoneResult::Success;
    };

    // How many archives a package has is known only once the repository has been read.
    const UntilIterator archiveIterator([storage](qsizetype iteration) {
        return iteration < storage->package.archives.size();
    });
    const auto currentArchive = [storage, archiveIterator] {
        return storage->package.archives.at(archiveIterator.iteration());
    };

    const auto onArchiveSetup = [storage, workPath, currentArchive, report] {
        storage->archive = workPath / currentArchive();
        storage->file.reset(new QFile(storage->archive.toFSPathString()));
        if (!storage->file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            report(Tr::tr("Cannot write \"%1\": %2.")
                       .arg(storage->archive.toUserOutput(), storage->file->errorString()));
            return SetupResult::StopWithError;
        }
        return SetupResult::Continue;
    };

    const auto onChecksumSetup = [storage, currentArchive](QNetworkReplyWrapper &query) {
        storage->progressDialog->setRange(0, 0);
        storage->progressDialog->setLabelText(Tr::tr("Downloading %1...").arg(currentArchive()));
        const QUrl archive = Sdk::archiveUrl(storage->repository, storage->package,
                                             currentArchive());
        query.setRequest(QNetworkRequest(QUrl(archive.toString() + ".sha1")));
        query.setNetworkAccessManager(NetworkAccessManager::instance());
    };
    const auto onChecksumDone = [storage, onReplyDone, report](const QNetworkReplyWrapper &query,
                                                               DoneWith result) {
        if (!onReplyDone(query, result))
            return DoneResult::Error;
        const QByteArray published = query.reply()->readAll().simplified();
        storage->sha1 = QByteArray::fromHex(published.split(' ').constFirst());
        if (storage->sha1.size() != QCryptographicHash::hashLength(QCryptographicHash::Sha1)) {
            report(Tr::tr("Cannot read the published checksum: \"%1\".")
                       .arg(storage->archive.fileName()));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onDownloadSetup = [storage, currentArchive, report](QNetworkReplyWrapper &query) {
        setupDownload(query,
                      Sdk::archiveUrl(storage->repository, storage->package, currentArchive()),
                      storage->progressDialog.get(), storage->file.get(), report);
    };
    const auto onDownloadDone = [storage, onReplyDone, report](const QNetworkReplyWrapper &query,
                                                               DoneWith result) {
        const bool written = storage->file->flush();
        storage->file->close();
        if (!onReplyDone(query, result))
            return DoneResult::Error;
        if (!written) {
            report(Tr::tr("Cannot write \"%1\": %2.")
                       .arg(storage->archive.toUserOutput(), storage->file->errorString()));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onVerifySetup = [storage](Async<Result<>> &async) {
        storage->progressDialog->setRange(0, 0);
        storage->progressDialog->setLabelText(
            Tr::tr("Verifying %1...").arg(storage->archive.fileName()));
        async.setConcurrentCallData(verifyArchive, storage->archive, storage->sha1,
                                    QCryptographicHash::Sha1);
    };
    const auto onVerifyDone = [report](const Async<Result<>> &async, DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        if (!async.isResultAvailable()) {
            report(Tr::tr("Verifying the downloaded archive failed."));
            return DoneResult::Error;
        }
        if (const Result<> verified = async.result(); !verified) {
            report(verified.error());
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onUnpackSetup = [storage](Unarchiver &task) {
        storage->progressDialog->setLabelText(
            Tr::tr("Unpacking %1...").arg(storage->archive.fileName()));
        task.setArchive(storage->archive);
        task.setDestination(storage->destination);
        if (storage->filter)
            task.setFilter(storage->filter);
    };
    const auto onUnpackDone = [storage, report](const Unarchiver &task, DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        if (const Result<> unpacked = task.result(); !unpacked) {
            report(Tr::tr("Unpacking \"%1\" failed: %2.")
                       .arg(storage->archive.fileName(), unpacked.error()));
            return DoneResult::Error;
        }
        // A Qt is gigabytes in a dozen archives, so an unpacked one goes away at once
        // rather than at the end.
        storage->archive.removeFile();
        return DoneResult::Success;
    };

    // Run once all archives of the package are unpacked.
    const auto onRecord = [storage, report] {
        if (storage->package.archives.isEmpty())
            return DoneResult::Success;
        if (const Result<> recorded = recordInstalled(storage->prefix, storage->package);
            !recorded) {
            report(recorded.error());
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onConfigure = [storage] {
        if (const Result<> configured = makeSelfHosted(storage->prefix); !configured) {
            reportDownloadError(configured.error(), qtDownloadTitle());
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    // A Qt version registers its documentation when it is added, so one that is registered
    // already does not notice documentation that arrives later.
    const auto onRegisterDocumentation = [storage] {
        if (storage->package.archives.isEmpty())
            return;
        const FilePath prefix = storage->prefix;
        QtSupport::QtVersionManager::updateDocumentation(QtSupport::QtVersionManager::versions(
            [prefix](const QtSupport::QtVersion *version) {
                return version->prefix() == prefix;
            }));
    };

    const auto onCancel = [storage] {
        return makeObjectSignal(storage->progressDialog.get(), &QProgressDialog::canceled);
    };

    const auto archives = [=] {
        return For (archiveIterator) >> Do {
            Group {
                onGroupSetup(onArchiveSetup),
                QNetworkReplyWrapperTask(onChecksumSetup, onChecksumDone),
                QNetworkReplyWrapperTask(onDownloadSetup, onDownloadDone),
                AsyncTask<Result<>>(onVerifySetup, onVerifyDone),
                UnarchiverTask(onUnpackSetup, onUnpackDone),
            },
        };
    };

    return Group {
        storage,
        Group {
            onGroupSetup(onSetup),
            QNetworkReplyWrapperTask(onUpdatesSetup, onUpdatesDone),
            AsyncTask<Result<qint64>>(onMeasureSetup, onMeasureDone),
            archives(),
            QSyncTask(onConfigure),
            QSyncTask(onRecord),
        }.withCancel(onCancel),
        // A Qt without its documentation is still worth having, also when the
        // documentation is what was canceled.
        Group {
            finishAllAndSuccess,
            Group {
                QNetworkReplyWrapperTask(onDocsUpdatesSetup, onDocsUpdatesDone),
                archives(),
                QSyncTask(onRecord),
                QSyncTask(onRegisterDocumentation),
            }.withCancel(onCancel),
        },
        onGroupDone([workPath] { workPath.removeRecursively(); }),
    };
}

// Qt tools

static QString qtToolsTitle()
{
    return Tr::tr("Add Qt Tools");
}

// The record of the qtbase commit in an archive of build_qt_tools.py.
static const char qtToolsRecord[] = "sha1s-tools.txt";

// The qtbase commit a Qt was built from, as its software bill of materials names it.
static QString qtbaseCommit(const QtSupport::QtVersion *version)
{
    const FilePath sbom = version->prefix() / "sbom"
                          / QString("qtbase-%1.spdx").arg(version->qtVersionString());
    const Result<QByteArray> contents = sbom.fileContents();
    if (!contents)
        return {};
    static const QRegularExpression location("qtbase\\.git@([0-9a-f]{40})");
    return location.match(QString::fromUtf8(*contents)).captured(1);
}

static const char toolsQtCore[] = "libexec/lib/libQt6Core.so";

class DynamicSymbols
{
public:
    QSet<QByteArray> defined;
    QSet<QByteArray> undefined;
};

static Result<DynamicSymbols> readDynamicSymbols(const FilePath &library)
{
    ElfReader reader(library);
    const ElfData headers = reader.readHeaders();
    if (!reader.errorString().isEmpty())
        return ResultError(reader.errorString());
    if (headers.elfclass != Elf_ELFCLASS64 || headers.endian != Elf_ELFDATA2LSB) {
        return ResultError(Tr::tr("\"%1\" is not a 64-bit little-endian ELF file.")
                               .arg(library.toUserOutput()));
    }
    const std::unique_ptr<ElfMapper> symbolTable = reader.readSection(".dynsym");
    const std::unique_ptr<ElfMapper> stringTable = reader.readSection(".dynstr");
    if (!symbolTable || !stringTable) {
        return ResultError(Tr::tr("\"%1\" has no readable dynamic symbol table.")
                               .arg(library.toUserOutput()));
    }

    constexpr quint64 symbolSize = 24;
    constexpr quint64 firstSymbol = 1;
    constexpr int otherOffset = 5;
    constexpr int sectionIndexOffset = 6;
    constexpr quint8 visibilityMask = 0x3;
    constexpr quint8 hiddenVisibility = 2;
    constexpr quint32 noName = 0;
    constexpr quint16 undefinedSection = 0;
    const char *const strings = stringTable->start;
    const quint64 stringsSize = stringTable->fdlen;
    DynamicSymbols symbols;
    for (quint64 offset = firstSymbol * symbolSize; offset + symbolSize <= symbolTable->fdlen;
         offset += symbolSize) {
        const char *const symbol = symbolTable->start + offset;
        const quint32 name = qFromLittleEndian<quint32>(symbol);
        const quint8 visibility = quint8(symbol[otherOffset]) & visibilityMask;
        const quint16 section = qFromLittleEndian<quint16>(symbol + sectionIndexOffset);
        if (name == noName || name >= stringsSize || visibility == hiddenVisibility)
            continue;
        const QByteArray symbolName(strings + name, qstrnlen(strings + name, stringsSize - name));
        (section == undefinedSection ? symbols.undefined : symbols.defined).insert(symbolName);
    }
    return symbols;
}

static QStringList toolDirectories()
{
    return {"libexec", "bin"};
}

static bool isToolLibrary(const QString &entry)
{
    const qsizetype slash = entry.indexOf('/');
    return toolDirectories().contains(entry.left(slash)) && entry.indexOf('/', slash + 1) < 0
           && entry.endsWith(".so");
}

static FilePaths withPrefixDependencies(const FilePaths &tools, const FilePath &prefix)
{
    FilePaths libraries = tools;
    for (qsizetype index = 0; index < libraries.size(); ++index) {
        for (const QString &name : ElfReader(libraries.at(index)).neededLibraries()) {
            const FilePath dependency = findLibrary(name, {prefix / "lib"});
            if (!dependency.isEmpty() && !libraries.contains(dependency))
                libraries.append(dependency);
        }
    }
    return libraries;
}

static Result<> checkToolsQtCore(const FilePath &toolsCore, const FilePath &prefix,
                                 const FilePaths &tools)
{
    const Result<DynamicSymbols> offered = readDynamicSymbols(toolsCore);
    if (!offered)
        return ResultError(offered.error());
    const Result<DynamicSymbols> prefixCore = readDynamicSymbols(prefix / "lib/libQt6Core.so");
    if (!prefixCore)
        return ResultError(prefixCore.error());

    for (const FilePath &library : withPrefixDependencies(tools, prefix)) {
        const Result<DynamicSymbols> needs = readDynamicSymbols(library);
        if (!needs)
            return ResultError(needs.error());
        QList<QByteArray> missing;
        for (const QByteArray &symbol : needs->undefined) {
            if (prefixCore->defined.contains(symbol) && !offered->defined.contains(symbol))
                missing.append(symbol);
        }
        if (!missing.isEmpty()) {
            return ResultError(
                Tr::tr("The QtCore of the tools lacks %n symbols that %1 imports from the "
                       "QtCore of the Qt for HarmonyOS, for example %2. The tools were not "
                       "built from the same configuration of qtbase as that Qt.",
                       nullptr, missing.size())
                    .arg(library.fileName(),
                         QString::fromLatin1(
                             *std::min_element(missing.cbegin(), missing.cend()))));
        }
    }
    return ResultOk;
}

// Unpacks an archive that scripts/harmonyos/build_qt_tools.py wrote into the Qt for
// HarmonyOS built from the same qtbase, which gives that Qt tools the device can run.
static QtTaskTree::GroupItem addQtToolsRecipe(const FilePath &archive, const FilePath &workPath)
{
    using namespace QtTaskTree;

    struct QtToolsStorage
    {
        QtToolsStorage()
        {
            progressDialog.reset(createProgressDialog(0, qtToolsTitle(),
                                                      Tr::tr("Reading the archive...")));
        }
        std::unique_ptr<QProgressDialog> progressDialog;
        FilePath prefix;
    };

    const Storage<QtToolsStorage> storage;

    const auto onSetup = [workPath] {
        if (const Result<> removed = workPath.removeRecursively(); !removed) {
            reportDownloadError(removed.error(), qtToolsTitle());
            return SetupResult::StopWithError;
        }
        if (const Result<> writable = workPath.ensureWritableDir(); !writable) {
            reportDownloadError(writable.error(), qtToolsTitle());
            return SetupResult::StopWithError;
        }
        return SetupResult::Continue;
    };

    const auto onRecordSetup = [archive, workPath](Unarchiver &task) {
        task.setArchive(archive);
        task.setDestination(workPath);
        task.setFilter([](const QString &entry) {
            return entry == qtToolsRecord || entry == toolsQtCore || isToolLibrary(entry);
        });
    };
    const auto onRecordDone = [storage, archive, workPath](const Unarchiver &task,
                                                          DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        if (const Result<> unpacked = task.result(); !unpacked) {
            reportDownloadError(Tr::tr("Unpacking \"%1\" failed: %2.")
                                    .arg(archive.fileName(), unpacked.error()),
                                qtToolsTitle());
            return DoneResult::Error;
        }
        const Result<QByteArray> record = (workPath / qtToolsRecord).fileContents();
        const QStringList fields = record ? QString::fromUtf8(*record).split(' ') : QStringList();
        if (fields.size() != 2 || fields.first() != "qtbase") {
            reportDownloadError(Tr::tr("\"%1\" is no archive of Qt tools.")
                                    .arg(archive.toUserOutput()),
                                qtToolsTitle());
            return DoneResult::Error;
        }
        // Tools only work with the libraries of the sources they were built from.
        const QString commit = fields.last().trimmed();
        const QtSupport::QtVersions versions = harmonyOsQtVersions();
        const auto matches = [&commit](const QtSupport::QtVersion *version) {
            return qtbaseCommit(version) == commit;
        };
        const QtSupport::QtVersion *version = Utils::findOrDefault(versions, matches);
        if (!version) {
            QString message = Tr::tr("The tools in \"%1\" were built from qtbase %2, and no "
                                     "registered Qt for HarmonyOS was.")
                                  .arg(archive.toUserOutput(), commit.left(11));
            QStringList registered;
            for (const QtSupport::QtVersion *other : versions) {
                if (const QString otherCommit = qtbaseCommit(other); !otherCommit.isEmpty())
                    registered.append(otherCommit.left(11));
            }
            if (!registered.isEmpty()) {
                message += ' ' + Tr::tr("The registered ones were built from qtbase %1.")
                                     .arg(registered.join(", "));
            }
            reportDownloadError(message, qtToolsTitle());
            return DoneResult::Error;
        }
        storage->prefix = version->prefix();
        const FilePath core = workPath / toolsQtCore;
        if (!core.exists())
            return DoneResult::Success;
        FilePaths tools;
        for (const QString &directory : toolDirectories())
            tools += (workPath / directory).dirEntries(FileFilter({"*.so"}, DirFilterFlag::Files));
        if (const Result<> checked = checkToolsQtCore(core, storage->prefix, tools); !checked) {
            reportDownloadError(Tr::tr("\"%1\" cannot be added: %2")
                                    .arg(archive.toUserOutput(), checked.error()),
                                qtToolsTitle());
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onUnpackSetup = [storage, archive](Unarchiver &task) {
        storage->progressDialog->setLabelText(Tr::tr("Unpacking %1...").arg(archive.fileName()));
        task.setArchive(archive);
        task.setDestination(storage->prefix);
    };
    const auto onUnpackDone = [archive](const Unarchiver &task, DoneWith result) {
        if (result == DoneWith::Cancel)
            return DoneResult::Error;
        if (const Result<> unpacked = task.result(); !unpacked) {
            reportDownloadError(Tr::tr("Unpacking \"%1\" failed: %2.")
                                    .arg(archive.fileName(), unpacked.error()),
                                qtToolsTitle());
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto onCancel = [storage] {
        return makeObjectSignal(storage->progressDialog.get(), &QProgressDialog::canceled);
    };

    return Group {
        storage,
        Group {
            onGroupSetup(onSetup),
            UnarchiverTask(onRecordSetup, onRecordDone),
            UnarchiverTask(onUnpackSetup, onUnpackDone),
        }.withCancel(onCancel),
        onGroupDone([workPath] { workPath.removeRecursively(); }),
    };
}

HarmonyOsSettings::HarmonyOsSettings()
{
    setSettingsGroup("HarmonyOSConfiguration");
    setAutoApply(false);

    sdkLocation.setSettingsKey("SdkLocation");
    sdkLocation.setExpectedKind(PathChooserKind::ExistingDirectory);
    sdkLocation.setLabelText(Tr::tr("HarmonyOS SDK location:"));

    automaticKitCreation.setSettingsKey("AutomaticKitCreation");
    automaticKitCreation.setLabelText(Tr::tr("Create kits automatically"));
    automaticKitCreation.setDefaultValue(true);

    additionalPackages.setSettingsKey("AdditionalPackages");
    additionalPackages.setExpectedKind(PathChooserKind::ExistingDirectory);
    additionalPackages.setLabelText(Tr::tr("Additional packages:"));
    additionalPackages.setToolTip(
        Tr::tr("Installation prefix of the third-party libraries built for HarmonyOS that Qt "
               "needs at run time - the directory their \"lib\" is in. Their contents are "
               "added to the application package."));

    deviceSdkLocation.setSettingsKey("DeviceSdkLocation");
    deviceSdkLocation.setExpectedKind(PathChooserKind::ExistingDirectory);
    deviceSdkLocation.setLabelText(Tr::tr("Device-hosted SDK:"));
    deviceSdkLocation.setToolTip(
        Tr::tr("An unpacked OpenHarmony \"native\" SDK whose binaries run on the device "
               "rather than on this computer, published as \"native-ohos-x64\" although "
               "the payload is for arm64. Qt Creator assembles a toolchain out of it and "
               "carries it in its own package, which is what makes building on the device "
               "possible. Leave it empty when the device is only a target."));

    qtRepository.setSettingsKey("QtRepository");
    qtRepository.setDisplayStyle(StringAspect::LineEditDisplay);
    qtRepository.setDefaultValue("https://download.qt.io/online/qtsdkrepository/all_os/harmonyos/"
                                  "qt6_6121/qt6_6121_arm64_v8a");
    qtRepository.setLabelText(Tr::tr("Qt repository:"));
    qtRepository.setToolTip(
        Tr::tr("The directory an \"Updates.xml\" describing Qt packages is published in, as "
               "the Qt installer reads them. It is what a Qt Creator without the maintenance "
               "tool, for example one running on a device, installs a Qt for HarmonyOS from."));

    runWithoutInstalling.setSettingsKey("RunWithoutInstalling");
    runWithoutInstalling.setLabelText(Tr::tr("Run without installing"));
    runWithoutInstalling.setToolTip(
        Tr::tr("Installs a runner package instead of the application and transfers the "
               "application to it at every run. Only the changed application library is "
               "transferred, instead of packaging, signing, and installing the application, "
               "which takes about a minute. The runner package has the bundle name, "
               "permissions, and signature of the application package, but the application "
               "runs under the identity of the runner. Test features that depend on the "
               "manifest of the application with an installed package."));

    signingCertificate.setSettingsKey("SigningCertificate");
    signingCertificate.setExpectedKind(PathChooserKind::File);
    signingCertificate.setLabelText(Tr::tr("Certificate (.cer):"));

    signingProfile.setSettingsKey("SigningProfile");
    signingProfile.setExpectedKind(PathChooserKind::File);
    signingProfile.setLabelText(Tr::tr("Provisioning profile (.p7b):"));

    signingKeystore.setSettingsKey("SigningKeystore");
    signingKeystore.setExpectedKind(PathChooserKind::File);
    signingKeystore.setLabelText(Tr::tr("Keystore (.p12):"));

    signingKeyAlias.setSettingsKey("SigningKeyAlias");
    signingKeyAlias.setDisplayStyle(StringAspect::LineEditDisplay);
    signingKeyAlias.setLabelText(Tr::tr("Key alias:"));

    // Name the keychain entry explicitly: a settings key without a '.' cannot be
    // split into a service and a key, and the keychain access then fails.
    signingKeyPassword.setSettingsKey("SigningKeyPassword");
    signingKeyPassword.setService("HarmonyOS");
    signingKeyPassword.setKey("KeyPassword");
    signingKeyPassword.setLabelText(Tr::tr("Key password:"));

    signingStorePassword.setSettingsKey("SigningStorePassword");
    signingStorePassword.setService("HarmonyOS");
    signingStorePassword.setKey("StorePassword");
    signingStorePassword.setLabelText(Tr::tr("Keystore password:"));

    connect(this, &AspectContainer::applied, this, [] { applyConfig(); });

    setLayouter([this] {
        auto instruction = new QLabel(
            Tr::tr("Select the installation directory of DevEco Studio or of the HarmonyOS "
                   "command-line tools. It must contain the OpenHarmony native SDK (with the "
                   "\"llvm\" and \"sysroot\" folders) used to build for HarmonyOS."));
        instruction->setWordWrap(true);

        auto autodetectButton = new QPushButton(Tr::tr("Auto-Detect"));

        auto downloadButton = new QPushButton(Tr::tr("Download"));
        downloadButton->setToolTip(
            Tr::tr("Installs the public OpenHarmony SDK into the directory above. It carries "
                   "the compilers, the sysroot and hdc, which covers building for a device and "
                   "reaching one. Packaging an application additionally needs hvigor, which "
                   "only Huawei's command-line tools carry."));

        auto status = new InfoLabel;
        status->setElideMode(Qt::ElideNone);
        status->setWordWrap(true);

        auto qtNote = new QLabel(
            Tr::tr("Building for HarmonyOS needs a Qt that was cross-built for it. The Qt "
                   "installer publishes one from Qt 6.12 on, and can install it here. Where "
                   "there is no Qt installer, it is downloaded from a repository instead."));
        qtNote->setWordWrap(true);

        auto installQtButton = new QPushButton(Tr::tr("Install Qt for HarmonyOS"));
        if (!installerService()) {
            installQtButton->setToolTip(
                Tr::tr("Only Qt Creator installed with Qt Online Installer has Qt Maintenance "
                       "Tool, so the packages come from the repository below here."));
        }

        auto addQtToolsButton = new QPushButton(Tr::tr("Add Qt Tools..."));
        addQtToolsButton->setToolTip(
            Tr::tr("Adds the tools that building on this device needs to the Qt for HarmonyOS "
                   "they were built for. Qt for HarmonyOS lacks them. "
                   "scripts/harmonyos/build_qt_tools.py in the Qt Creator sources builds "
                   "them as an archive."));

        auto qtStatus = new InfoLabel;
        qtStatus->setElideMode(Qt::ElideNone);
        qtStatus->setWordWrap(true);

        auto signingNote = new QLabel(
            Tr::tr("Material for signing HarmonyOS packages, as issued for the developer "
                   "account. Projects that DevEco Studio set up for automatic signing use "
                   "their own material instead."));
        signingNote->setWordWrap(true);

        using namespace Layouting;
        Column column {
            Group {
                title(Tr::tr("HarmonyOS SDK")),
                Column {
                    instruction,
                    Row { sdkLocation, autodetectButton, downloadButton },
                    status,
                    Form {
                        additionalPackages, br,
                        deviceSdkLocation, br,
                    },
                    automaticKitCreation,
                },
            },
            Group {
                title(Tr::tr("Qt for HarmonyOS")),
                Column {
                    qtNote,
                    Row { installQtButton, addQtToolsButton, st },
                    Form { qtRepository, br },
                    qtStatus,
                },
            },
            If { !HostOsInfo::isHarmonyHost() } >> Then {
                Group {
                    title(Tr::tr("Running")),
                    Column { runWithoutInstalling },
                },
            },
            Group {
                title(Tr::tr("Package Signing")),
                Column {
                    signingNote,
                    Form {
                        signingCertificate, br,
                        signingProfile, br,
                        signingKeystore, br,
                        signingKeyAlias, br,
                        signingKeyPassword, br,
                        signingStorePassword, br,
                    },
                },
            },
            st,
        };

        const auto updateStatus = [this, status] {
            const FilePath sdkRoot = sdkLocation.expandedVolatilePath();
            if (sdkRoot.isEmpty()) {
                status->setType(InfoLabelType::None);
                status->setText({});
                return;
            }
            if (Sdk::isValidSdk(sdkRoot)) {
                status->setType(InfoLabelType::Ok);
                const bool hasHvigor = !Sdk::hvigorBinPath(sdkRoot).isEmpty();
                status->setText(hasHvigor
                    ? Tr::tr("A HarmonyOS SDK with the hvigor build tool was found.")
                    : Tr::tr("A HarmonyOS SDK was found, but the hvigor build tool is missing."));
            } else {
                status->setType(InfoLabelType::NotOk);
                status->setText(Tr::tr("No HarmonyOS native SDK was found in this directory."));
            }
        };

        connect(&sdkLocation, &FilePathAspect::volatileValueChanged, status, updateStatus);
        connect(autodetectButton, &QPushButton::clicked, this, [this, status, updateStatus] {
            const FilePath detected = Sdk::detectDevEcoSdk();
            if (detected.isEmpty()) {
                status->setType(InfoLabelType::Warning);
                status->setText(Tr::tr("Could not find an installed DevEco Studio SDK."));
                return;
            }
            sdkLocation.setVolatileValue(detected.toUserOutput());
            updateStatus();
        });

        connect(downloadButton, &QPushButton::clicked, this, [this, status, updateStatus] {
            const FilePath sdkPath = sdkLocation.expandedVolatilePath();
            if (sdkPath.isEmpty()) {
                status->setType(InfoLabelType::Warning);
                status->setText(Tr::tr("Enter the directory to install the SDK into first."));
                return;
            }
            if (Sdk::isValidSdk(sdkPath)) {
                reportDownloadError(Tr::tr("This directory already holds a HarmonyOS SDK."));
                return;
            }
            const QString question
                = Tr::tr("Download the public OpenHarmony SDK %1 into \"%2\"?\n\n"
                         "The archive it comes in is a few gigabytes.")
                      .arg(QString::fromLatin1(Constants::PUBLIC_SDK_VERSION),
                           sdkPath.toUserOutput());
            if (QMessageBox::question(Core::ICore::dialogParent(), downloadTitle(), question)
                != QMessageBox::Yes) {
                return;
            }
            m_sdkDownloader.start({downloadSdkRecipe(sdkPath)}, {},
                                  [this, updateStatus](QtTaskTree::DoneWith result) {
                if (result != QtTaskTree::DoneWith::Success)
                    return;
                updateStatus();
                apply();
            });
        });

        const auto updateQtStatus = [qtStatus] {
            const QtSupport::QtVersions versions = harmonyOsQtVersions();
            if (versions.isEmpty()) {
                qtStatus->setType(InfoLabelType::NotOk);
                qtStatus->setText(Tr::tr("No Qt for HarmonyOS is registered."));
                return;
            }
            qtStatus->setType(InfoLabelType::Ok);
            qtStatus->setText(Tr::tr("Registered: %1.").arg(versionNames(versions)));
        };

        const auto reportScan = [qtStatus, updateQtStatus](const ScanResult &scan,
                                                           const FilePath &root) {
            updateQtStatus();
            if (!scan.added.isEmpty())
                return;
            if (!scan.mistyped.isEmpty()) {
                qtStatus->setType(InfoLabelType::Warning);
                qtStatus->setText(
                    Tr::tr("The Qt installer registered \"%1\" without naming HarmonyOS as "
                           "its device type, so no HarmonyOS kit is built from it. A Qt "
                           "installer that knows about HarmonyOS is needed for that.")
                        .arg(versionNames(scan.mistyped)));
                return;
            }
            qtStatus->setType(InfoLabelType::Warning);
            qtStatus->setText(Tr::tr("No Qt for HarmonyOS was found in \"%1\".")
                                  .arg(root.toUserOutput()));
        };

        connect(installQtButton, &QPushButton::clicked, this,
                [this, qtStatus, reportScan, updateQtStatus] {
            UpdateInfo::Service *service = installerService();
            const FilePath root = service ? service->installationRoot() : downloadedQtRoot();
            // A Qt that is installed but unknown here needs registering rather than
            // installing, and that is the case the installer reports as "already
            // installed", so look before offering an installation.
            const ScanResult scan = registerQtVersions(root);
            if (!scan.added.isEmpty() || !scan.mistyped.isEmpty()) {
                reportScan(scan, root);
                return;
            }
            if (service) {
                // The dialog's result tells whether it was closed on its install button,
                // not whether anything arrived, so look at the directory either way.
                service->installPackages(qtPackageFilter());
                reportScan(registerQtVersions(root), root);
                return;
            }
            const QUrl repository(qtRepository.volatileValue().trimmed());
            if (!repository.isValid() || repository.isRelative()) {
                qtStatus->setType(InfoLabelType::Warning);
                qtStatus->setText(Tr::tr("Enter the repository the Qt packages are "
                                         "published in first."));
                return;
            }
            const auto documentationError = std::make_shared<QString>();
            const auto reportDocumentationError = [documentationError](const QString &error) {
                *documentationError = error;
            };
            m_qtDownloader.start({downloadQtRecipe(repository, root, reportDocumentationError)},
                                 {},
                                 [root, reportScan, updateQtStatus, qtStatus, documentationError](
                                     QtTaskTree::DoneWith result) {
                if (result != QtTaskTree::DoneWith::Success)
                    return;
                const ScanResult scan = registerQtVersions(root);
                // A Qt that is registered already may only have got its documentation.
                if (scan.added.isEmpty() && scan.mistyped.isEmpty()
                    && !harmonyOsQtVersions().isEmpty()) {
                    updateQtStatus();
                } else {
                    reportScan(scan, root);
                }
                if (!documentationError->isEmpty()) {
                    qtStatus->setType(InfoLabelType::Warning);
                    qtStatus->setText(qtStatus->text() + ' '
                                      + Tr::tr("No documentation was downloaded: %1")
                                            .arg(*documentationError));
                }
            });
        });

        connect(addQtToolsButton, &QPushButton::clicked, this, [this, qtStatus] {
            const FilePath archive = FileUtils::getOpenFilePath(
                qtToolsTitle(), {}, Tr::tr("Qt tools (*.tar.gz);;All files (*)"));
            if (archive.isEmpty())
                return;
            m_qtToolsAdder.start({addQtToolsRecipe(archive, downloadedQtRoot() / "tools")}, {},
                                 [archive, qtStatus](QtTaskTree::DoneWith result) {
                if (result != QtTaskTree::DoneWith::Success)
                    return;
                qtStatus->setType(InfoLabelType::Ok);
                qtStatus->setText(Tr::tr("Added the Qt tools from \"%1\".")
                                      .arg(archive.fileName()));
            });
        });

        updateStatus();
        updateQtStatus();

        return column;
    });

    readSettings();
}

// HarmonyOsSettingsPage

class HarmonyOsSettingsPage final : public Core::IOptionsPage
{
public:
    HarmonyOsSettingsPage()
    {
        setId(Constants::HARMONYOS_SETTINGS_ID);
        setDisplayName(Tr::tr("HarmonyOS"));
        setCategory(ProjectExplorer::Constants::SDK_SETTINGS_CATEGORY);
        setSettingsProvider([] { return &settings(); });
    }
};

void setupHarmonyOsSettingsPage()
{
    static HarmonyOsSettingsPage theHarmonyOsSettingsPage;
}


#ifdef WITH_TESTS

static FilePath qtLibrary(const QString &name)
{
    return FilePath::fromString(QLibraryInfo::path(QLibraryInfo::LibrariesPath))
           / QString("%1.so.%2").arg(name).arg(QT_VERSION_MAJOR);
}

class HarmonyOsSettingsTest final : public QObject
{
    Q_OBJECT

private slots:
    void testMakeSelfHosted()
    {
        const TemporaryDirectory prefix("harmonyos-qt");
        QVERIFY(makeSelfHosted(prefix.path()));

        const FilePath conf = prefix.path() / "bin" / "target_qt.conf";
        QVERIFY(conf.parentDir().ensureWritableDir());
        QVERIFY(conf.writeFileContents("[Paths]\n"
                                       "Prefix=../\n"
                                       "HostPrefix=../../gcc_64\n"
                                       "HostBinaries=bin\n"
                                       "HostData=../harmonyos_arm64_v8a\n"
                                       "TargetSpec=ohos-clang"));
        QVERIFY(makeSelfHosted(prefix.path()));
        QCOMPARE(conf.fileContents().value_or(QByteArray()),
                 QByteArray("[Paths]\n"
                            "Prefix=../\n"
                            "HostPrefix=../\n"
                            "HostBinaries=bin\n"
                            "HostData=.\n"
                            "TargetSpec=ohos-clang"));
    }

    void testReadsDynamicSymbols()
    {
        if (!HostOsInfo::isLinuxHost())
            QSKIP("Reads an ELF file that the platform provides");
        const FilePath core = qtLibrary("libQt6Core");
        QVERIFY2(core.exists(), qPrintable(core.toUserOutput()));
        const Result<DynamicSymbols> symbols = readDynamicSymbols(core);
        QVERIFY(symbols);
        QVERIFY(symbols->defined.contains("_ZN7QObjectC2EPS_"));
        QVERIFY(symbols->undefined.contains("malloc"));
        QVERIFY(!symbols->defined.contains("malloc"));
        const FilePath missing = core.parentDir() / "no-such-library.so";
        const Result<DynamicSymbols> missingSymbols = readDynamicSymbols(missing);
        QVERIFY(!missingSymbols);
        QVERIFY(!missingSymbols.error().contains("64-bit"));
        QVERIFY(missingSymbols.error().contains(missing.toUserOutput()));

        const Result<QByteArray> contents = core.fileContents();
        QVERIFY(contents);
        const TemporaryDirectory directory("harmonyos-elf");
        const FilePath truncated = directory.path() / "truncated.so";
        QVERIFY(truncated.writeFileContents(contents->left(64)));
        QVERIFY(!readDynamicSymbols(truncated));

        QByteArray wrapping = *contents;
        const ElfData headers = ElfReader(core).readHeaders();
        const int dynamicSymbols = headers.indexOf(".dynsym");
        QVERIFY(dynamicSymbols >= 0);
        constexpr int sectionHeadersOffsetField = 0x28;
        constexpr int sectionHeaderSizeField = 0x3A;
        constexpr int sectionOffsetField = 0x18;
        constexpr int sectionSizeField = 0x20;
        constexpr quint64 wrappingOffset = quint64(-48);
        constexpr quint64 sizePastTheWrap = 96;
        const quint64 header
            = qFromLittleEndian<quint64>(wrapping.constData() + sectionHeadersOffsetField)
              + dynamicSymbols
                    * qFromLittleEndian<quint16>(wrapping.constData() + sectionHeaderSizeField);
        qToLittleEndian<quint64>(wrappingOffset, wrapping.data() + header + sectionOffsetField);
        qToLittleEndian<quint64>(sizePastTheWrap, wrapping.data() + header + sectionSizeField);
        const FilePath malformed = directory.path() / "malformed.so";
        QVERIFY(malformed.writeFileContents(wrapping));
        QVERIFY(!readDynamicSymbols(malformed));
    }

    void testRecognizesToolLibraries()
    {
        QVERIFY(isToolLibrary("libexec/libqmlcachegen.so"));
        QVERIFY(isToolLibrary("bin/libqmlls.so"));
        QVERIFY(!isToolLibrary("libexec/lib/libQt6Core.so"));
        QVERIFY(!isToolLibrary("lib/libQt6Core.so"));
        QVERIFY(!isToolLibrary("libexec/moc"));
        QVERIFY(!isToolLibrary("sha1s-tools.txt"));
    }

    void testFindsPrefixDependencies()
    {
        if (!HostOsInfo::isLinuxHost())
            QSKIP("Reads an ELF file that the platform provides");
        const FilePath qml = qtLibrary("libQt6Qml");
        const FilePath network = qtLibrary("libQt6Network");
        for (const FilePath &library : {qml, network})
            QVERIFY2(library.exists(), qPrintable(library.toUserOutput()));
        if (!ElfReader(qml).neededLibraries().contains(network.fileName()))
            QSKIP("The QtQml of this Qt does not load QtNetwork");
        const TemporaryDirectory prefix("harmonyos-qt");
        QVERIFY((prefix.path() / "lib").ensureWritableDir());
        const FilePath prefixNetwork = prefix.path() / "lib" / network.fileName();
        QVERIFY(network.copyFile(prefixNetwork));

        QCOMPARE(withPrefixDependencies({}, prefix.path()), FilePaths());
        QCOMPARE(withPrefixDependencies({network}, prefix.path()), FilePaths({network}));
        QCOMPARE(withPrefixDependencies({qml}, prefix.path()), FilePaths({qml, prefixNetwork}));
    }

    void testRefusesToolsQtCoreWithoutImportedSymbols()
    {
        if (!HostOsInfo::isLinuxHost())
            QSKIP("Reads an ELF file that the platform provides");
        const FilePath core = qtLibrary("libQt6Core");
        const FilePath network = qtLibrary("libQt6Network");
        const FilePath gui = qtLibrary("libQt6Gui");
        for (const FilePath &library : {core, network, gui})
            QVERIFY2(library.exists(), qPrintable(library.toUserOutput()));
        const TemporaryDirectory prefix("harmonyos-qt");
        QVERIFY((prefix.path() / "lib").ensureWritableDir());
        QVERIFY(core.copyFile(prefix.path() / "lib/libQt6Core.so"));

        QVERIFY(checkToolsQtCore(gui, prefix.path(), {}));
        QVERIFY(checkToolsQtCore(core, prefix.path(), {network}));
        const Result<> refused = checkToolsQtCore(gui, prefix.path(), {network});
        QVERIFY(!refused);
        QVERIFY(refused.error().contains(network.fileName()));
    }

    void testPackagesRecord()
    {
        const TemporaryDirectory prefix("harmonyos-qt");
        const auto package = [](const QString &name, const QString &version) {
            Sdk::QtPackage package;
            package.name = name;
            package.version = version;
            return package;
        };
        const Sdk::QtPackage qt = package("qt.qt6.6120.harmonyos_arm64_v8a", "6.12.0-0-1");
        const Sdk::QtPackage newerQt = package(qt.name, "6.12.0-0-2");
        const Sdk::QtPackage docs = package("qt.qt6.6120.doc", "6.12.0-0-1");
        const Sdk::QtPackage charts = package("qt.qt6.6120.doc.qtcharts", "6.12.0-0-1");

        QVERIFY(!isInstalled(prefix.path(), qt));
        QVERIFY(recordInstalled(prefix.path(), qt));
        QVERIFY(recordInstalled(prefix.path(), charts));
        QVERIFY(recordInstalled(prefix.path(), docs));
        QVERIFY(isInstalled(prefix.path(), qt));
        QVERIFY(!isInstalled(prefix.path(), newerQt));

        QVERIFY(recordInstalled(prefix.path(), newerQt));
        QVERIFY(isInstalled(prefix.path(), newerQt));
        QVERIFY(!isInstalled(prefix.path(), qt));
        QVERIFY(isInstalled(prefix.path(), docs));
        QVERIFY(isInstalled(prefix.path(), charts));
        QCOMPARE(packagesRecord(prefix.path()).fileContents().value_or(QByteArray()).count('\n'),
                 3);
    }
};

QObject *createHarmonyOsSettingsTest()
{
    return new HarmonyOsSettingsTest;
}

#endif // WITH_TESTS

} // namespace HarmonyOs::Internal

#ifdef WITH_TESTS
#include "harmonyossettings.moc"
#endif
