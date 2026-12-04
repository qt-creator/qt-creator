// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "simulatordevice.h"

#include "devicechrome.h"
#include "iosconfigurations.h"
#include "iosconstants.h"
#include "iostr.h"
#include "simulatorkeys.h"

#include <utils/filepath.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/shutdownguard.h>

#include <QHash>
#include <QKeyEvent>
#include <QPainter>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceObjC.h>

#include <dlfcn.h>
#include <mach/mach.h>
#include <xpc/xpc.h>

// Private CoreSimulator and SimulatorKit interfaces, as used by Simulator.app.
@interface NSObject (QtcCoreSimulator)
+ (id)sharedServiceContextForDeveloperDir:(NSString *)developerDir error:(NSError **)error;
- (id)defaultDeviceSetWithError:(NSError **)error;
- (NSDictionary *)devicesByUDID;
- (unsigned long long)state;
- (NSDate *)lastBootedAt;
- (id)initWithDevice:(id)device screenID:(unsigned)screenId;
- (id)initWithDevice:(id)device error:(NSError **)error;
- (id)screen;
- (id)screenProperties;
- (unsigned)uiOrientation;
- (unsigned long long)screenType;
- (CGSize)pixelSize;
- (mach_port_t)lookup:(NSString *)name error:(NSError **)error;
- (id)deviceType;
- (NSString *)chromeIdentifier;
- (float)mainScreenScale;
- (void)registerScreenCallbacksWithUUID:(NSUUID *)uuid
                          callbackQueue:(dispatch_queue_t)queue
                          frameCallback:(void (^)(void))frameCallback
                surfacesChangedCallback:(void (^)(IOSurface *unmasked, IOSurface *masked))surfacesChanged
              propertiesChangedCallback:(void (^)(id properties))propertiesChanged;
- (void)unregisterScreenCallbacksWithUUID:(NSUUID *)uuid;
- (BOOL)darwinNotificationGetState:(uint64_t *)state name:(NSString *)name error:(NSError **)error;
- (void)observeDarwinNotification:(NSString *)name
                          onQueue:(dispatch_queue_t)queue
                          handler:(void (^)(id name))handler
                completionHandler:(void (^)(id token))completion;
- (void)invalidate;
- (unsigned long long)registerNotificationHandlerOnQueue:(dispatch_queue_t)queue
                                                  handler:(void (^)(NSDictionary *info))handler;
- (BOOL)unregisterNotificationHandler:(unsigned long long)registration error:(NSError **)error;
- (void)sendWithMessage:(void *)message
           freeWhenDone:(BOOL)freeWhenDone
        completionQueue:(dispatch_queue_t)queue
             completion:(void (^)(NSError *error))completion;
@end

using namespace Utils;

namespace Ios::Internal {

using MouseMessageFunction = void *(*)(CGPoint *point, CGPoint *secondPoint, uint32_t target,
                                       NSUInteger eventType, CGSize screenSize, NSUInteger edge);
using ButtonMessageFunction = void *(*)(uint32_t keyCode, uint32_t operation, uint32_t target);
using KeyboardMessageFunction = void *(*)(NSEvent *event);
using HIDMessageFunction = void *(*)(uint32_t target, uint32_t usagePage, uint32_t usage,
                                     uint32_t operation);

const unsigned mainScreenId = 1;
const unsigned lastScreenId = 4;
const unsigned long long integratedScreenType = 0;
const unsigned long long bootedState = 3;
const OSType bgraPixelFormat = 'BGRA';
const uint32_t touchScreenTarget = 0x32;
const uint32_t hardwareButtonTarget = 0x33;
const uint32_t homeButtonKeyCode = 0;
const uint32_t buttonDown = 1;
const uint32_t buttonUp = 2;
const char homeButtonName[] = "home";

// The device orientation event that backboardd still accepts on PurpleWorkspacePort.
struct OrientationEvent
{
    mach_msg_header_t header;
    uint32_t type;
    uint8_t unused[44];
    uint32_t infoSize;
    uint32_t orientation;
};
static_assert(sizeof(OrientationEvent) == 80);

const mach_msg_id_t orientationEventId = 0x7B;
const uint32_t orientationEventType = 50 | 0x20000;
const mach_msg_timeout_t orientationSendTimeoutMs = 1000;

// dtuhidd in the simulator takes HID events from CoreDevice. The hinge of a foldable
// device is set like Xcode's hinge slider does: as a vendor defined event that dtuhidd
// forwards to locationd. Its digitizer addresses each screen of a foldable device.
const char vendorDefinedService[] = "com.apple.coredevice.feature.remote.hid.vendordefined";
const char digitizerService[] = "com.apple.coredevice.feature.remote.hid.digitizer";
const uint64_t hingeUsagePage = 0xff61;
const uint64_t hingeUsage = 0x5b;
const int activeScreenCheckMs = 250;

// backboardd and SpringBoard in the simulator publish the device orientation and the
// position of the ring/silent switch as the state of these Darwin notifications. The
// orientation uses the values of DeviceOrientation, and is 0 until the device was turned.
const char orientationNotification[] = "com.apple.backboardd.orientation";
const char ringerNotification[] = "com.apple.springboard.ringerstate";
const uint32_t telephonyUsagePage = 0x0b;
const uint32_t ringerSwitchUsage = 0x2e;
const int activeScreenChecksAfterHinge = 12;

using EndpointFunction = xpc_endpoint_t (*)(mach_port_t port);
using EnableSimToHostFunction = void (*)(xpc_connection_t connection);

class SimulatorKit
{
public:
    MouseMessageFunction mouseMessage = nullptr;
    ButtonMessageFunction buttonMessage = nullptr;
    KeyboardMessageFunction keyboardMessage = nullptr;
    HIDMessageFunction hidMessage = nullptr;
};

static SimulatorKit &simulatorKit()
{
    static SimulatorKit functions;
    return functions;
}

static Result<> loadSimulatorFrameworks(const FilePath &developerDir)
{
    static bool loaded = false;
    if (loaded)
        return ResultOk;

    const FilePath coreSimulator = FilePath::fromString(
        "/Library/Developer/PrivateFrameworks/CoreSimulator.framework/CoreSimulator");
    if (!dlopen(coreSimulator.path().toUtf8().constData(), RTLD_NOW))
        return ResultError(Tr::tr("Cannot load %1.").arg(coreSimulator.toUserOutput()));

    const FilePath simulatorKitCandidates[] = {
        developerDir.parentDir().pathAppended(
            "SharedFrameworks/SimulatorKit.framework/SimulatorKit"),
        developerDir.pathAppended("Library/PrivateFrameworks/SimulatorKit.framework/SimulatorKit"),
    };
    for (const FilePath &candidate : simulatorKitCandidates) {
        if (!candidate.exists())
            continue;
        void *handle = dlopen(candidate.path().toUtf8().constData(), RTLD_NOW);
        if (!handle)
            continue;
        SimulatorKit &functions = simulatorKit();
        functions.mouseMessage = reinterpret_cast<MouseMessageFunction>(
            dlsym(handle, "IndigoHIDMessageForMouseNSEvent"));
        functions.buttonMessage = reinterpret_cast<ButtonMessageFunction>(
            dlsym(handle, "IndigoHIDMessageForButton"));
        functions.keyboardMessage = reinterpret_cast<KeyboardMessageFunction>(
            dlsym(handle, "IndigoHIDMessageForKeyboardNSEvent"));
        functions.hidMessage = reinterpret_cast<HIDMessageFunction>(
            dlsym(handle, "IndigoHIDMessageForHIDArbitrary"));
        loaded = true;
        return ResultOk;
    }
    return ResultError(Tr::tr("Cannot find SimulatorKit in %1.").arg(developerDir.toUserOutput()));
}

// The notification whose state tells whether a switch is down.
static const char *switchNotification(const DeviceChrome::Button &button)
{
    if (button.isSwitch && button.usagePage == telephonyUsagePage
        && button.usage == ringerSwitchUsage) {
        return ringerNotification;
    }
    return nullptr;
}

// The devices that are open, so that views of the same simulator share one. A device
// closes, and stops receiving frames, when the last of them lets it go.
static QHash<QString, std::weak_ptr<SimulatorDevice>> &openDevices()
{
    static GuardedObject<QHash<QString, std::weak_ptr<SimulatorDevice>>> devices;
    return devices;
}

DeviceOrientation deviceOrientationForInterface(unsigned interfaceOrientation)
{
    switch (interfaceOrientation) {
    case 2:
        return DeviceOrientation::PortraitUpsideDown;
    case 3:
        return DeviceOrientation::LandscapeRight;
    case 4:
        return DeviceOrientation::LandscapeLeft;
    default:
        return DeviceOrientation::Portrait;
    }
}

qreal rotationForOrientation(DeviceOrientation orientation)
{
    switch (orientation) {
    case DeviceOrientation::LandscapeLeft:
        return -90;
    case DeviceOrientation::LandscapeRight:
        return 90;
    case DeviceOrientation::PortraitUpsideDown:
        return 180;
    case DeviceOrientation::Portrait:
        break;
    }
    return 0;
}

QTransform displayTransformFor(const QSize &screenPixels, DeviceOrientation orientation)
{
    return QImage::trueMatrix(QTransform().rotate(rotationForOrientation(orientation)),
                              screenPixels.width(), screenPixels.height());
}

qreal turningScale(const QSizeF &deviceSize, const QSizeF &bounds, qreal degrees)
{
    const qreal cos = std::abs(std::cos(qDegreesToRadians(degrees)));
    const qreal sin = std::abs(std::sin(qDegreesToRadians(degrees)));
    const QSizeF turned(deviceSize.width() * cos + deviceSize.height() * sin,
                        deviceSize.width() * sin + deviceSize.height() * cos);
    if (turned.isEmpty())
        return 1;
    return qMin(bounds.width() / turned.width(), bounds.height() / turned.height());
}

class DtuhidConnection
{
public:
    xpc_connection_t connection = nullptr;
    mach_port_t port = MACH_PORT_NULL;
};

class DeviceScreen
{
public:
    ~DeviceScreen()
    {
        if (screen && registration)
            [screen unregisterScreenCallbacksWithUUID:registration];
        [surface release];
        [registration release];
        [screen release];
        [deviceScreen release];
    }

