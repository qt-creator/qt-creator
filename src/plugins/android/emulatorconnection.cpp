// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "emulatorconnection.h"

#include "androidconfigurations.h"
#include "androidconstants.h"
#include "androiddevice.h"
#include "androidtr.h"
#include "androidutils.h"

#include "emulator_controller.qpb.h"
#include "emulator_controller_client.grpc.qpb.h"

#include <projectexplorer/devicesupport/devicemanager.h>

#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/fileutils.h>
#include <utils/hostosinfo.h>
#include <utils/qtcprocess.h>

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QDir>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QtGrpc/QGrpcCallOptions>
#include <QtGrpc/QGrpcCallReply>
#include <QtGrpc/QGrpcChannelOptions>
#include <QtGrpc/QGrpcHttp2Channel>
#include <QtGrpc/QGrpcServerStream>

#ifdef WITH_TESTS
#include <QTest>
#endif

#include <chrono>

using namespace std::chrono_literals;
using namespace Utils;

namespace Emu = ::android::emulation::control;

namespace Android::Internal {

const int rotationPollIntervalMs = 100;
const int rotationPollAttempts = 30;
const int bootPollIntervalMs = 1000;
const int posturePollIntervalMs = 200;
const int posturePollAttempts = 25;
// An uncompressed screenshot of a large tablet, well above the default of 4 MiB.
const quint64 maximumScreenshotBytes = 64 * 1024 * 1024;
const std::chrono::seconds bootTimeout = 300s;

/*!
    Returns the directory in which every running emulator registers itself
    with a \c pid_<pid>.ini file, which names its AVD, its console port and
    the port and token of its gRPC endpoint.
*/
static FilePath discoveryDirectory()
{
    if (HostOsInfo::isMacHost())
        return FileUtils::homePath() / "Library/Caches/TemporaryItems/avd/running";
    if (HostOsInfo::isWindowsHost())
        return FilePath::fromUserInput(qtcEnvironmentVariable("LOCALAPPDATA")) / "Temp/avd/running";
    const QString runtimeDirectory = qtcEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!runtimeDirectory.isEmpty())
        return FilePath::fromUserInput(runtimeDirectory) / "avd/running";
    return FilePath::fromUserInput(QDir::tempPath())
           / ("android-" + qtcEnvironmentVariable("USER")) / "avd/running";
}

static QHash<QString, QString> parseDiscoveryFile(const QByteArray &contents)
{
    QHash<QString, QString> values;
    for (const QByteArray &line : contents.split('\n')) {
        const int equals = line.indexOf('=');
        if (equals > 0) {
            values.insert(QString::fromUtf8(line.left(equals)).trimmed(),
                          QString::fromUtf8(line.mid(equals + 1)).trimmed());
        }
    }
    return values;
}

// The skin path of an AVD is absolute, or relative to the SDK.
static FilePath skinDirectory(const QString &skinPath)
{
    if (skinPath.isEmpty() || skinPath == "_no_skin")
        return {};
    const FilePath directory = AndroidConfig::sdkLocation().resolvePath(skinPath);
    return directory.isDir() ? directory : FilePath();
}

// Skips anything in a comma-separated list of postures that is not one.
static QList<EmulatorPosture> parsePostureList(const QString &list)
{
    QList<EmulatorPosture> postures;
    for (const QString &token : list.split(',', Qt::SkipEmptyParts)) {
        bool ok = false;
        const int value = token.trimmed().toInt(&ok);
        if (ok && value >= int(EmulatorPosture::Closed) && value <= int(EmulatorPosture::Tent))
            postures.append(EmulatorPosture(value));
    }
    return postures;
}

// Reads the postures of a foldable, and the one that brings up its folded
// screen, from the config.ini of its AVD. avdmanager writes hw.sensor.hinge=yes
// for plain phones too, so only an AVD that lists postures folds.
static void readFoldConfig(const QHash<QString, QString> &config, RunningEmulator &emulator)
{
    if (config.value("hw.sensor.hinge") != "yes")
        return;
    emulator.postures = parsePostureList(config.value("hw.sensor.posture_list"));
    const QList<EmulatorPosture> foldPosture = parsePostureList(
        config.value("hw.sensor.hinge.fold_to_displayRegion.0.1_at_posture"));
    if (foldPosture.size() == 1)
        emulator.foldPosture = foldPosture.first();
}

// Whether the emulator shows another screen than the one the AVD describes.
static bool showsFoldedScreen(const QSize &screenSize, const QSize &touchSize)
{
    return !touchSize.isEmpty() && !screenSize.isEmpty() && screenSize != touchSize
           && screenSize.transposed() != touchSize;
}

QList<RunningEmulator> runningEmulators()
{
    QList<RunningEmulator> emulators;
    const FilePaths files = discoveryDirectory().dirEntries(
        FileFilter({"pid_*.ini"}, DirFilterFlag::Files));
    for (const FilePath &file : files) {
        const Result<QByteArray> contents = file.fileContents();
        if (!contents)
            continue;
        const QHash<QString, QString> values = parseDiscoveryFile(*contents);
        RunningEmulator emulator;
        emulator.avdName = values.value("avd.name");
        emulator.grpcPort = values.value("grpc.port").toInt();
        emulator.grpcToken = values.value("grpc.token").toUtf8();
        const FilePath avdDirectory = FilePath::fromUserInput(values.value("avd.dir"));
        if (const Result<QByteArray> contents = (avdDirectory / "config.ini").fileContents()) {
            const QHash<QString, QString> config = parseDiscoveryFile(*contents);
            emulator.hasKeyboard = config.value("hw.keyboard") == "yes";
            emulator.skinDirectory = skinDirectory(config.value("skin.path"));
            emulator.touchSize = QSize(config.value("hw.lcd.width").toInt(),
                                       config.value("hw.lcd.height").toInt());
            readFoldConfig(config, emulator);
        }
        const QString consolePort = values.value("port.serial");
        if (!consolePort.isEmpty())
            emulator.serialNumber = "emulator-" + consolePort;
        if (!emulator.avdName.isEmpty() && emulator.grpcPort > 0)
            emulators.append(emulator);
    }
    return emulators;
}

std::optional<RunningEmulator> runningEmulator(const QString &avdName)
{
    for (const RunningEmulator &emulator : runningEmulators()) {
        if (emulator.avdName == avdName)
            return emulator;
    }
    return std::nullopt;
}

/*!
    Returns the names of the AVDs that Qt Creator knows as devices, plus those
    of emulators that run although Qt Creator does not know their AVD.
*/
QStringList emulatorAvdNames()
{
    return emulatorAvdNames(runningEmulators());
}

