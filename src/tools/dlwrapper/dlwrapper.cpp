// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/async.h>
#include <utils/commandline.h>
#include <utils/filestreamer.h>
#include <utils/temporaryfile.h>
#include <utils/unarchiver.h>

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QLocale>
#include <QLockFile>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSettings>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTimer>
#include <QVersionNumber>

#include <QtTaskTree/QConditional>
#include <QtTaskTree/qprocesstask.h>
#include <QtTaskTree/qtasktree.h>

#include <chrono>
#include <cstdio>

using namespace QtTaskTree;
using namespace Utils;
using namespace std::chrono_literals;

Q_LOGGING_CATEGORY(dlWrapper, "qtc.dlwrapper", QtWarningMsg)

// The rate at which both the download and the extraction refresh their line.
static constexpr auto progressInterval = 500ms;
// The duration after which an unused package is considered for removal.
static constexpr auto unusedPackageLifetime = std::chrono::days(5);
// The rate at which the record of a running package is renewed, so that an
// agent that runs longer than the lifetime keeps its package.
static constexpr auto usageRefreshInterval = 1h;
// How long an extracted package is retried to be moved into place.
static constexpr auto renameRetryInterval = 100ms;
static constexpr int renameAttempts = 50;

// Progress goes to stderr: stdout belongs to the wrapped command, and for an
// ACP agent that is the protocol channel.
static void report(const QString &text)
{
    const QByteArray bytes = text.toUtf8();
    std::fwrite(bytes.constData(), 1, bytes.size(), stderr);
    std::fflush(stderr);
}

// A line that rewrites itself with a carriage return has to cover what the
// previous one left behind, so it is padded to the widest it has been. The
// last one of a series ends the line, and the padding starts over.
static void reportProgress(const QString &text, bool last = false)
{
    static qsizetype widest = 0;
    widest = qMax(widest, text.size());
    QString line = QLatin1Char('\r') + text.leftJustified(widest);
    if (last) {
        line += QLatin1Char('\n');
        widest = 0;
    }
    report(line);
}

static QString formattedSeconds(const QElapsedTimer &clock)
{
    return QString::number(clock.elapsed() / 1000.0, 'f', 1) + "s";
}

static QString formattedSize(qint64 bytes)
{
    return QLocale::system().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

// The usage record lives next to the packages, so that removing the cache
// directory removes both.
static QSettings usageRecord(const FilePath &cacheDir)
{
    return QSettings((cacheDir / "usage.ini").toFSPathString(), QSettings::IniFormat);
}

// Marking a package as used and deciding that a package is unused exclude
// each other, so a package is never removed right after it was marked. The
// lock is held only for the bookkeeping, never while a package is deleted.
static QString usageLockFile(const FilePath &cacheDir)
{
    return (cacheDir / "usage.lock").toFSPathString();
}

static constexpr auto usageLockTimeout = 10s;

// This runs before the download starts, so a concurrent wrapper never sees a
// package that is still being extracted as abandoned.
static Result<> markUsed(const FilePath &cacheDir, const QString &packageInUse)
{
    if (const Result<> result = cacheDir.ensureWritableDir(); !result)
        return result;

    QLockFile lock(usageLockFile(cacheDir));
    if (!lock.tryLock(usageLockTimeout))
        return ResultError(QString("Cannot lock %1.").arg(lock.fileName()));

    QSettings usage = usageRecord(cacheDir);
    usage.setValue(packageInUse, QDateTime::currentDateTime());
    usage.sync();
    const QString file = FilePath::fromUserInput(usage.fileName()).toUserOutput();
    switch (usage.status()) {
    case QSettings::NoError:
        return ResultOk;
    case QSettings::AccessError:
        return ResultError(QString("Cannot write %1.").arg(file));
    case QSettings::FormatError:
        return ResultError(
            QString("%1 is not a valid settings file. Delete it to reset the record of when "
                    "the downloaded packages were last used.")
                .arg(file));
    }
    return ResultError(QString("Cannot write %1.").arg(file));
}

static const char removingSuffix[] = ".removing";
// A package is extracted next to its final place and renamed into it once it
// is complete, so an interrupted extraction never looks like a package.
static const char partialInfix[] = ".partial-";

static FilePaths packageDirs(const FilePath &cacheDir)
{
    return cacheDir.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot);
}