    void setSurface(IOSurface *newSurface, bool hasAlpha)
    {
        if (newSurface && IOSurfaceGetPixelFormat((IOSurfaceRef)newSurface) != bgraPixelFormat) {
            QTC_CHECK(false);
            newSurface = nil;
        }
        [newSurface retain];
        [surface release];
        surface = newSurface;
        surfaceHasAlpha = surface && hasAlpha;
        surfaceSize = surface ? QSize(int(IOSurfaceGetWidth((IOSurfaceRef)surface)),
                                      int(IOSurfaceGetHeight((IOSurfaceRef)surface)))
                              : QSize();
    }

    // A screen that is switched off, like the inner one of a folded device, stays black.
    bool isBlack() const
    {
        if (!surface)
            return true;
        const auto ref = (IOSurfaceRef)surface;
        if (IOSurfaceLock(ref, kIOSurfaceLockReadOnly, nullptr) != kIOReturnSuccess)
            return true;
        const auto base = static_cast<const uchar *>(IOSurfaceGetBaseAddress(ref));
        const size_t bytesPerRow = IOSurfaceGetBytesPerRow(ref);
        bool black = true;
        const int steps = 16;
        for (int y = 0; y < steps && black; ++y) {
            const uchar *row = base + size_t(surfaceSize.height() * (2 * y + 1) / (2 * steps))
                                          * bytesPerRow;
            for (int x = 0; x < steps && black; ++x) {
                const uchar *pixel = row + size_t(surfaceSize.width() * (2 * x + 1) / (2 * steps)) * 4;
                black = pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0;
            }
        }
        IOSurfaceUnlock(ref, kIOSurfaceLockReadOnly, nullptr);
        return black;
    }

    QImage frame() const
    {
        return QImage(static_cast<const uchar *>(IOSurfaceGetBaseAddress((IOSurfaceRef)surface)),
                      surfaceSize.width(),
                      surfaceSize.height(),
                      qsizetype(IOSurfaceGetBytesPerRow((IOSurfaceRef)surface)),
                      surfaceHasAlpha ? QImage::Format_ARGB32_Premultiplied
                                      : QImage::Format_RGB32);
    }

    unsigned screenId = 0;
    id deviceScreen = nil;
    id screen = nil;
    NSUUID *registration = nil;
    IOSurface *surface = nil;
    bool surfaceHasAlpha = false;
    QSize surfaceSize;
    std::optional<DeviceChrome> chrome;
    unsigned interfaceOrientation = 0;
};

class SimulatorDevicePrivate
{
public:
    ~SimulatorDevicePrivate()
    {
        for (id token : notificationTokens) {
            if ([token respondsToSelector:@selector(invalidate)])
                [token invalidate];
            [token release];
        }
        for (const QByteArray &service : dtuhidConnections.keys())
            closeDtuhidConnection(service);
        screens.clear();
        [hidClient release];
        [bootedAt release];
        [device release];
    }