/*!
    \overload

    Takes the emulators that run from \a running instead of looking them up.
*/
QStringList emulatorAvdNames(const QList<RunningEmulator> &running)
{
    QStringList avds;
    ProjectExplorer::DeviceManager::forEachDevice(
        [&avds](const ProjectExplorer::IDeviceConstPtr &device) {
            if (device->type() != Constants::ANDROID_DEVICE_TYPE
                || device->machineType() != ProjectExplorer::IDevice::Emulator) {
                return;
            }
            const QString avdName = static_cast<const AndroidDevice *>(device.get())->avdName();
            if (!avdName.isEmpty())
                avds.append(avdName);
        });
    for (const RunningEmulator &emulator : running)
        avds.append(emulator.avdName);
    avds.removeDuplicates();
    avds.sort();
    return avds;
}

static QSet<QString> &avdsLaunchedWithoutWindow()
{
    static QSet<QString> avds;
    return avds;
}

/*!
    Records whether Qt Creator started the emulator for \a avdName without a
    window of its own, as \a withoutWindow says.
*/
void setLaunchedWithoutWindow(const QString &avdName, bool withoutWindow)
{
    if (withoutWindow)
        avdsLaunchedWithoutWindow().insert(avdName);
    else
        avdsLaunchedWithoutWindow().remove(avdName);
}

/*!
    Returns whether Qt Creator started the emulator for \a avdName without a
    window of its own the last time it started it.
*/
bool wasLaunchedWithoutWindow(const QString &avdName)
{
    return avdsLaunchedWithoutWindow().contains(avdName);
}

/*!
    Starts the emulator for \a avdName without a window of its own, with the
    emulator arguments from the Android settings.
*/
Result<> launchEmulator(const QString &avdName)
{
    const FilePath emulatorTool = AndroidConfig::emulatorToolPath();
    if (!emulatorTool.isExecutableFile()) {
        return ResultError(Tr::tr("The emulator tool \"%1\" is missing. Install it with the "
                                  "Android SDK Manager.")
                               .arg(emulatorTool.toUserOutput()));
    }
    CommandLine command(emulatorTool);
    command.addArgs(AndroidConfig::emulatorArgs(), CommandLine::Raw);
    command.addArgs({"-no-window", "-avd", avdName});
    if (!Process::startDetached(command, {}, DetachedChannelMode::Discard))
        return ResultError(Tr::tr("Cannot start \"%1\".").arg(command.toUserOutput()));
    setLaunchedWithoutWindow(avdName, true);
    return ResultOk;
}

static QString errorText(const QGrpcStatus &status)
{
    const QString message = status.message().isEmpty()
                                ? Tr::tr("status %1").arg(qToUnderlying(status.code()))
                                : status.message();
    return Tr::tr("The request to the emulator failed: %1").arg(message);
}

static QGrpcCallOptions unaryCallOptions()
{
    return QGrpcCallOptions().setDeadlineTimeout(10s);
}

// The reply is parented to the connection, so its callback cannot outlive it,
// and it keeps the connection alive until it has finished.
template<typename Message>
static void onReply(EmulatorConnection *owner, std::unique_ptr<QGrpcCallReply> call,
                    const std::function<void(const Result<Message> &)> &done)
{
    QGrpcCallReply *reply = call.release();
    reply->setParent(owner);
    QObject::connect(reply, &QGrpcCallReply::finished, reply,
                     [reply, done, keepAlive = owner->shared_from_this()](
                         const QGrpcStatus &status) {
                         reply->deleteLater();
                         if (!status.isOk()) {
                             done(ResultError(errorText(status)));
                             return;
                         }
                         const std::optional<Message> message = reply->read<Message>();
                         if (!message) {
                             done(ResultError(Tr::tr("Cannot read the emulator's answer.")));
                             return;
                         }
                         done(*message);
                     });
}

static void onDone(EmulatorConnection *owner, std::unique_ptr<QGrpcCallReply> call,
                   const EmulatorConnection::Done &done)
{
    QGrpcCallReply *reply = call.release();
    reply->setParent(owner);
    QObject::connect(reply, &QGrpcCallReply::finished, reply,
                     [reply, done, keepAlive = owner->shared_from_this()](
                         const QGrpcStatus &status) {
                         reply->deleteLater();
                         if (!done)
                             return;
                         if (status.isOk())
                             done(ResultOk);
                         else
                             done(ResultError(errorText(status)));
                     });
}

static QImage toImage(const Emu::Image &image)
{
    const QByteArray &bytes = image.image();
    const int width = int(image.format().width());
    const int height = int(image.format().height());
    switch (image.format().format()) {
    case Emu::ImageFormat::ImgFormat::PNG:
        return QImage::fromData(bytes, "PNG");
    case Emu::ImageFormat::ImgFormat::RGB888:
        if (width <= 0 || height <= 0 || bytes.size() < qsizetype(width) * height * 3)
            return {};
        return QImage(reinterpret_cast<const uchar *>(bytes.constData()), width, height,
                      width * 3, QImage::Format_RGB888)
            .copy();
    case Emu::ImageFormat::ImgFormat::RGBA8888:
        if (width <= 0 || height <= 0 || bytes.size() < qsizetype(width) * height * 4)
            return {};
        return QImage(reinterpret_cast<const uchar *>(bytes.constData()), width, height,
                      width * 4, QImage::Format_RGBA8888)
            .copy();
    }
    return {};
}

static EmulatorRotation toRotation(const Emu::ImageFormat &format)
{
    switch (format.rotation().rotation()) {
    case Emu::Rotation::SkinRotation::LANDSCAPE:
        return EmulatorRotation::Landscape;
    case Emu::Rotation::SkinRotation::REVERSE_PORTRAIT:
        return EmulatorRotation::ReversePortrait;
    case Emu::Rotation::SkinRotation::REVERSE_LANDSCAPE:
        return EmulatorRotation::ReverseLandscape;
    case Emu::Rotation::SkinRotation::PORTRAIT:
        break;
    }
    return EmulatorRotation::Portrait;
}

// Scaled frames keep the aspect ratio of the screen, up to rounding.
static bool hasAspectRatio(const QSize &frame, const QSize &screen)
{
    if (frame.isEmpty() || screen.isEmpty())
        return true;
    const qreal difference = qreal(frame.width()) / frame.height()
                             - qreal(screen.width()) / screen.height();
    return qAbs(difference) < 0.02;
}

static bool isSideways(EmulatorRotation rotation)
{
    return rotation == EmulatorRotation::Landscape
           || rotation == EmulatorRotation::ReverseLandscape;
}