// An unused package is renamed while the lock is held, and only deleted after
// it is released. The rename either happens completely or not at all, and
// fails on Windows while the agent runs, so a partly deleted package is never
// taken for a downloaded one.
static void claimUnusedPackages(const FilePath &cacheDir)
{
    QLockFile lock(usageLockFile(cacheDir));
    if (!lock.tryLock(usageLockTimeout)) {
        qCWarning(dlWrapper) << "Not pruning the cache, cannot lock" << lock.fileName();
        return;
    }

    QSettings usage = usageRecord(cacheDir);
    const QDateTime cutOff = QDateTime::currentDateTime().addDuration(-unusedPackageLifetime);
    const auto isUnused = [&usage, &cutOff](const QString &name) {
        const QDateTime lastUsed = usage.value(name).toDateTime();
        return !lastUsed.isValid() || lastUsed < cutOff;
    };

    for (const FilePath &package : packageDirs(cacheDir)) {
        const QString name = package.fileName();
        if (name.endsWith(removingSuffix) || !isUnused(name))
            continue;
        if (const Result<> result = package.renameFile(package.stringAppended(removingSuffix));
            !result) {
            qCWarning(dlWrapper) << "Failed to remove unused package:" << result.error();
            continue;
        }
        usage.remove(name);
    }

    // A package that is being downloaded has a record but no directory yet.
    for (const QString &name : usage.childKeys()) {
        if (!(cacheDir / name).exists() && isUnused(name))
            usage.remove(name);
    }
}

static void pruneCache(const FilePath &cacheDir)
{
    claimUnusedPackages(cacheDir);

    for (const FilePath &package : packageDirs(cacheDir)) {
        if (!package.fileName().endsWith(removingSuffix))
            continue;
        qCDebug(dlWrapper) << "Removing unused package" << package;
        if (const Result<> result = package.removeRecursively(); !result)
            qCWarning(dlWrapper) << "Failed to remove unused package:" << result.error();
    }
}