    Result<> attach(SimulatorDevice *q, const QString &udid);
    Result<> addScreen(SimulatorDevice *q, unsigned screenId, Class deviceScreenClass,
                       id deviceType);
    bool isBooted() const
    {
        return [device respondsToSelector:@selector(state)] && [device state] == bootedState;
    }

    // The screens, their frames and the input client belong to one boot of the device.
    bool isAttachedBoot() const
    {
        if (!isBooted())
            return false;
        NSDate *lastBooted = [device respondsToSelector:@selector(lastBootedAt)]
                                 ? [device lastBootedAt]
                                 : nil;
        return lastBooted == bootedAt || [lastBooted isEqualToDate:bootedAt];
    }

    DeviceScreen &active() const { return *screens.at(activeScreen); }
    std::optional<uint64_t> notificationState(const char *name) const;
    std::optional<DeviceOrientation> simulatorOrientation() const;
    void observeNotification(const char *name, void (SimulatorDevicePrivate::*update)());
    void followOrientation();
    void followSwitches();
    void updateActiveScreen();
    void scheduleActiveScreenChecks(int count);

    Result<xpc_connection_t> dtuhidConnection(const char *service);
    void closeDtuhidConnection(const QByteArray &service);
    Result<> sendToDtuhid(const char *service, const char *messageType, xpc_object_t payload);
    Result<> sendDigitizerEvent(TouchPhase phase, const QPointF &nativePixel);

    void send(void *message)
    {
        if (!message)
            return;
        [hidClient sendWithMessage:message
                      freeWhenDone:YES
                   completionQueue:dispatch_get_main_queue()
                        completion:^(NSError *error) {
                            if (error) {
                                qCDebug(iosLog) << "Cannot send input to the simulator:"
                                                << QString::fromNSString(error.localizedDescription);
                            }
                        }];
    }

    void sendKeyCode(ushort keyCode, bool down)
    {
        @autoreleasepool {
            NSEvent *event = [NSEvent keyEventWithType:down ? NSEventTypeKeyDown : NSEventTypeKeyUp
                                              location:NSZeroPoint
                                         modifierFlags:0
                                             timestamp:0
                                          windowNumber:0
                                               context:nil
                                            characters:@""
                           charactersIgnoringModifiers:@""
                                             isARepeat:NO
                                               keyCode:keyCode];
            if (event)
                send(simulatorKit().keyboardMessage(event));
        }
    }

    void sendButton(const DeviceChrome::Button &button, uint32_t operation)
    {
        if (hidClient && simulatorKit().hidMessage) {
            send(simulatorKit().hidMessage(hardwareButtonTarget, button.usagePage, button.usage,
                                           operation));
        }
    }

    bool canType() const { return hidClient && simulatorKit().keyboardMessage; }

    QSizeF screenPoints() const
    {
        const QSize size = active().surfaceSize;
        return screenScale > 0 ? QSizeF(size) / screenScale : QSizeF(size);
    }

    QSizeF canvasSize(bool withChrome) const
    {
        const std::optional<DeviceChrome> &chrome = active().chrome;
        return withChrome && chrome ? chrome->canvasSize(screenPoints()) : screenPoints();
    }

    QRectF screenRect(bool withChrome) const
    {
        const std::optional<DeviceChrome> &chrome = active().chrome;
        return withChrome && chrome ? chrome->screenRect(screenPoints())
                                    : QRectF(QPointF(), screenPoints());
    }

    qreal rotation() const { return rotationForOrientation(orientation); }

    QTransform displayTransform() const
    {
        return displayTransformFor(active().surfaceSize, orientation);
    }