// Degrees around the axis that points out of the screen, as the emulator's
// rotation sensor takes them.
static float zAngle(EmulatorRotation rotation)
{
    switch (rotation) {
    case EmulatorRotation::Landscape:
        return 90.f;
    case EmulatorRotation::ReversePortrait:
        return 180.f;
    case EmulatorRotation::ReverseLandscape:
        return -90.f;
    case EmulatorRotation::Portrait:
        break;
    }
    return 0.f;
}

// Android key codes of the keys that sendKey() knows by name.
static int androidKeyCode(const QString &key)
{
    static const QHash<QString, int> codes{{"GoHome", 3},
                                           {"GoBack", 4},
                                           {"ArrowUp", 19},
                                           {"ArrowDown", 20},
                                           {"ArrowLeft", 21},
                                           {"ArrowRight", 22},
                                           {"AudioVolumeUp", 24},
                                           {"AudioVolumeDown", 25},
                                           {"Power", 26},
                                           {"Tab", 61},
                                           {" ", 62},
                                           {"Enter", 66},
                                           {"Backspace", 67},
                                           {"PageUp", 92},
                                           {"PageDown", 93},
                                           {"Escape", 111},
                                           {"Delete", 112},
                                           {"Home", 122},
                                           {"End", 123},
                                           {"AppSwitch", 187}};
    return codes.value(key, -1);
}

// "input text" takes "%s" for a space, and the device's shell sees the argument.
static QString shellQuotedInputText(const QString &text)
{
    QString quoted = text;
    quoted.replace(' ', "%s");
    quoted.replace('\'', "'\\''");
    return '\'' + quoted + '\'';
}

// "input text" turns every "%s" into a space, with no escape for it, but a
// "%" at the end of one command and an "s" at the start of the next stay.
static QStringList splitInputText(const QString &text)
{
    QStringList parts;
    qsizetype start = 0;
    for (qsizetype i = 0; i + 1 < text.size(); ++i) {
        if (text.at(i) == '%' && text.at(i + 1) == 's') {
            parts.append(text.mid(start, i + 1 - start));
            start = i + 1;
        }
    }
    parts.append(text.mid(start));
    return parts;
}

// Display pixels to pixels of the unturned main screen, see EmulatorConnection.
static QPoint mapDisplayToNative(const QPointF &displayPos, const QSize &screenSize,
                                 EmulatorRotation rotation, const QSize &touchSize)
{
    const int width = screenSize.width();
    const int height = screenSize.height();
    const int x = qRound(displayPos.x());
    const int y = qRound(displayPos.y());
    QPoint native;
    switch (rotation) {
    case EmulatorRotation::Portrait:
        native = {x, y};
        break;
    case EmulatorRotation::Landscape:
        native = {width - y, x};
        break;
    case EmulatorRotation::ReversePortrait:
        native = {width - x, height - y};
        break;
    case EmulatorRotation::ReverseLandscape:
        native = {y, height - x};
        break;
    }
    native = {qBound(0, native.x(), qMax(0, width - 1)),
              qBound(0, native.y(), qMax(0, height - 1))};

    // Touches are given on the main screen. A foldable stretches it over the
    // screen it shows when folded.
    if (touchSize.isEmpty() || screenSize.isEmpty() || touchSize == screenSize)
        return native;
    return {native.x() * touchSize.width() / width, native.y() * touchSize.height() / height};
}

class EmulatorConnectionPrivate
{
public:
    using Send = std::function<void(const EmulatorConnection::Done &finished)>;

    class PendingInput
    {
    public:
        Send send;
        EmulatorConnection::Done done;
        bool isMove = false;
    };

    void updateFromImage(const Emu::Image &image, const QImage &decoded, bool isFullSize);
    void enqueueInput(const Send &send, const EmulatorConnection::Done &done, bool isMove);
    void sendNextInput();
    Send grpcInput(const std::function<std::unique_ptr<QGrpcCallReply>()> &call);
    Send adbInput(const QStringList &arguments);
    void sendHeldKeys();
    void updateStream();
    void stopStream();
    void waitForRotation(EmulatorRotation rotation, int attemptsLeft,
                         const EmulatorConnection::Done &done);
    void waitForFold(bool folded, int attemptsLeft, const EmulatorConnection::Done &done);

    EmulatorConnection *q = nullptr;
    RunningEmulator emulator;
    Emu::EmulatorController::Client client;
    bool booted = false;
    QSize screenSize;
    EmulatorRotation rotation = EmulatorRotation::Portrait;
    QImage frame;
    QGrpcServerStream *stream = nullptr;
    QSize streamSize;
    QHash<const QObject *, QSize> streamClients;
    QList<PendingInput> inputQueue;
    bool inputInFlight = false;
    bool refreshing = false;
    QHash<QString, QElapsedTimer> heldKeys;
};

void EmulatorConnectionPrivate::updateFromImage(const Emu::Image &image, const QImage &decoded,
                                                bool isFullSize)
{
    rotation = toRotation(image.format());
    if (isFullSize && !decoded.isNull())
        screenSize = isSideways(rotation) ? decoded.size().transposed() : decoded.size();
}

void EmulatorConnectionPrivate::enqueueInput(const Send &send,
                                             const EmulatorConnection::Done &done, bool isMove)
{
    // A drag produces moves faster than they are delivered; only the latest one counts.
    if (isMove && !inputQueue.isEmpty() && inputQueue.last().isMove && !inputQueue.last().done)
        inputQueue.last() = {send, done, isMove};
    else
        inputQueue.append({send, done, isMove});
    sendNextInput();
}

// Input goes out one call at a time: separate calls may overtake each other,
// and a lifted finger must not arrive before the last move.
void EmulatorConnectionPrivate::sendNextInput()
{
    if (inputInFlight || inputQueue.isEmpty())
        return;
    const PendingInput input = inputQueue.takeFirst();
    inputInFlight = true;
    input.send([this, done = input.done](const Result<> &result) {
        inputInFlight = false;
        if (done)
            done(result);
        sendNextInput();
    });
}

EmulatorConnectionPrivate::Send EmulatorConnectionPrivate::grpcInput(
    const std::function<std::unique_ptr<QGrpcCallReply>()> &call)
{
    return [this, call](const EmulatorConnection::Done &finished) { onDone(q, call(), finished); };
}