// A new version published under the same URL gets a directory of its own, so
// it is never extracted over a version that may still be running. The version
// is shown in the name as far as a file name allows, and the hash covers the
// version as given, so two versions never share a directory.
static QString packageDirName(const FilePath &archiveUrl, const QString &version)
{
    const QByteArray hash = QCryptographicHash::hash(
                                (archiveUrl.toUrlishString() + '\n' + version).toUtf8(),
                                QCryptographicHash::Sha256)
                                .toHex()
                                .left(8);
    QString name = archiveUrl.fileName() + '-';
    if (!version.isEmpty()) {
        static const QRegularExpression notAllowed("[^A-Za-z0-9._-]");
        name += QString(version).replace(notAllowed, "_") + '-';
    }
    return name + QString::fromLatin1(hash);
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);
    a.setApplicationName("Qt Creator Download Wrapper");
    a.setOrganizationName("Qt");

    QCommandLineParser commandLineParser;
    commandLineParser.setApplicationDescription("Downloads and executes a command from an archive.");
    commandLineParser.addHelpOption();
    commandLineParser.setOptionsAfterPositionalArgumentsMode(
        QCommandLineParser::ParseAsPositionalArguments);
    commandLineParser.addOption(
        QCommandLineOption("env", "Environment Variable values to set", "env"));
    commandLineParser.addOption(QCommandLineOption(
        "download", "The archive to download the command to run from.", "download"));
    commandLineParser.addOption(QCommandLineOption(
        "version", "The version of the archive, used to detect available updates.", "version"));
    commandLineParser
        .addPositionalArgument("executable", "The executable relative to the extracted archive root");

    commandLineParser.process(a);

    const FilePath tempDir = FilePath::fromUserInput(QDir::tempPath());
    const FilePath archiveUrl = FilePath::fromUserInput(commandLineParser.value("download"));
    const QString registryVersion = commandLineParser.value("version");
    const FilePath cacheDir = FilePath::fromUserInput(
                                  QStandardPaths::writableLocation(
                                      QStandardPaths::GenericCacheLocation))
                              / "QtProject" / "qtcreator" / "acp-agents";
    const QString packageName = packageDirName(archiveUrl, registryVersion);
    const FilePath extractedDir = cacheDir / packageName;
    const FilePath partialDir = cacheDir
                                / (packageName + partialInfix
                                   + QString::number(QCoreApplication::applicationPid()));
    CommandLine cmdLine{
        FilePath::fromUserInput(commandLineParser.positionalArguments().value(0)),
        commandLineParser.positionalArguments().mid(1)};

    const QStringList envVars = commandLineParser.values("env");
    if (!envVars.isEmpty())
        qCDebug(dlWrapper) << "Environment variables to set:" << envVars;

    if (archiveUrl.isEmpty() || cmdLine.isEmpty()) {
        report(commandLineParser.helpText());
        return 1;
    }

    QTaskTree taskTree;
    Storage<std::unique_ptr<TemporaryFilePath>> tempArchive;

    // The download reports no progress of its own, and a transfer only lands in
    // the destination once it completes, so the elapsed time carries the tick
    // and the size is shown as soon as there is one.
    FilePath downloadTarget;
    QElapsedTimer downloadClock;
    QTimer progressTimer;
    progressTimer.setInterval(progressInterval);
    QObject::connect(&progressTimer, &QTimer::timeout, &a, [&downloadTarget, &downloadClock] {
        const qint64 bytes = downloadTarget.fileSize();
        reportProgress(bytes > 0 ? QString("  %1 after %2")
                                       .arg(formattedSize(bytes), formattedSeconds(downloadClock))
                                 : QString("  downloading... %1")
                                       .arg(formattedSeconds(downloadClock)));
    });

    const auto setupDownload
        = [tempDir, archiveUrl, tempArchive, &downloadTarget, &downloadClock, &progressTimer](
              FileStreamer &task) {
        auto tmpFileResult = TemporaryFilePath::create(tempDir / archiveUrl.fileName());
        if (!tmpFileResult) {
            qCWarning(dlWrapper) << "Failed to create temporary file:" << tmpFileResult.error();
            return SetupResult::StopWithError;
        }
        *tempArchive = std::move(*tmpFileResult);

        qCDebug(dlWrapper) << "Downloading" << archiveUrl << "to temporary file"
                           << (*tempArchive)->filePath();

        task.setSource(archiveUrl);
        task.setDestination((*tempArchive)->filePath());
        task.setStreamMode(StreamMode::Transfer);

        downloadTarget = (*tempArchive)->filePath();
        report(QString("Downloading %1\n").arg(archiveUrl.toUserOutput()));
        downloadClock.start();
        progressTimer.start();
        return SetupResult::Continue;
    };

    // FileStreamer reports only whether it succeeded, so there is nothing to
    // name here but what did not arrive.
    const auto onDownloadDone = [archiveUrl, &downloadTarget, &progressTimer, &downloadClock](
                                    const FileStreamer &, DoneWith doneWith) {
        progressTimer.stop();
        if (doneWith == DoneWith::Success) {
            reportProgress(QString("  %1 downloaded in %2")
                               .arg(formattedSize(downloadTarget.fileSize()),
                                    formattedSeconds(downloadClock)),
                           true);
        } else {
            reportProgress(QString("  %1 could not be downloaded")
                               .arg(archiveUrl.toUserOutput()),
                           true);
        }
    };

    // Unarchiver reports each entry it writes, which for a large archive is far
    // more often than a terminal can show, so the entries are counted and the
    // count is refreshed on the same tick as the download's.
    int extractedEntries = 0;
    QElapsedTimer extractClock;
    QElapsedTimer extractTick;

    const auto setupUnarchive = [cacheDir, partialDir, tempArchive, &a, &extractedEntries,
                                 &extractClock, &extractTick](Unarchiver &task) {
        // The extraction has a record of its own, so one that a crashed wrapper
        // left behind is pruned however often its package is used.
        if (const Result<> result = markUsed(cacheDir, partialDir.fileName()); !result) {
            report(QString("Cannot use the download cache in %1: %2\n")
                       .arg(cacheDir.toUserOutput(), result.error()));
            return SetupResult::StopWithError;
        }
        // A process with the same ID may have left it behind.
        if (partialDir.exists()) {
            if (const Result<> result = partialDir.removeRecursively(); !result) {
                report(QString("Cannot remove %1: %2\n")
                           .arg(partialDir.toUserOutput(), result.error()));
                return SetupResult::StopWithError;
            }
        }
        task.setArchive((*tempArchive)->filePath());
        task.setDestination(partialDir);
        qCDebug(dlWrapper) << "Extracting archive to" << partialDir;
        report(QStringLiteral("Extracting\n"));

        extractedEntries = 0;
        extractClock.start();
        extractTick.start();
        QObject::connect(&task, &Unarchiver::progress, &a,
                         [&extractedEntries, &extractClock, &extractTick](const FilePath &) {
            ++extractedEntries;
            if (extractTick.durationElapsed() < progressInterval)
                return;
            extractTick.restart();
            reportProgress(QString("  %1 files after %2")
                               .arg(extractedEntries)
                               .arg(formattedSeconds(extractClock)));
        });
        return SetupResult::Continue;
    };

    const auto removePartial = [partialDir] {
        if (const Result<> result = partialDir.removeRecursively(); !result)
            qCWarning(dlWrapper) << "Failed to remove partial extraction:" << result.error();
    };

    const auto onUnarchiverDone = [&extractedEntries, &extractClock,
                                   removePartial](const Unarchiver &unarchiver) {
        if (const Result<> result = unarchiver.result(); !result) {
            reportProgress(QString("  extracting failed: %1").arg(result.error()), true);
            removePartial();
            return DoneResult::Error;
        }

        reportProgress(QString("  %1 files extracted in %2")
                           .arg(extractedEntries)
                           .arg(formattedSeconds(extractClock)),
                       true);
        return DoneResult::Success;
    };

    // On Windows a virus scanner or the search indexer often still has files
    // of a new package open, and the directory cannot be renamed until they
    // are closed.
    const RepeatIterator renameAttempt(renameAttempts);
    QString renameError;
    const auto setupRenameDelay = [renameAttempt](std::chrono::milliseconds &delay) {
        delay = renameAttempt.iteration() == 0 ? 0ms : renameRetryInterval;
    };
    const auto onRename = [partialDir, extractedDir, removePartial, &renameError] {
        const Result<> result = partialDir.renameFile(extractedDir);
        if (result)
            return DoneResult::Success;
        // Another wrapper extracted the same package first.
        if (extractedDir.exists()) {
            removePartial();
            return DoneResult::Success;
        }
        renameError = result.error();
        return DoneResult::Error;
    };
    const auto onRenameDone = [removePartial, &renameError](DoneWith doneWith) {
        if (doneWith == DoneWith::Success)
            return DoneResult::Success;
        report(QString("Cannot move the extracted package into place: %1\n").arg(renameError));
        removePartial();
        return DoneResult::Error;
    };

    const auto refreshUsage = [cacheDir, packageName] {
        if (const Result<> result = markUsed(cacheDir, packageName); !result)
            qCWarning(dlWrapper) << "Failed to renew the usage record:" << result.error();
    };
    QTimer usageRefreshTimer;
    usageRefreshTimer.setInterval(usageRefreshInterval);
    QObject::connect(&usageRefreshTimer, &QTimer::timeout, &a, refreshUsage);

    const auto setupProcess = [&](QProcess &process) {
        CommandLine c = cmdLine;
        c.setExecutable(extractedDir / cmdLine.executable().path());
        process.setProgram(c.executable().toFSPathString());
        process.setArguments(c.splitArguments());
        process.setWorkingDirectory(extractedDir.toFSPathString());
        process.setInputChannelMode(QProcess::ForwardedInputChannel);
        process.setProcessChannelMode(QProcess::ForwardedChannels);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (const QString &envVar : envVars) {
            const int eqIdx = envVar.indexOf('=');
            if (eqIdx > 0) {
                const QString name = envVar.left(eqIdx);
                const QString value = envVar.mid(eqIdx + 1);
                env.insert(name, value);
                qCDebug(dlWrapper) << "Setting environment variable:" << name << "=" << value;
            } else {
                qCWarning(dlWrapper)
                    << "Invalid environment variable format (expected NAME=VALUE):" << envVar;
            }
        }
        process.setProcessEnvironment(env);
        qCDebug(dlWrapper) << "Executing command" << c.toUserOutput() << "in directory"
                           << extractedDir;
        usageRefreshTimer.start();
    };

    const auto processDone = [&](const QProcess &process, DoneWith doneWith) {
        usageRefreshTimer.stop();
        refreshUsage();
        if (doneWith != DoneWith::Success)
            qCWarning(dlWrapper).noquote() << process.errorString();
    };

    // The directory only appears once the package is completely extracted.
    const auto notAlreadyDownloaded = [&extractedDir] {
        if (!extractedDir.exists())
            return true;
        qCDebug(dlWrapper) << "Package already exists at" << extractedDir
                           << ", skipping download and extraction.";
        return false;
    };

    // Without a record of its use, the package to run would look abandoned to
    // the pruning.
    const auto onMarkUsed = [cacheDir, packageName] {
        if (const Result<> result = markUsed(cacheDir, packageName); !result) {
            report(QString("Cannot use the download cache in %1: %2\n")
                       .arg(cacheDir.toUserOutput(), result.error()));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };

    const auto setupPrune = [cacheDir](Async<void> &task) {
        task.setConcurrentCallData(pruneCache, cacheDir);
    };

    // clang-format off
    Group recipe {
        QSyncTask(onMarkUsed),
        Group {
            parallel,
            AsyncTask<void>(setupPrune),
            Group {
                tempArchive,
                If (notAlreadyDownloaded) >> Then {
                    FileStreamerTask(setupDownload, onDownloadDone),
                    UnarchiverTask(setupUnarchive, onUnarchiverDone),
                    Group {
                        For (renameAttempt) >> Do {
                            stopOnSuccess,
                            Group {
                                QTimeoutTask(setupRenameDelay),
                                QSyncTask(onRename),
                            },
                        },
                        onGroupDone(onRenameDone),
                    },
                },
                QProcessTask(setupProcess, processDone),
            },
        },
        onGroupDone([&](DoneWith doneWith){
            a.exit(doneWith == DoneWith::Success ? 0 : 1);
        })
    };
    // clang-format on

    // A recipe that fails in a synchronous step finishes inside start(), and an
    // exit() requested before exec() runs is lost.
    taskTree.setRecipe(recipe);
    QTimer::singleShot(0, &taskTree, [&taskTree] { taskTree.start(); });

    return a.exec();
}