    SimulatorDevice *q = nullptr;
    QString udid;
    id device = nil;
    NSDate *bootedAt = nil;
    id hidClient = nil;
    std::vector<std::unique_ptr<DeviceScreen>> screens;
    int activeScreen = 0;
    int pendingScreenChecks = 0;
    QTimer screenCheckTimer;
    qreal screenScale = 0;
    DeviceOrientation orientation = DeviceOrientation::Portrait;
    QSet<int> pressedButtons;
    QSet<ushort> pressedKeys;
    QHash<QByteArray, DtuhidConnection> dtuhidConnections;
    std::vector<id> notificationTokens;
};

Result<> SimulatorDevicePrivate::addScreen(SimulatorDevice *q, unsigned screenId,
                                           Class deviceScreenClass, id deviceType)
{
    id deviceScreen = [[deviceScreenClass alloc] initWithDevice:device screenID:screenId];
    id simScreen = [deviceScreen screen];
    if (!simScreen
        || ![simScreen respondsToSelector:@selector(registerScreenCallbacksWithUUID:callbackQueue:
                                                    frameCallback:surfacesChangedCallback:
                                                    propertiesChangedCallback:)]) {
        [deviceScreen release];
        return ResultError(Tr::tr("Cannot access the screen of simulator %1.").arg(udid));
    }
    id properties = [simScreen respondsToSelector:@selector(screenProperties)]
                        ? [simScreen screenProperties]
                        : nil;
    if (screenId != mainScreenId) {
        const bool integrated = [properties respondsToSelector:@selector(screenType)]
                                && [properties screenType] == integratedScreenType
                                && [properties respondsToSelector:@selector(pixelSize)]
                                && [properties pixelSize].width > 0;
        if (!integrated) {
            [deviceScreen release];
            return ResultError(QString());
        }
    }

    auto screen = std::make_unique<DeviceScreen>();
    screen->screenId = screenId;
    screen->deviceScreen = deviceScreen;
    screen->screen = [simScreen retain];
    screen->registration = [[NSUUID alloc] init];
    NSString *chromeId = [properties respondsToSelector:@selector(chromeIdentifier)]
                             ? [properties chromeIdentifier]
                             : nil;
    if (!chromeId && [deviceType respondsToSelector:@selector(chromeIdentifier)])
        chromeId = [deviceType chromeIdentifier];
    if (chromeId)
        screen->chrome = DeviceChrome::find(QString::fromNSString(chromeId));
    if ([properties respondsToSelector:@selector(uiOrientation)])
        screen->interfaceOrientation = [properties uiOrientation];

    const int index = int(screens.size());
    const QPointer<SimulatorDevice> guard(q);
    [screen->screen registerScreenCallbacksWithUUID:screen->registration
        callbackQueue:dispatch_get_main_queue()
        frameCallback:^{
            if (!guard)
                return;
            if (guard->d->activeScreen == index)
                emit guard->frameChanged();
            else if (guard->d->screens.size() > 1)
                guard->d->scheduleActiveScreenChecks(1);
        }
        surfacesChangedCallback:^(IOSurface *unmasked, IOSurface *masked) {
            if (!guard)
                return;
            DeviceScreen &changed = *guard->d->screens.at(index);
            if (masked)
                changed.setSurface(masked, true);
            else
                changed.setSurface(unmasked, false);
            guard->d->updateActiveScreen();
            emit guard->layoutChanged();
            emit guard->frameChanged();
        }
        propertiesChangedCallback:^(id changedProperties) {
            if (!guard || ![changedProperties respondsToSelector:@selector(uiOrientation)])
                return;
            DeviceScreen &changed = *guard->d->screens.at(index);
            const unsigned interfaceOrientation = [changedProperties uiOrientation];
            if (interfaceOrientation == changed.interfaceOrientation)
                return;
            changed.interfaceOrientation = interfaceOrientation;
            // The orientation stays the one the device is held in. Only the screen a
            // fold just switched to may report how it is mounted, also shortly after.
            if (guard->d->activeScreen == index && guard->d->pendingScreenChecks > 0) {
                guard->d->orientation = deviceOrientationForInterface(interfaceOrientation);
                emit guard->layoutChanged();
            }
        }];
    screens.push_back(std::move(screen));
    return ResultOk;
}

// The configured Xcode is only known once the kits are set up after startup.
static FilePath developerDirectory()
{
    if (const FilePath configured = IosConfigurations::developerPath(); !configured.isEmpty())
        return configured;
    Process xcodeSelect;
    xcodeSelect.setCommand({"/usr/bin/xcode-select", {"--print-path"}});
    using namespace std::chrono_literals;
    xcodeSelect.runBlocking(5s);
    if (xcodeSelect.result() != ProcessResult::FinishedWithSuccess)
        return {};
    return FilePath::fromUserInput(xcodeSelect.cleanedStdOut().trimmed());
}

// The set of simulator devices that Xcode and simctl show. The service context of
// CoreSimulator keeps it alive.
static Result<id> defaultDeviceSet()
{
    const FilePath developerDir = developerDirectory();
    if (developerDir.isEmpty())
        return ResultError(Tr::tr("No Xcode installation found."));
    if (const Result<> loaded = loadSimulatorFrameworks(developerDir); !loaded)
        return ResultError(loaded.error());

    Class contextClass = NSClassFromString(@"SimServiceContext");
    if (![contextClass respondsToSelector:@selector(sharedServiceContextForDeveloperDir:error:)]) {
        return ResultError(Tr::tr("This version of Xcode does not provide the simulator "
                                  "device interface."));
    }
    NSError *error = nil;
    id context = [contextClass sharedServiceContextForDeveloperDir:developerDir.path().toNSString()
                                                             error:&error];
    id deviceSet = [context defaultDeviceSetWithError:&error];
    if (!deviceSet) {
        return ResultError(Tr::tr("Cannot access the simulator devices: %1")
                               .arg(QString::fromNSString(error.localizedDescription)));
    }
    return deviceSet;
}

Result<> SimulatorDevicePrivate::attach(SimulatorDevice *device_q, const QString &deviceUdid)
{
    q = device_q;
    @autoreleasepool {
        const Result<id> deviceSet = defaultDeviceSet();
        if (!deviceSet)
            return ResultError(deviceSet.error());
        Class deviceScreenClass = NSClassFromString(@"SimulatorKit.SimDeviceScreen");
        if (![deviceScreenClass instancesRespondToSelector:@selector(initWithDevice:screenID:)]) {
            return ResultError(Tr::tr("This version of Xcode does not provide the simulator "
                                      "screen interface."));
        }

        NSError *error = nil;
        NSUUID *uuid = [[[NSUUID alloc] initWithUUIDString:deviceUdid.toNSString()] autorelease];
        id simDevice = uuid ? [[*deviceSet devicesByUDID] objectForKey:uuid] : nil;
        if (!simDevice)
            return ResultError(Tr::tr("Simulator %1 not found.").arg(deviceUdid));
        device = [simDevice retain];
        if ([device respondsToSelector:@selector(lastBootedAt)])
            bootedAt = [[device lastBootedAt] retain];
        udid = deviceUdid;
        if ([device respondsToSelector:@selector(state)] && !isBooted())
            return ResultError(Tr::tr("Simulator %1 is not running.").arg(deviceUdid));

        id deviceType = [device respondsToSelector:@selector(deviceType)] ? [device deviceType] : nil;
        if ([deviceType respondsToSelector:@selector(mainScreenScale)])
            screenScale = [deviceType mainScreenScale];

        if (const Result<> added = addScreen(q, mainScreenId, deviceScreenClass, deviceType); !added)
            return added;
        // Foldable devices have a second integrated screen.
        for (unsigned screenId = mainScreenId + 1; screenId <= lastScreenId; ++screenId)
            addScreen(q, screenId, deviceScreenClass, deviceType);

        // Until the device was turned, the interface orientation the screen reports is
        // the closest available guess for the device orientation.
        orientation = simulatorOrientation().value_or(
            deviceOrientationForInterface(active().interfaceOrientation));

        Class hidClientClass = NSClassFromString(@"SimulatorKit.SimDeviceLegacyHIDClient");
        if (hidClientClass && [hidClientClass instancesRespondToSelector:@selector(initWithDevice:error:)]
            && [hidClientClass instancesRespondToSelector:@selector(
                   sendWithMessage:freeWhenDone:completionQueue:completion:)]) {
            hidClient = [[hidClientClass alloc] initWithDevice:device error:&error];
        }
        if (!hidClient) {
            qCDebug(iosLog) << "Cannot send input to simulator" << deviceUdid << ":"
                            << QString::fromNSString(error.localizedDescription);
        }
    }

    followSwitches();
    observeNotification(orientationNotification, &SimulatorDevicePrivate::followOrientation);
    observeNotification(ringerNotification, &SimulatorDevicePrivate::followSwitches);

    screenCheckTimer.setInterval(activeScreenCheckMs);
    QObject::connect(&screenCheckTimer, &QTimer::timeout, q, [this] {
        updateActiveScreen();
        if (--pendingScreenChecks <= 0)
            screenCheckTimer.stop();
    });
    return ResultOk;
}

void SimulatorDevicePrivate::updateActiveScreen()
{
    if (screens.size() < 2 || !active().isBlack())
        return;
    for (int i = 0; i < int(screens.size()); ++i) {
        if (i == activeScreen || screens.at(i)->isBlack())
            continue;
        activeScreen = i;
        orientation = deviceOrientationForInterface(active().interfaceOrientation);
        followSwitches();
        emit q->layoutChanged();
        emit q->frameChanged();
        return;
    }
}

std::optional<uint64_t> SimulatorDevicePrivate::notificationState(const char *name) const
{
    if (![device respondsToSelector:@selector(darwinNotificationGetState:name:error:)])
        return {};
    uint64_t state = 0;
    if (![device darwinNotificationGetState:&state name:@(name) error:nil])
        return {};
    return state;
}

std::optional<DeviceOrientation> SimulatorDevicePrivate::simulatorOrientation() const
{
    const std::optional<uint64_t> state = notificationState(orientationNotification);
    if (!state || *state < uint64_t(DeviceOrientation::Portrait)
        || *state > uint64_t(DeviceOrientation::LandscapeRight)) {
        return {};
    }
    return DeviceOrientation(*state);
}

// Calls update whenever the simulator posts the notification. The observation lasts
// as long as its token.
void SimulatorDevicePrivate::observeNotification(const char *name,
                                                 void (SimulatorDevicePrivate::*update)())
{
    if (![device respondsToSelector:@selector(observeDarwinNotification:onQueue:handler:
                                              completionHandler:)]) {
        return;
    }
    const QPointer<SimulatorDevice> guard(q);
    [device observeDarwinNotification:@(name)
        onQueue:dispatch_get_main_queue()
        handler:^(id) {
            if (guard)
                (guard->d->*update)();
        }
        completionHandler:^(id token) {
            [token retain];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (guard) {
                    guard->d->notificationTokens.push_back(token);
                    return;
                }
                if ([token respondsToSelector:@selector(invalidate)])
                    [token invalidate];
                [token release];
            });
        }];
}