// An AVD without a hardware keyboard ignores key events from the gRPC endpoint,
// so its keys go through the input command of the device's shell instead.
EmulatorConnectionPrivate::Send EmulatorConnectionPrivate::adbInput(const QStringList &arguments)
{
    return [this, arguments](const EmulatorConnection::Done &finished) {
        auto process = new Process(q);
        process->setCommand({AndroidConfig::adbToolPath(),
                             adbSelector(emulator.serialNumber) + QStringList{"shell", "input"}
                                 + arguments});
        QObject::connect(process, &Process::done, q,
                         [process, finished, keepAlive = q->shared_from_this()] {
            process->deleteLater();
            if (process->result() == ProcessResult::FinishedWithSuccess)
                finished(ResultOk);
            else
                finished(ResultError(process->exitMessage()));
        });
        process->start();
    };
}

// Sends the keys that wait for their release as plain presses. Chords stay
// held, as they come from buttons that are pressed together on purpose.
void EmulatorConnectionPrivate::sendHeldKeys()
{
    for (auto it = heldKeys.begin(); it != heldKeys.end();) {
        const int keyCode = androidKeyCode(it.key());
        if (keyCode < 0) {
            ++it;
            continue;
        }
        enqueueInput(adbInput({"keyevent", QString::number(keyCode)}), {}, false);
        it = heldKeys.erase(it);
    }
}

void EmulatorConnectionPrivate::waitForRotation(EmulatorRotation target, int attemptsLeft,
                                                const EmulatorConnection::Done &done)
{
    Emu::ImageFormat format;
    format.setFormat(Emu::ImageFormat::ImgFormat::PNG);
    format.setWidth(16);
    format.setHeight(16);
    onReply<Emu::Image>(q, client.getScreenshot(format, unaryCallOptions()),
                        [this, target, attemptsLeft, done](const Result<Emu::Image> &image) {
                            if (!image) {
                                done(ResultError(image.error()));
                                return;
                            }
                            updateFromImage(*image, {}, false);
                            if (rotation == target) {
                                done(ResultOk);
                                return;
                            }
                            if (attemptsLeft <= 1) {
                                done(ResultError(
                                    Tr::tr("The emulator did not turn the screen.")));
                                return;
                            }
                            QTimer::singleShot(rotationPollIntervalMs, q,
                                               [this, target, attemptsLeft, done,
                                                keepAlive = q->shared_from_this()] {
                                                   waitForRotation(target, attemptsLeft - 1,
                                                                   done);
                                               });
                        });
}

void EmulatorConnectionPrivate::waitForFold(bool folded, int attemptsLeft,
                                            const EmulatorConnection::Done &done)
{
    // The screen that a fold brings up has no image until the guest draws it.
    q->refresh([this, folded, attemptsLeft, done](const Result<> &result) {
        if (result) {
            emit q->frameChanged();
            if (q->isFolded() == folded) {
                done(ResultOk);
                return;
            }
        }
        if (attemptsLeft <= 1) {
            if (!result)
                done(result);
            else if (folded)
                done(ResultError(Tr::tr("The emulator did not fold the device.")));
            else
                done(ResultError(Tr::tr("The emulator did not unfold the device.")));
            return;
        }
        QTimer::singleShot(posturePollIntervalMs, q,
                           [this, folded, attemptsLeft, done, keepAlive = q->shared_from_this()] {
                               waitForFold(folded, attemptsLeft - 1, done);
                           });
    });
}

/*!
    \class Android::Internal::EmulatorConnection
    \internal

    Talks to a running Android emulator through its gRPC endpoint: streams and
    captures its screen, and sends touches, keys and rotations to it.

    Positions are given in display pixels: pixels of a full-size screenshot,
    which the emulator turns the way the device is held. The emulator itself
    takes touches in pixels of the unturned main screen, also while a
    foldable shows another one.
*/

EmulatorConnection::EmulatorConnection(const RunningEmulator &emulator)
    : d(new EmulatorConnectionPrivate)
{
    d->q = this;
    d->emulator = emulator;
    QGrpcChannelOptions options;
    options.setMetadata(
        QMultiHash<QByteArray, QByteArray>{{"authorization", "Bearer " + emulator.grpcToken}});
    options.setMaximumReceiveMessageSize(maximumScreenshotBytes);
    d->client.attachChannel(std::make_shared<QGrpcHttp2Channel>(
        QUrl(QString("http://localhost:%1").arg(emulator.grpcPort)), options));
}

EmulatorConnection::~EmulatorConnection()
{
    const QList<QGrpcOperation *> operations = findChildren<QGrpcOperation *>(
        Qt::FindDirectChildrenOnly);
    for (QGrpcOperation *operation : operations) {
        operation->disconnect();
        delete operation;
    }
    delete d;
}

/*!
    Returns the connection to the emulator that runs \a avdName. The view and
    the MCP tools share it, as long as the emulator keeps its endpoint.
*/
Result<std::shared_ptr<EmulatorConnection>> EmulatorConnection::open(const QString &avdName)
{
    const std::optional<RunningEmulator> emulator = runningEmulator(avdName);
    if (!emulator)
        return ResultError(Tr::tr("No emulator is running \"%1\".").arg(avdName));

    static QHash<QString, std::weak_ptr<EmulatorConnection>> connections;
    if (std::shared_ptr<EmulatorConnection> existing = connections.value(avdName).lock()) {
        if (existing->d->emulator.grpcPort == emulator->grpcPort
            && existing->d->emulator.grpcToken == emulator->grpcToken) {
            return existing;
        }
    }
    // The last reference is often released while the reply whose callback held
    // it is being destroyed, and a connection that goes away deletes its replies.
    std::shared_ptr<EmulatorConnection> connection(new EmulatorConnection(*emulator),
                                                   [](EmulatorConnection *connection) {
                                                       if (QCoreApplication::closingDown())
                                                           delete connection;
                                                       else
                                                           connection->deleteLater();
                                                   });
    connections.insert(avdName, connection);
    return connection;
}

/*!
    Calls \a done with the connection to the emulator for \a avdName once
    that emulator has registered itself and finished booting, or with an error
    after a timeout. Nothing is called once \a context is gone.
*/
void EmulatorConnection::waitForBoot(
    const QString &avdName, QObject *context,
    const std::function<void(const Result<std::shared_ptr<EmulatorConnection>> &)> &done)
{
    auto timer = new QTimer(context);
    timer->setInterval(bootPollIntervalMs);
    const QDeadlineTimer deadline(bootTimeout);
    const auto poll = [timer, avdName, deadline, done] {
        if (deadline.hasExpired()) {
            timer->deleteLater();
            done(ResultError(
                Tr::tr("The emulator for \"%1\" did not finish booting.").arg(avdName)));
            return;
        }
        const Result<std::shared_ptr<EmulatorConnection>> connection = open(avdName);
        if (!connection) {
            timer->start();
            return;
        }
        (*connection)->refresh([timer = QPointer<QTimer>(timer), connection = *connection,
                                done](const Result<> &result) {
            if (!timer)
                return;
            if (result && connection->isBooted()) {
                timer->deleteLater();
                done(connection);
            } else {
                timer->start();
            }
        });
    };
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, timer, poll);
    poll();
}

QString EmulatorConnection::avdName() const
{
    return d->emulator.avdName;
}

QString EmulatorConnection::serialNumber() const
{
    return d->emulator.serialNumber;
}

/*!
    Returns whether the AVD has a hardware keyboard. Without one, keys and
    text go through adb, one process at a time.
*/
bool EmulatorConnection::hasKeyboard() const
{
    return d->emulator.hasKeyboard;
}

/*!
    Returns the directory of the skin that draws the device around its
    screen, or an empty path if the AVD has none.
*/
FilePath EmulatorConnection::skinDirectory() const
{
    return d->emulator.skinDirectory;
}

/*!
    Asks the emulator whether it has booted and, once it has, how its screen
    is turned and sized, and calls \a done when that is known.
*/
void EmulatorConnection::refresh(const Done &done)
{
    onReply<Emu::EmulatorStatus>(
        this, d->client.getStatus({}, unaryCallOptions()),
        [this, done](const Result<Emu::EmulatorStatus> &status) {
            if (!status) {
                done(ResultError(status.error()));
                return;
            }
            d->booted = status->booted();
            if (!d->booted) {
                // A booting guest may not have drawn anything yet.
                if (d->screenSize.isEmpty())
                    d->screenSize = d->emulator.touchSize;
                done(ResultOk);
                return;
            }
            Emu::ImageFormat format;
            format.setFormat(Emu::ImageFormat::ImgFormat::RGB888);
            onReply<Emu::Image>(this, d->client.getScreenshot(format, unaryCallOptions()),
                                [this, done](const Result<Emu::Image> &image) {
                                    if (!image) {
                                        done(ResultError(image.error()));
                                        return;
                                    }
                                    d->updateFromImage(*image, toImage(*image), true);
                                    done(ResultOk);
                                });
        });
}

bool EmulatorConnection::isBooted() const
{
    return d->booted;
}

/*!
    Streams the screen for \a client in frames that fit into \a maxSize, or at
    full size if \a maxSize is invalid. The emulator sends a frame only when
    the screen changes.

    The clients of a connection share one stream, in frames that fit the
    largest size any of them asks for. It runs until the last client stops
    streaming.
*/
void EmulatorConnection::startStreaming(const QObject *client, const QSize &maxSize)
{
    d->streamClients.insert(client, maxSize);
    d->updateStream();
}

/*!
    Stops streaming the screen for \a client.
*/
void EmulatorConnection::stopStreaming(const QObject *client)
{
    d->streamClients.remove(client);
    d->updateStream();
}

void EmulatorConnectionPrivate::updateStream()
{
    if (streamClients.isEmpty()) {
        stopStream();
        return;
    }
    QSize maxSize(0, 0);
    for (const QSize &size : std::as_const(streamClients)) {
        if (!size.isValid()) {
            maxSize = {};
            break;
        }
        maxSize = maxSize.expandedTo(size);
    }
    if (stream && streamSize == maxSize)
        return;
    stopStream();
    q->startStream(maxSize);
}

void EmulatorConnection::startStream(const QSize &maxSize)
{

    Emu::ImageFormat format;
    format.setFormat(Emu::ImageFormat::ImgFormat::RGB888);
    if (maxSize.isValid()) {
        format.setWidth(uint(maxSize.width()));
        format.setHeight(uint(maxSize.height()));
    }
    QGrpcServerStream *stream = d->client.streamScreenshot(format, {}).release();
    stream->setParent(this);
    d->stream = stream;
    d->streamSize = maxSize;

    connect(stream, &QGrpcServerStream::messageReceived, this, [this, stream] {
        const std::optional<Emu::Image> image = stream->read<Emu::Image>();
        if (!image)
            return;
        const QImage frame = toImage(*image);
        if (frame.isNull())
            return;
        d->updateFromImage(*image, frame, false);
        d->frame = frame;
        if (!d->refreshing && !hasAspectRatio(frame.size(), displaySize())) {
            // A foldable shows another screen in each state, and only an
            // unscaled image tells its size.
            d->refreshing = true;
            refresh([this](const Result<> &) {
                d->refreshing = false;
                emit frameChanged();
            });
        }
        emit frameChanged();
    });
    connect(stream, &QGrpcServerStream::finished, this, [this, stream](const QGrpcStatus &status) {
        stream->deleteLater();
        if (d->stream != stream)
            return;
        d->stream = nullptr;
        d->streamSize = {};
        emit streamStopped(status.isOk() ? QString() : errorText(status));
    });
}

void EmulatorConnectionPrivate::stopStream()
{
    QGrpcServerStream *currentStream = stream;
    if (!currentStream)
        return;
    stream = nullptr;
    streamSize = {};
    currentStream->cancel();
    currentStream->deleteLater();
}

QImage EmulatorConnection::frame() const
{
    return d->frame;
}

EmulatorRotation EmulatorConnection::rotation() const
{
    return d->rotation;
}

QSize EmulatorConnection::screenSize() const
{
    return d->screenSize;
}

QSize EmulatorConnection::displaySize() const
{
    return isSideways(d->rotation) ? d->screenSize.transposed() : d->screenSize;
}

QPoint EmulatorConnection::displayToNative(const QPointF &displayPos) const
{
    return mapDisplayToNative(displayPos, d->screenSize, d->rotation, d->emulator.touchSize);
}

/*!
    Captures the screen at full size, turned the way the device is held.
*/
void EmulatorConnection::screenshot(const std::function<void(const Result<QImage> &)> &done)
{
    Emu::ImageFormat format;
    format.setFormat(Emu::ImageFormat::ImgFormat::RGB888);
    onReply<Emu::Image>(this, d->client.getScreenshot(format, unaryCallOptions()),
                        [this, done](const Result<Emu::Image> &image) {
                            if (!image) {
                                done(ResultError(image.error()));
                                return;
                            }
                            const QImage decoded = toImage(*image);
                            if (decoded.isNull()) {
                                done(ResultError(Tr::tr("Cannot read the emulator's screen.")));
                                return;
                            }
                            d->updateFromImage(*image, decoded, true);
                            done(decoded);
                        });
}