// The screens of a foldable device are mounted at different angles, so there the
// orientation is the one the active screen reports.
void SimulatorDevicePrivate::followOrientation()
{
    if (screens.size() > 1)
        return;
    const std::optional<DeviceOrientation> current = simulatorOrientation();
    if (!current || *current == orientation)
        return;
    orientation = *current;
    emit q->layoutChanged();
}

void SimulatorDevicePrivate::followSwitches()
{
    const std::optional<DeviceChrome> &chrome = active().chrome;
    if (!chrome)
        return;
    const QList<DeviceChrome::Button> buttons = chrome->buttons();
    QSet<int> pressed = pressedButtons;
    for (int index = 0; index < buttons.size(); ++index) {
        const char *name = switchNotification(buttons.at(index));
        const std::optional<uint64_t> state = name ? notificationState(name) : std::nullopt;
        if (!state)
            continue;
        if (*state != 0)
            pressed.insert(index);
        else
            pressed.remove(index);
    }
    if (pressed == pressedButtons)
        return;
    pressedButtons = pressed;
    emit q->layoutChanged();
}

void SimulatorDevicePrivate::scheduleActiveScreenChecks(int count)
{
    pendingScreenChecks = qMax(pendingScreenChecks, count);
    if (!screenCheckTimer.isActive())
        screenCheckTimer.start();
}

Result<xpc_connection_t> SimulatorDevicePrivate::dtuhidConnection(const char *service)
{
    const QByteArray key(service);
    if (const auto it = dtuhidConnections.constFind(key); it != dtuhidConnections.constEnd())
        return it->connection;
    static const auto createEndpoint = reinterpret_cast<EndpointFunction>(
        dlsym(RTLD_DEFAULT, "xpc_endpoint_create_mach_port_4sim"));
    static const auto enableSimToHost = reinterpret_cast<EnableSimToHostFunction>(
        dlsym(RTLD_DEFAULT, "xpc_connection_enable_sim2host_4sim"));
    if (!createEndpoint || !enableSimToHost)
        return ResultError(Tr::tr("This version of macOS cannot connect to simulator services."));

    DtuhidConnection dtuhid;
    @autoreleasepool {
        NSError *error = nil;
        dtuhid.port = [device respondsToSelector:@selector(lookup:error:)]
                          ? [device lookup:@(service) error:&error]
                          : MACH_PORT_NULL;
        if (dtuhid.port == MACH_PORT_NULL) {
            return ResultError(Tr::tr("The simulator does not provide %1: %2")
                                   .arg(QString::fromLatin1(service),
                                        QString::fromNSString(error.localizedDescription)));
        }
    }
    xpc_endpoint_t endpoint = createEndpoint(dtuhid.port);
    dtuhid.connection = xpc_connection_create_from_endpoint(endpoint);
    xpc_release(endpoint);
    enableSimToHost(dtuhid.connection);
    xpc_connection_set_target_queue(dtuhid.connection, dispatch_get_main_queue());
    const QPointer<SimulatorDevice> guard(q);
    xpc_connection_t connection = dtuhid.connection;
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        if (xpc_get_type(event) != XPC_TYPE_ERROR || !guard
            || guard->d->dtuhidConnections.value(key).connection != connection) {
            return;
        }
        qCDebug(iosLog) << "The simulator's connection to" << key << "ended.";
        guard->d->closeDtuhidConnection(key);
    });
    xpc_connection_resume(connection);
    dtuhidConnections.insert(key, dtuhid);
    return connection;
}

void SimulatorDevicePrivate::closeDtuhidConnection(const QByteArray &service)
{
    const DtuhidConnection dtuhid = dtuhidConnections.take(service);
    if (dtuhid.connection) {
        xpc_connection_cancel(dtuhid.connection);
        xpc_release(dtuhid.connection);
    }
    if (dtuhid.port != MACH_PORT_NULL)
        mach_port_deallocate(mach_task_self(), dtuhid.port);
}

Result<> SimulatorDevicePrivate::sendToDtuhid(const char *service, const char *messageType,
                                              xpc_object_t payload)
{
    const Result<xpc_connection_t> connection = dtuhidConnection(service);
    if (!connection)
        return ResultError(connection.error());
    xpc_object_t message = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_string(message, "messageType", messageType);
    xpc_dictionary_set_bool(message, "isBarrier", false);
    xpc_dictionary_set_string(message, "featureIdentifier", service);
    xpc_dictionary_set_value(message, "payload", payload);
    xpc_connection_send_message(*connection, message);
    xpc_release(message);
    return ResultOk;
}