void EmulatorConnection::touch(TouchPhase phase, const QPointF &displayPos, const Done &done)
{
    const QPoint native = displayToNative(displayPos);
    Emu::Touch touch;
    touch.setX(native.x());
    touch.setY(native.y());
    touch.setIdentifier(0);
    touch.setPressure(phase == TouchPhase::End ? 0 : 1);
    Emu::TouchEvent event;
    event.setTouches({touch});
    d->enqueueInput(d->grpcInput([this, event] {
                        return d->client.sendTouch(event, unaryCallOptions());
                    }),
                    done, phase == TouchPhase::Move);
}

/*!
    Sends \a key, a key value as browsers name them (\c "a", \c "Enter",
    \c "ArrowLeft"), or one of the emulator's phone keys: \c GoBack, \c GoHome,
    \c AppSwitch, \c Power, \c AudioVolumeUp and \c AudioVolumeDown.

    Without a hardware keyboard keys go through adb, which cannot hold them:
    a key is pressed when it is released, as a long press if it was held for
    long enough.
*/
void EmulatorConnection::sendKey(const QString &key, KeyAction action, const Done &done)
{
    if (!d->emulator.hasKeyboard) {
        const Done finished = done ? done : [](const Result<> &) {};
        // Input goes out in order, so keys that are still held go out before
        // what is typed after them.
        if (action != KeyAction::Up)
            d->sendHeldKeys();
        const int keyCode = androidKeyCode(key);
        if (keyCode < 0) {
            if (key.size() != 1)
                finished(ResultError(Tr::tr("The emulator cannot press \"%1\".").arg(key)));
            else if (action == KeyAction::Up)
                finished(ResultOk);
            else
                typeText(key, finished);
            return;
        }
        // The input command cannot hold a key, so a key goes out when it is
        // released, as a long press if it was held long enough.
        QStringList arguments{"keyevent"};
        if (action == KeyAction::Down) {
            d->heldKeys[key].start();
            finished(ResultOk);
            return;
        }
        if (action == KeyAction::Up) {
            if (!d->heldKeys.contains(key)) {
                finished(ResultOk);
                return;
            }
            if (d->heldKeys.take(key).elapsed() >= emulatorLongPressMs)
                arguments.append("--longpress");
        }
        arguments.append(QString::number(keyCode));
        d->enqueueInput(d->adbInput(arguments), finished, false);
        return;
    }
    Emu::KeyboardEvent event;
    event.setKey(key);
    switch (action) {
    case KeyAction::Down:
        event.setEventType(Emu::KeyboardEvent::KeyEventType::keydown);
        break;
    case KeyAction::Up:
        event.setEventType(Emu::KeyboardEvent::KeyEventType::keyup);
        break;
    case KeyAction::Press:
        event.setEventType(Emu::KeyboardEvent::KeyEventType::keypress);
        break;
    }
    d->enqueueInput(d->grpcInput([this, event] {
                        return d->client.sendKey(event, unaryCallOptions());
                    }),
                    done, false);
}

/*!
    Sends \a keys together, as when several of the device's buttons are
    pressed at the same time: Power and Volume Down for a screenshot, for
    example. They go down in their order and come up in the reverse one.

    Without a hardware keyboard the chord goes through adb, which presses
    the keys together for as long as they were held, when they are released.
*/
void EmulatorConnection::sendKeyChord(const QStringList &keys, KeyAction action,
                                      const Done &done)
{
    const Done finished = done ? done : [](const Result<> &) {};
    if (keys.isEmpty()) {
        finished(ResultOk);
        return;
    }
    if (keys.size() == 1) {
        sendKey(keys.first(), action, finished);
        return;
    }
    if (!d->emulator.hasKeyboard) {
        QStringList keyCodes;
        for (const QString &key : keys) {
            const int keyCode = androidKeyCode(key);
            if (keyCode < 0) {
                finished(ResultError(Tr::tr("The emulator cannot press \"%1\".").arg(key)));
                return;
            }
            keyCodes.append(QString::number(keyCode));
        }
        const QString chord = keys.join('+');
        if (action == KeyAction::Down) {
            d->heldKeys[chord].start();
            finished(ResultOk);
            return;
        }
        QStringList arguments{"keycombination"};
        if (action == KeyAction::Up) {
            if (!d->heldKeys.contains(chord)) {
                finished(ResultOk);
                return;
            }
            arguments << "-t" << QString::number(d->heldKeys.take(chord).elapsed());
        }
        d->enqueueInput(d->adbInput(arguments + keyCodes), finished, false);
        return;
    }

    QList<std::pair<QString, KeyAction>> steps;
    if (action != KeyAction::Up) {
        for (const QString &key : keys)
            steps.append({key, KeyAction::Down});
    }
    if (action != KeyAction::Down) {
        for (auto key = keys.crbegin(); key != keys.crend(); ++key)
            steps.append({*key, KeyAction::Up});
    }
    for (qsizetype i = 0; i < steps.size(); ++i)
        sendKey(steps.at(i).first, steps.at(i).second, i == steps.size() - 1 ? finished : Done());
}

void EmulatorConnection::typeText(const QString &text, const Done &done)
{
    if (!d->emulator.hasKeyboard) {
        const QStringList parts = splitInputText(text);
        const auto failure = std::make_shared<Result<>>(ResultOk);
        for (qsizetype i = 0; i < parts.size(); ++i) {
            const bool isLast = i == parts.size() - 1;
            d->enqueueInput(d->adbInput({"text", shellQuotedInputText(parts.at(i))}),
                            [failure, isLast, done](const Result<> &result) {
                                if (!result && *failure)
                                    *failure = result;
                                if (isLast && done)
                                    done(*failure);
                            },
                            false);
        }
        return;
    }
    Emu::KeyboardEvent event;
    event.setText(text);
    d->enqueueInput(d->grpcInput([this, event] {
                        return d->client.sendKey(event, unaryCallOptions());
                    }),
                    done, false);
}

/*!
    Turns the device to \a rotation and calls \a done once the emulator's
    screen follows.
*/
void EmulatorConnection::setRotation(EmulatorRotation rotation, const Done &done)
{
    Emu::ParameterValue angles;
    angles.setData({0.f, 0.f, zAngle(rotation)});
    Emu::PhysicalModelValue value;
    value.setTarget(Emu::PhysicalModelValue::PhysicalType::ROTATION);
    value.setInterpolation(Emu::PhysicalModelValue::Interpolation::STEP);
    value.setValue(angles);
    onDone(this, d->client.setPhysicalModel(value, unaryCallOptions()),
           [this, rotation, done](const Result<> &result) {
               if (!result) {
                   if (done)
                       done(result);
                   return;
               }
               d->waitForRotation(rotation, rotationPollAttempts,
                                  done ? done : [](const Result<> &) {});
           });
}