// The digitizer takes points relative to the screen's size, and event types
// 0 for down, 1 for move and 2 for up.
Result<> SimulatorDevicePrivate::sendDigitizerEvent(TouchPhase phase, const QPointF &nativePixel)
{
    const DeviceScreen &screen = active();
    if (screen.surfaceSize.isEmpty())
        return ResultError(Tr::tr("The simulator screen has no content yet."));
    xpc_object_t point = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_double(point, "x", qBound(0.0, nativePixel.x() / screen.surfaceSize.width(), 1.0));
    xpc_dictionary_set_double(point, "y", qBound(0.0, nativePixel.y() / screen.surfaceSize.height(), 1.0));
    xpc_object_t payload = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_value(payload, "pointOne", point);
    uint64_t eventType = 1;
    if (phase == TouchPhase::Begin)
        eventType = 0;
    else if (phase == TouchPhase::End)
        eventType = 2;
    xpc_dictionary_set_uint64(payload, "eventType", eventType);
    xpc_dictionary_set_uint64(payload, "edge", 0);
    xpc_dictionary_set_uint64(payload, "target", screen.screenId);
    const Result<> sent = sendToDtuhid(digitizerService, "IndigoDigitizerEvent", payload);
    xpc_release(payload);
    xpc_release(point);
    if (!sent)
        return ResultError(Tr::tr("Cannot send a touch to the simulator: %1").arg(sent.error()));
    return ResultOk;
}

SimulatorDevice::SimulatorDevice()
    : d(new SimulatorDevicePrivate)
{}

SimulatorDevice::~SimulatorDevice()
{
    delete d;
}

Result<std::shared_ptr<SimulatorDevice>> SimulatorDevice::open(const QString &udid)
{
    QHash<QString, std::weak_ptr<SimulatorDevice>> &devices = openDevices();
    if (const std::shared_ptr<SimulatorDevice> existing = devices.value(udid).lock()) {
        if (existing->d->isAttachedBoot())
            return existing;
    }
    devices.removeIf([](const auto &entry) { return entry.value().expired(); });
    std::shared_ptr<SimulatorDevice> device(new SimulatorDevice);
    if (const Result<> attached = device->d->attach(device.get(), udid); !attached)
        return ResultError(attached.error());
    devices.insert(udid, device);
    return device;
}

QString SimulatorDevice::udid() const
{
    return d->udid;
}

// Which screen of a foldable device is active is known once all of them delivered a frame.
bool SimulatorDevice::hasFrame() const
{
    return std::all_of(d->screens.cbegin(), d->screens.cend(),
                       [](const std::unique_ptr<DeviceScreen> &screen) { return screen->surface; });
}

unsigned SimulatorDevice::activeScreenId() const
{
    return d->active().screenId;
}

QImage SimulatorDevice::screenshot() const
{
    const DeviceScreen &screen = d->active();
    if (!screen.surface)
        return {};
    const auto surface = (IOSurfaceRef)screen.surface;
    if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr) != kIOReturnSuccess)
        return {};
    // Without a rotation, transformed() returns the frame itself, which shares the surface.
    const qreal rotation = d->rotation();
    const QImage copy = qFuzzyIsNull(rotation)
                            ? screen.frame().copy()
                            : screen.frame().transformed(QTransform().rotate(rotation));
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
    return copy;
}

QImage SimulatorDevice::renderDevice(qreal pixelsPerPoint) const
{
    const QSizeF canvas = d->canvasSize(true);
    const bool sideways = d->orientation == DeviceOrientation::LandscapeLeft
                          || d->orientation == DeviceOrientation::LandscapeRight;
    const QSize size = ((sideways ? canvas.transposed() : canvas) * pixelsPerPoint).toSize();
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    ChromeCache cache;
    paint(painter, QRectF(image.rect()), 1, true, cache);
    return image;
}

QTransform SimulatorDevice::canvasTransform(const QRectF &bounds, bool withChrome) const
{
    const QSizeF canvas = d->canvasSize(withChrome);
    if (canvas.isEmpty())
        return {};
    const qreal angle = d->rotation();
    const QSizeF rotated = qFuzzyIsNull(std::fmod(angle, 180)) ? canvas : canvas.transposed();
    const qreal scale = rotated.scaled(bounds.size(), Qt::KeepAspectRatio).width()
                        / rotated.width();
    const QPointF center = bounds.center();
    QTransform transform;
    transform.translate(center.x(), center.y());
    transform.rotate(angle);
    transform.scale(scale, scale);
    transform.translate(-canvas.width() / 2, -canvas.height() / 2);
    return transform;
}

/*!
    Returns the rectangle in \a bounds that the device covers.
*/
QRectF SimulatorDevice::deviceRect(const QRectF &bounds, bool withChrome) const
{
    return canvasTransform(bounds, withChrome)
        .mapRect(QRectF(QPointF(), d->canvasSize(withChrome)));
}

void SimulatorDevice::paint(QPainter &painter, const QRectF &bounds, qreal devicePixelRatio,
                            bool withChrome, ChromeCache &cache) const
{
    const DeviceScreen &screen = d->active();
    if (!screen.surface)
        return;
    const QTransform transform = canvasTransform(bounds, withChrome);
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setTransform(transform, true);
    if (withChrome && screen.chrome) {
        const QSizeF canvas = d->canvasSize(true);
        const QSizeF points = d->screenPoints();
        const QSize pixelSize = (canvas * std::sqrt(std::abs(transform.determinant()))
                                 * devicePixelRatio).toSize();
        if (cache.image.size() != pixelSize || cache.screen != points
            || cache.screenId != screen.screenId || cache.pressedButtons != d->pressedButtons) {
            cache.image = screen.chrome->render(points, pixelSize, d->pressedButtons);
            cache.screen = points;
            cache.screenId = screen.screenId;
            cache.pressedButtons = d->pressedButtons;
        }
        painter.drawImage(QRectF(QPointF(), canvas), cache.image);
    }
    const auto surface = (IOSurfaceRef)screen.surface;
    if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr) == kIOReturnSuccess) {
        painter.drawImage(d->screenRect(withChrome), screen.frame());
        IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
    }
    painter.restore();
}

bool SimulatorDevice::isOnScreen(const QPointF &canvasPos, bool withChrome) const
{
    return d->active().surface && d->screenRect(withChrome).contains(canvasPos);
}

QPointF SimulatorDevice::canvasToNative(const QPointF &canvasPos, bool withChrome) const
{
    const QRectF screen = d->screenRect(withChrome);
    if (screen.isEmpty())
        return {};
    return (canvasPos - screen.topLeft()) * (d->active().surfaceSize.width() / screen.width());
}