void EmulatorConnection::rotateLeft()
{
    setRotation(EmulatorRotation((int(d->rotation) + 1) % 4));
}

void EmulatorConnection::rotateRight()
{
    setRotation(EmulatorRotation((int(d->rotation) + 3) % 4));
}

/*!
    Returns the postures of a foldable, as its AVD lists them, or an empty
    list for a device that does not fold.
*/
QList<EmulatorPosture> EmulatorConnection::postures() const
{
    return d->emulator.postures;
}

/*!
    Returns the posture that folds a foldable: EmulatorPosture::Closed for
    one that folds in, usually EmulatorPosture::Flipped for one that folds
    out.
*/
EmulatorPosture EmulatorConnection::foldPosture() const
{
    return d->emulator.foldPosture;
}

/*!
    Returns whether a foldable is folded, which shows another screen than
    its main one.
*/
bool EmulatorConnection::isFolded() const
{
    return !postures().isEmpty() && showsFoldedScreen(d->screenSize, d->emulator.touchSize);
}

/*!
    Folds or unfolds a foldable to \a posture and calls \a done once the
    emulator shows the screen that goes with it.
*/
void EmulatorConnection::setPosture(EmulatorPosture posture, const Done &done)
{
    const Done finished = done ? done : [](const Result<> &) {};
    if (!postures().contains(posture)) {
        finished(ResultError(Tr::tr("The device does not support this posture.")));
        return;
    }
    Emu::Posture value;
    value.setValue(Emu::Posture::PostureValue(int(posture)));
    onDone(this, d->client.setPosture(value, unaryCallOptions()),
           [this, posture, finished](const Result<> &result) {
               if (!result) {
                   finished(result);
                   return;
               }
               d->waitForFold(posture == foldPosture(), posturePollAttempts, finished);
           });
}

/*!
    Asks the emulator to shut down cleanly. \a done is called once it has
    accepted the request, not when it has exited.
*/
void EmulatorConnection::shutdown(const Done &done)
{
    d->stopStream();
    Emu::VmRunState state;
    state.setState(Emu::VmRunState::RunState::SHUTDOWN);
    onDone(this, d->client.setVmState(state, unaryCallOptions()), done);
}

#ifdef WITH_TESTS

// What the device's "input text" types for one argument.
static QString typedOnDevice(const QString &argument)
{
    QString typed;
    for (qsizetype i = 0; i < argument.size(); ++i) {
        if (argument.at(i) == '%' && i + 1 < argument.size() && argument.at(i + 1) == 's') {
            typed.append(' ');
            ++i;
        } else {
            typed.append(argument.at(i));
        }
    }
    return typed;
}

class EmulatorConnectionTest final : public QObject
{
    Q_OBJECT

private slots:
    void testSplitInputText_data();
    void testSplitInputText();
    void testShellQuotedInputText_data();
    void testShellQuotedInputText();
    void testParseDiscoveryFile_data();
    void testParseDiscoveryFile();
    void testMapDisplayToNative_data();
    void testMapDisplayToNative();
    void testParsePostureList_data();
    void testParsePostureList();
    void testReadFoldConfig_data();
    void testReadFoldConfig();
    void testShowsFoldedScreen_data();
    void testShowsFoldedScreen();
};

void EmulatorConnectionTest::testSplitInputText_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QStringList>("parts");

    QTest::newRow("plain") << QString("abc") << QStringList{"abc"};
    QTest::newRow("empty") << QString() << QStringList{""};
    QTest::newRow("space") << QString("a b") << QStringList{"a b"};
    QTest::newRow("percent-s inside") << QString("a%sb") << QStringList{"a%", "sb"};
    QTest::newRow("percent-s alone") << QString("%s") << QStringList{"%", "s"};
    QTest::newRow("double percent") << QString("%%s") << QStringList{"%%", "s"};
    QTest::newRow("twice") << QString("%s%s") << QStringList{"%", "s%", "s"};
    QTest::newRow("trailing percent") << QString("100%") << QStringList{"100%"};
    QTest::newRow("percent space") << QString("% s") << QStringList{"% s"};
}

void EmulatorConnectionTest::testSplitInputText()
{
    QFETCH(QString, text);
    QFETCH(QStringList, parts);

    const QStringList split = splitInputText(text);
    QCOMPARE(split, parts);

    QString typed;
    for (const QString &part : split) {
        QString argument = part;
        argument.replace(' ', "%s");
        typed += typedOnDevice(argument);
    }
    QCOMPARE(typed, text);
}

void EmulatorConnectionTest::testShellQuotedInputText_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("quoted");

    QTest::newRow("plain") << QString("abc") << QString("'abc'");
    QTest::newRow("empty") << QString() << QString("''");
    QTest::newRow("spaces") << QString("a b  c") << QString("'a%sb%s%sc'");
    QTest::newRow("single quote") << QString("it's") << QString("'it'\\''s'");
    QTest::newRow("shell characters") << QString("$x;\"y\"") << QString("'$x;\"y\"'");
}

void EmulatorConnectionTest::testShellQuotedInputText()
{
    QFETCH(QString, text);
    QFETCH(QString, quoted);

    QCOMPARE(shellQuotedInputText(text), quoted);
}

void EmulatorConnectionTest::testParseDiscoveryFile_data()
{
    using Values = QHash<QString, QString>;
    QTest::addColumn<QByteArray>("contents");
    QTest::addColumn<Values>("values");

    QTest::newRow("lines") << QByteArray("avd.name=Pixel\nport.serial=5554\n")
                           << Values{{"avd.name", "Pixel"}, {"port.serial", "5554"}};
    QTest::newRow("blanks") << QByteArray("  grpc.port = 8554  \n\n   \n")
                            << Values{{"grpc.port", "8554"}};
    QTest::newRow("equals in value") << QByteArray("grpc.token=ab=cd==\n")
                                     << Values{{"grpc.token", "ab=cd=="}};
    QTest::newRow("crlf") << QByteArray("avd.name=Pixel\r\nport.serial=5554\r\n")
                          << Values{{"avd.name", "Pixel"}, {"port.serial", "5554"}};
    QTest::newRow("no key") << QByteArray("=value\nnoequals\n") << Values{};
    QTest::newRow("empty value") << QByteArray("skin.path=\n") << Values{{"skin.path", ""}};
}

void EmulatorConnectionTest::testParseDiscoveryFile()
{
    using Values = QHash<QString, QString>;
    QFETCH(QByteArray, contents);
    QFETCH(Values, values);

    QCOMPARE(parseDiscoveryFile(contents), values);
}

void EmulatorConnectionTest::testMapDisplayToNative_data()
{
    QTest::addColumn<QPointF>("displayPos");
    QTest::addColumn<QSize>("screenSize");
    QTest::addColumn<int>("rotation");
    QTest::addColumn<QSize>("touchSize");
    QTest::addColumn<QPoint>("native");

    const QSize phone(1080, 2400);
    const int portrait = int(EmulatorRotation::Portrait);
    const int landscape = int(EmulatorRotation::Landscape);
    const int reversePortrait = int(EmulatorRotation::ReversePortrait);
    const int reverseLandscape = int(EmulatorRotation::ReverseLandscape);

    QTest::newRow("portrait") << QPointF(100, 200) << phone << portrait << phone
                              << QPoint(100, 200);
    QTest::newRow("portrait rounds") << QPointF(99.6, 200.4) << phone << portrait << phone
                                     << QPoint(100, 200);
    QTest::newRow("landscape") << QPointF(100, 200) << phone << landscape << phone
                               << QPoint(880, 100);
    QTest::newRow("reverse portrait") << QPointF(100, 200) << phone << reversePortrait << phone
                                      << QPoint(980, 2200);
    QTest::newRow("reverse landscape") << QPointF(100, 200) << phone << reverseLandscape
                                       << phone << QPoint(200, 2300);
    QTest::newRow("clamped low") << QPointF(-5, -5) << phone << portrait << phone
                                 << QPoint(0, 0);
    QTest::newRow("clamped high") << QPointF(5000, 5000) << phone << portrait << phone
                                  << QPoint(1079, 2399);
    QTest::newRow("landscape corner") << QPointF(0, 0) << phone << landscape << phone
                                      << QPoint(1079, 0);
    QTest::newRow("no touch size") << QPointF(100, 200) << phone << portrait << QSize()
                                   << QPoint(100, 200);
    QTest::newRow("folded") << QPointF(540, 600) << QSize(1080, 1200) << portrait
                            << QSize(2160, 2400) << QPoint(1080, 1200);
    QTest::newRow("folded landscape") << QPointF(600, 540) << QSize(1080, 1200) << landscape
                                      << QSize(2160, 2400) << QPoint(1080, 1200);
}

void EmulatorConnectionTest::testMapDisplayToNative()
{
    QFETCH(QPointF, displayPos);
    QFETCH(QSize, screenSize);
    QFETCH(int, rotation);
    QFETCH(QSize, touchSize);
    QFETCH(QPoint, native);

    QCOMPARE(mapDisplayToNative(displayPos, screenSize, EmulatorRotation(rotation), touchSize),
             native);
}

static QList<int> postureValues(const QList<EmulatorPosture> &postures)
{
    QList<int> values;
    for (const EmulatorPosture posture : postures)
        values.append(int(posture));
    return values;
}

void EmulatorConnectionTest::testParsePostureList_data()
{
    QTest::addColumn<QString>("list");
    QTest::addColumn<QList<int>>("postures");

    QTest::newRow("spaces") << QString("1, 2, 3") << QList<int>{1, 2, 3};
    QTest::newRow("empty") << QString() << QList<int>{};
    QTest::newRow("out of range") << QString("0,6") << QList<int>{};
    QTest::newRow("not a number") << QString("1,x,3") << QList<int>{1, 3};
}

void EmulatorConnectionTest::testParsePostureList()
{
    QFETCH(QString, list);
    QFETCH(QList<int>, postures);

    QCOMPARE(postureValues(parsePostureList(list)), postures);
}

void EmulatorConnectionTest::testReadFoldConfig_data()
{
    QTest::addColumn<QByteArray>("config");
    QTest::addColumn<QList<int>>("postures");
    QTest::addColumn<int>("foldPosture");

    const int closed = int(EmulatorPosture::Closed);
    const int flipped = int(EmulatorPosture::Flipped);

    QTest::newRow("fold-in")
        << QByteArray("hw.sensor.hinge=yes\n"
                      "hw.sensor.hinge.fold_to_displayRegion.0.1_at_posture=1\n"
                      "hw.sensor.posture_list=1, 2, 3\n")
        << QList<int>{1, 2, 3} << closed;
    QTest::newRow("fold-out")
        << QByteArray("hw.sensor.hinge=yes\n"
                      "hw.sensor.hinge.fold_to_displayRegion.0.1_at_posture=4\n"
                      "hw.sensor.posture_list=3, 4\n")
        << QList<int>{3, 4} << flipped;
    QTest::newRow("phone with hinge")
        << QByteArray("hw.sensor.hinge=yes\n"
                      "hw.sensor.hinge.fold_to_displayRegion.0.1_at_posture=1\n")
        << QList<int>{} << closed;
    QTest::newRow("no hinge")
        << QByteArray("hw.sensor.hinge=no\n"
                      "hw.sensor.hinge.fold_to_displayRegion.0.1_at_posture=4\n"
                      "hw.sensor.posture_list=3, 4\n")
        << QList<int>{} << closed;
}

void EmulatorConnectionTest::testReadFoldConfig()
{
    QFETCH(QByteArray, config);
    QFETCH(QList<int>, postures);
    QFETCH(int, foldPosture);

    RunningEmulator emulator;
    readFoldConfig(parseDiscoveryFile(config), emulator);
    QCOMPARE(postureValues(emulator.postures), postures);
    QCOMPARE(int(emulator.foldPosture), foldPosture);
}

void EmulatorConnectionTest::testShowsFoldedScreen_data()
{
    QTest::addColumn<QSize>("screenSize");
    QTest::addColumn<QSize>("touchSize");
    QTest::addColumn<bool>("folded");

    const QSize unfolded(2208, 1840);

    QTest::newRow("same") << unfolded << unfolded << false;
    QTest::newRow("transposed") << unfolded.transposed() << unfolded << false;
    QTest::newRow("different") << QSize(1080, 2092) << unfolded << true;
    QTest::newRow("no screen") << QSize() << unfolded << false;
    QTest::newRow("no touch size") << QSize(1080, 2092) << QSize() << false;
}

void EmulatorConnectionTest::testShowsFoldedScreen()
{
    QFETCH(QSize, screenSize);
    QFETCH(QSize, touchSize);
    QFETCH(bool, folded);

    QCOMPARE(showsFoldedScreen(screenSize, touchSize), folded);
}

QObject *createEmulatorConnectionTest()
{
    return new EmulatorConnectionTest;
}

#endif // WITH_TESTS

} // Android::Internal

#include "emulatorconnection.moc"