QPointF SimulatorDevice::displayToNative(const QPointF &displayPixel) const
{
    return d->displayTransform().inverted().map(displayPixel);
}

QSize SimulatorDevice::displaySize() const
{
    return d->displayTransform().mapRect(QRect(QPoint(), d->active().surfaceSize)).size();
}

int SimulatorDevice::buttonAt(const QPointF &canvasPos) const
{
    const std::optional<DeviceChrome> &chrome = d->active().chrome;
    return chrome ? chrome->buttonAt(d->screenPoints(), canvasPos) : -1;
}

Result<> SimulatorDevice::touch(TouchPhase phase, const QPointF &nativePixel)
{
    // The legacy touch screen target only reaches the inner screen of a foldable device.
    if (isFoldable())
        return d->sendDigitizerEvent(phase, nativePixel);
    if (!d->hidClient || !simulatorKit().mouseMessage)
        return ResultError(Tr::tr("The simulator does not accept touch input."));
    const QSize size = d->active().surfaceSize;
    if (size.isEmpty())
        return ResultError(Tr::tr("The simulator screen has no content yet."));
    NSEventType type = NSEventTypeLeftMouseDragged;
    if (phase == TouchPhase::Begin)
        type = NSEventTypeLeftMouseDown;
    else if (phase == TouchPhase::End)
        type = NSEventTypeLeftMouseUp;
    CGPoint point = CGPointMake(qBound(0.0, nativePixel.x(), qreal(size.width())),
                                qBound(0.0, nativePixel.y(), qreal(size.height())));
    d->send(simulatorKit().mouseMessage(&point, nullptr, touchScreenTarget, type,
                                        CGSizeMake(size.width(), size.height()), 0));
    return ResultOk;
}

bool SimulatorDevice::sendKeyEvent(QKeyEvent *event)
{
    if (!d->canType())
        return false;
    const auto keyCode = ushort(event->nativeVirtualKey());
    // A key that went down in the simulator goes up there, whatever is held with it.
    if (event->type() == QEvent::KeyRelease) {
        if (!d->pressedKeys.remove(keyCode))
            return false;
        d->sendKeyCode(keyCode, false);
        return true;
    }
    // Command shortcuts stay with Qt Creator.
    if (event->modifiers() & Qt::ControlModifier)
        return false;
    // The simulator maps physical keys. Synthesized events carry no key code,
    // and 0 would type an "a".
    if (keyCode == 0 && event->key() != Qt::Key_A)
        return false;
    d->pressedKeys.insert(keyCode);
    d->sendKeyCode(keyCode, true);
    return true;
}

/*!
    Releases the keys that went down in the simulator, so that none stays pressed
    when their releases go elsewhere.
*/
void SimulatorDevice::releaseKeys()
{
    for (const ushort keyCode : std::as_const(d->pressedKeys))
        d->sendKeyCode(keyCode, false);
    d->pressedKeys.clear();
}

Result<> SimulatorDevice::typeText(const QString &text)
{
    if (!d->canType())
        return ResultError(Tr::tr("The simulator does not accept keyboard input."));
    QList<KeyStroke> strokes;
    for (const QChar character : text) {
        const std::optional<KeyStroke> stroke = keyStrokeForCharacter(character);
        if (!stroke) {
            return ResultError(Tr::tr("The character \"%1\" cannot be typed. Only characters "
                                      "of a US keyboard layout are supported.")
                                   .arg(character));
        }
        strokes.append(*stroke);
    }
    for (const KeyStroke &stroke : std::as_const(strokes)) {
        if (stroke.shift)
            d->sendKeyCode(shiftKeyCode, true);
        d->sendKeyCode(stroke.keyCode, true);
        d->sendKeyCode(stroke.keyCode, false);
        if (stroke.shift)
            d->sendKeyCode(shiftKeyCode, false);
    }
    return ResultOk;
}

Result<> SimulatorDevice::pressKey(const QString &key)
{
    if (!d->canType())
        return ResultError(Tr::tr("The simulator does not accept keyboard input."));
    const std::optional<ushort> keyCode = keyCodeForName(key);
    if (!keyCode)
        return ResultError(Tr::tr("Unknown key \"%1\".").arg(key));
    d->sendKeyCode(*keyCode, true);
    d->sendKeyCode(*keyCode, false);
    return ResultOk;
}

QStringList SimulatorDevice::buttonNames() const
{
    QStringList names{homeButtonName};
    if (const std::optional<DeviceChrome> &chrome = d->active().chrome) {
        for (const DeviceChrome::Button &button : chrome->buttons()) {
            if (!names.contains(button.name))
                names.append(button.name);
        }
    }
    return names;
}

Result<> SimulatorDevice::setButtonPressed(const QString &name, bool pressed)
{
    const std::optional<DeviceChrome> &chrome = d->active().chrome;
    const int index = chrome ? chrome->buttonIndex(name) : -1;
    if (index >= 0) {
        if (!d->hidClient || !simulatorKit().hidMessage)
            return ResultError(Tr::tr("The simulator does not accept button input."));
        if (pressed)
            pressButton(index);
        else
            releaseButton(index);
        return ResultOk;
    }
    if (name != homeButtonName) {
        return ResultError(Tr::tr("Unknown button \"%1\". Available buttons: %2.")
                               .arg(name, buttonNames().join(", ")));
    }
    if (!d->hidClient || !simulatorKit().buttonMessage)
        return ResultError(Tr::tr("The simulator does not accept button input."));
    d->send(simulatorKit().buttonMessage(homeButtonKeyCode, pressed ? buttonDown : buttonUp,
                                         hardwareButtonTarget));
    return ResultOk;
}

void SimulatorDevice::pressButton(int index)
{
    const std::optional<DeviceChrome> &chrome = d->active().chrome;
    QTC_ASSERT(chrome, return);
    const QList<DeviceChrome::Button> buttons = chrome->buttons();
    QTC_ASSERT(index >= 0 && index < buttons.size(), return);
    const DeviceChrome::Button &button = buttons.at(index);
    if (button.isSwitch && d->pressedButtons.contains(index)) {
        d->sendButton(button, buttonUp);
        d->pressedButtons.remove(index);
    } else {
        d->sendButton(button, buttonDown);
        d->pressedButtons.insert(index);
    }
    emit layoutChanged();
}

void SimulatorDevice::releaseButton(int index)
{
    const std::optional<DeviceChrome> &chrome = d->active().chrome;
    QTC_ASSERT(chrome, return);
    const QList<DeviceChrome::Button> buttons = chrome->buttons();
    QTC_ASSERT(index >= 0 && index < buttons.size(), return);
    if (buttons.at(index).isSwitch || !d->pressedButtons.contains(index))
        return;
    d->sendButton(buttons.at(index), buttonUp);
    d->pressedButtons.remove(index);
    emit layoutChanged();
}

Result<> SimulatorDevice::setHomeButtonPressed(bool pressed)
{
    return setButtonPressed(homeButtonName, pressed);
}

DeviceOrientation SimulatorDevice::orientation() const
{
    return d->orientation;
}

Result<> SimulatorDevice::setOrientation(DeviceOrientation orientation)
{
    @autoreleasepool {
        NSError *error = nil;
        const mach_port_t port = [d->device respondsToSelector:@selector(lookup:error:)]
                                     ? [d->device lookup:@"PurpleWorkspacePort" error:&error]
                                     : MACH_PORT_NULL;
        if (port == MACH_PORT_NULL) {
            return ResultError(Tr::tr("Cannot rotate the simulator: %1")
                                   .arg(QString::fromNSString(error.localizedDescription)));
        }
        OrientationEvent event = {};
        event.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
        event.header.msgh_size = sizeof(event);
        event.header.msgh_remote_port = port;
        event.header.msgh_id = orientationEventId;
        event.type = orientationEventType;
        event.infoSize = sizeof(event.orientation);
        event.orientation = uint32_t(orientation);
        const mach_msg_return_t result = mach_msg(&event.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
                                                  sizeof(event), 0, MACH_PORT_NULL,
                                                  orientationSendTimeoutMs, MACH_PORT_NULL);
        // A message that timed out comes back with the copied send right.
        if (result == MACH_SEND_TIMED_OUT)
            mach_msg_destroy(&event.header);
        mach_port_deallocate(mach_task_self(), port);
        if (result != KERN_SUCCESS) {
            return ResultError(Tr::tr("Cannot rotate the simulator: %1")
                                   .arg(QString::fromUtf8(mach_error_string(result))));
        }
    }
    d->orientation = orientation;
    emit layoutChanged();
    return ResultOk;
}

void SimulatorDevice::rotateLeft()
{
    DeviceOrientation turned = d->orientation;
    switch (d->orientation) {
    case DeviceOrientation::Portrait:
        turned = DeviceOrientation::LandscapeLeft;
        break;
    case DeviceOrientation::LandscapeLeft:
        turned = DeviceOrientation::PortraitUpsideDown;
        break;
    case DeviceOrientation::PortraitUpsideDown:
        turned = DeviceOrientation::LandscapeRight;
        break;
    case DeviceOrientation::LandscapeRight:
        turned = DeviceOrientation::Portrait;
        break;
    }
    if (const Result<> rotated = setOrientation(turned); !rotated)
        qCDebug(iosLog) << "Cannot rotate simulator" << d->udid << ":" << rotated.error();
}

void SimulatorDevice::rotateRight()
{
    DeviceOrientation turned = d->orientation;
    switch (d->orientation) {
    case DeviceOrientation::Portrait:
        turned = DeviceOrientation::LandscapeRight;
        break;
    case DeviceOrientation::LandscapeRight:
        turned = DeviceOrientation::PortraitUpsideDown;
        break;
    case DeviceOrientation::PortraitUpsideDown:
        turned = DeviceOrientation::LandscapeLeft;
        break;
    case DeviceOrientation::LandscapeLeft:
        turned = DeviceOrientation::Portrait;
        break;
    }
    if (const Result<> rotated = setOrientation(turned); !rotated)
        qCDebug(iosLog) << "Cannot rotate simulator" << d->udid << ":" << rotated.error();
}

bool SimulatorDevice::isFoldable() const
{
    return d->screens.size() > 1;
}

Result<> SimulatorDevice::setHingeAngle(qreal degrees)
{
    if (!isFoldable())
        return ResultError(Tr::tr("The simulator %1 cannot fold.").arg(d->udid));
    if (!(degrees >= 0 && degrees <= 180))
        return ResultError(Tr::tr("The hinge angle must be between 0 and 180 degrees."));
    const QByteArray data = QString("<dict><key>type</key><string>range</string>"
                                    "<key>value</key><integer size=\"64\">0x%1</integer>"
                                    "<key>source</key><string>hinge-slider-control</string>"
                                    "</dict>")
                                .arg(qRound(degrees), 0, 16)
                                .toUtf8();
    xpc_object_t payload = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_uint64(payload, "usagePage", hingeUsagePage);
    xpc_dictionary_set_uint64(payload, "usage", hingeUsage);
    xpc_dictionary_set_uint64(payload, "version", 0);
    xpc_dictionary_set_data(payload, "data", data.constData(), size_t(data.size()));
    const Result<> sent = d->sendToDtuhid(vendorDefinedService, "IndigoVendorDefinedEvent", payload);
    xpc_release(payload);
    if (!sent)
        return sent;
    d->scheduleActiveScreenChecks(activeScreenChecksAfterHinge);
    return ResultOk;
}

class SimulatorStateWatcherPrivate
{
public:
    id deviceSet = nil;
    unsigned long long registration = 0;
};

/*!
    \class Ios::Internal::SimulatorStateWatcher
    \internal

    Emits stateChanged() when a simulator device boots, shuts down or is added or
    removed, whatever started the change.
*/

SimulatorStateWatcher::SimulatorStateWatcher()
    : d(new SimulatorStateWatcherPrivate)
{
    @autoreleasepool {
        const Result<id> deviceSet = defaultDeviceSet();
        if (!deviceSet) {
            qCDebug(iosLog) << "Cannot watch the simulator states:" << deviceSet.error();
            return;
        }
        if (![*deviceSet respondsToSelector:@selector(registerNotificationHandlerOnQueue:handler:)])
            return;
        d->deviceSet = [*deviceSet retain];
        const QPointer<SimulatorStateWatcher> guard(this);
        d->registration = [d->deviceSet
            registerNotificationHandlerOnQueue:dispatch_get_main_queue()
                                       handler:^(NSDictionary *info) {
                                           if (!guard || ![info isKindOfClass:[NSDictionary class]])
                                               return;
                                           id name = info[@"notification"];
                                           if ([name isEqual:@"device_state"]
                                               || [name isEqual:@"availableDevices_changed"]) {
                                               emit guard->stateChanged();
                                           }
                                       }];
    }
}

SimulatorStateWatcher::~SimulatorStateWatcher()
{
    if (d->registration != 0)
        [d->deviceSet unregisterNotificationHandler:d->registration error:nil];
    [d->deviceSet release];
    delete d;
}

} // Ios::Internal
