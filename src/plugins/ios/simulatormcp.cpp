// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "simulatormcp.h"

#include "simulatorcontrol.h"
#include "simulatordevice.h"

#include <mcp/server/toolregistry.h>

#include <utils/async.h>
#include <utils/filepath.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>

using namespace Mcp::Schema;
using namespace Utils;

namespace Ios::Internal {

using Mcp::ToolInterface;
using Mcp::ToolRegistry;

const int frameTimeoutMs = 5000;
const int swipeStepMs = 20;
const int foldSettleMs = 1500;
const int foldTimeoutMs = 3000;
const unsigned coverScreenId = 1;

using DeviceCallback
    = std::function<void(const std::shared_ptr<SimulatorDevice> &, const ToolInterface &)>;

static void finishWith(const ToolInterface &tool, const QJsonObject &result)
{
    tool.finish(CallToolResult{}.isError(false).structuredContent(result));
}

static void finishWithError(const ToolInterface &tool, const QString &message)
{
    tool.finish(ResultError(message));
}

// Opens the device and runs the callback once its screen size is known.
static void withDevice(const QJsonObject &arguments, const ToolInterface &tool,
                       const DeviceCallback &callback)
{
    const Utils::Result<std::shared_ptr<SimulatorDevice>> opened
        = SimulatorDevice::open(arguments.value("udid").toString());
    if (!opened) {
        finishWithError(tool, opened.error());
        return;
    }
    const std::shared_ptr<SimulatorDevice> device = *opened;
    if (device->hasFrame()) {
        callback(device, tool);
        return;
    }
    auto context = new QObject;
    const auto run = [device, tool, callback, context] {
        if (!context->property("done").toBool()) {
            context->setProperty("done", true);
            context->deleteLater();
            if (device->hasFrame())
                callback(device, tool);
            else
                finishWithError(tool, QString("The simulator did not deliver a screen image."));
        }
    };
    QObject::connect(device.get(), &SimulatorDevice::layoutChanged, context, [device, run] {
        if (device->hasFrame())
            run();
    });
    QTimer::singleShot(frameTimeoutMs, context, run);
}

static QString orientationName(DeviceOrientation orientation)
{
    switch (orientation) {
    case DeviceOrientation::PortraitUpsideDown:
        return "portrait_upside_down";
    case DeviceOrientation::LandscapeLeft:
        return "landscape_left";
    case DeviceOrientation::LandscapeRight:
        return "landscape_right";
    case DeviceOrientation::Portrait:
        break;
    }
    return "portrait";
}

static QJsonObject deviceState(const SimulatorDevice &device)
{
    const QSize size = device.displaySize();
    return QJsonObject{{"udid", device.udid()},
                       {"width", size.width()},
                       {"height", size.height()},
                       {"orientation", orientationName(device.orientation())},
                       {"buttons", QJsonArray::fromStringList(device.buttonNames())},
                       {"foldable", device.isFoldable()},
                       {"screen", int(device.activeScreenId())}};
}

static QJsonObject udidProperty()
{
    return QJsonObject{{"type", "string"},
                       {"description", "UDID of a booted simulator, as ios_simulator_list "
                                       "reports it."}};
}

static QJsonObject integerProperty(const QString &description)
{
    return QJsonObject{{"type", "integer"}, {"description", description}};
}

static const char coordinatesNote[]
    = "Coordinates are pixels of the screen image that ios_simulator_screenshot returns "
      "without the device frame, with the origin at its top left, so they follow the "
      "device's orientation.";

static void registerListTool()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_list")
            .title("List the iOS simulators")
            .description("Lists the available iOS simulator devices with their UDID, name, "
                         "runtime and state (\"Booted\", \"Shutdown\", ...). Only booted "
                         "simulators can be driven by the other ios_simulator_ tools.")
            .annotations(ToolAnnotations{}.readOnlyHint(true)),
        [](const CallToolRequestParams &, const ToolInterface &tool) -> Utils::Result<> {
            SimulatorControl::updateAvailableSimulators([tool] {
                QJsonArray devices;
                for (const SimulatorInfo &info : SimulatorControl::availableSimulators()) {
                    devices.append(QJsonObject{{"udid", info.identifier},
                                               {"name", info.name},
                                               {"runtime", info.runtime.version},
                                               {"state", info.state}});
                }
                finishWith(tool, QJsonObject{{"devices", devices}});
            });
            return ResultOk;
        });
}

static void registerBootTools()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_boot")
            .title("Boot an iOS simulator")
            .description("Boots the simulator and returns once it has booted. No simulator "
                         "window is opened; use ios_simulator_screenshot to see the screen.")
            .inputSchema(Tool::InputSchema{}.addProperty("udid", udidProperty()).addRequired("udid"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).idempotentHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QString udid = params.argumentsAsObject().value("udid").toString();
            Utils::onFinished(Utils::asyncRun(bootSimulator, udid), qApp,
                              [tool, udid](const QFuture<SimulatorControl::Response> &future) {
                                  const SimulatorControl::Response response = future.result();
                                  if (!response)
                                      finishWithError(tool, response.error());
                                  else
                                      finishWith(tool, QJsonObject{{"udid", udid}, {"booted", true}});
                              });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_shutdown")
            .title("Shut down an iOS simulator")
            .description("Shuts the simulator down and returns once it is off.")
            .inputSchema(Tool::InputSchema{}.addProperty("udid", udidProperty()).addRequired("udid"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).destructiveHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QString udid = params.argumentsAsObject().value("udid").toString();
            Utils::onFinished(Utils::asyncRun(shutdownSimulator, udid), qApp,
                              [tool, udid](const QFuture<Utils::Result<>> &future) {
                                  const Utils::Result<> result = future.result();
                                  if (!result)
                                      finishWithError(tool, result.error());
                                  else
                                      finishWith(tool, QJsonObject{{"udid", udid}, {"booted", false}});
                              });
            return ResultOk;
        });
}

static void registerScreenshotTool()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_screenshot")
            .title("Take a screenshot of an iOS simulator")
            .description(
                "Captures the simulator's screen as a PNG, turned the way the device is held. "
                "Its pixels are the coordinate system of ios_simulator_tap and "
                "ios_simulator_swipe. With device_frame the image shows the device with its "
                "frame and buttons instead; such an image is for looking at, not for "
                "coordinates. The result carries width, height, orientation and the names of "
                "the device's buttons, plus base64_png when embedded and path when saved.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("udid", udidProperty())
                    .addProperty("path",
                                 QJsonObject{{"type", "string"},
                                             {"description", "File to save the PNG to."}})
                    .addProperty("embed",
                                 QJsonObject{{"type", "boolean"},
                                             {"description",
                                              "Return the PNG as base64_png. Defaults to true "
                                              "unless path is given."}})
                    .addProperty("device_frame",
                                 QJsonObject{{"type", "boolean"},
                                             {"description",
                                              "Draw the device frame around the screen. "
                                              "Defaults to false."}})
                    .addRequired("udid"))
            .annotations(ToolAnnotations{}.readOnlyHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                const bool withFrame = arguments.value("device_frame").toBool(false);
                const QImage image = withFrame ? device->renderDevice(2) : device->screenshot();
                if (image.isNull()) {
                    finishWithError(tool, QString("Cannot capture the simulator screen."));
                    return;
                }
                QByteArray bytes;
                QBuffer buffer(&bytes);
                buffer.open(QIODevice::WriteOnly);
                image.save(&buffer, "PNG");

                QJsonObject result = deviceState(*device);
                result["width"] = image.width();
                result["height"] = image.height();
                result["device_frame"] = withFrame;
                const QString path = arguments.value("path").toString();
                if (arguments.value("embed").toBool(path.isEmpty()))
                    result["base64_png"] = QString::fromLatin1(bytes.toBase64());
                if (!path.isEmpty()) {
                    const Utils::Result<qint64> written
                        = FilePath::fromUserInput(path).writeFileContents(bytes);
                    if (!written) {
                        finishWithError(tool, written.error());
                        return;
                    }
                    result["path"] = path;
                }
                finishWith(tool, result);
            });
            return ResultOk;
        });
}

static void registerTouchTools()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_tap")
            .title("Tap the iOS simulator screen")
            .description(QString("Touches the screen at x, y and lifts the finger after "
                                 "duration_ms (default 50; use 600 or more for a long press). "
                                 "Returns once the finger is lifted. ")
                         + coordinatesNote)
            .inputSchema(Tool::InputSchema{}
                             .addProperty("udid", udidProperty())
                             .addProperty("x", integerProperty("Horizontal pixel position."))
                             .addProperty("y", integerProperty("Vertical pixel position."))
                             .addProperty("duration_ms",
                                          integerProperty("How long the finger stays down."))
                             .addRequired("udid")
                             .addRequired("x")
                             .addRequired("y"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                const QPointF point = device->displayToNative(
                    QPointF(arguments.value("x").toDouble(), arguments.value("y").toDouble()));
                if (const Utils::Result<> touched = device->touch(TouchPhase::Begin, point);
                    !touched) {
                    finishWithError(tool, touched.error());
                    return;
                }
                QTimer::singleShot(qMax(0, arguments.value("duration_ms").toInt(50)), device.get(),
                                   [device, point, tool] {
                                       if (const Utils::Result<> lifted
                                           = device->touch(TouchPhase::End, point);
                                           !lifted) {
                                           finishWithError(tool, lifted.error());
                                           return;
                                       }
                                       finishWith(tool, deviceState(*device));
                                   });
            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_swipe")
            .title("Swipe across the iOS simulator screen")
            .description(QString("Drags a finger in a straight line from from_x, from_y to "
                                 "to_x, to_y over duration_ms (default 300) and lifts it. "
                                 "Returns once the finger is lifted. ")
                         + coordinatesNote)
            .inputSchema(Tool::InputSchema{}
                             .addProperty("udid", udidProperty())
                             .addProperty("from_x", integerProperty("Start, horizontal."))
                             .addProperty("from_y", integerProperty("Start, vertical."))
                             .addProperty("to_x", integerProperty("End, horizontal."))
                             .addProperty("to_y", integerProperty("End, vertical."))
                             .addProperty("duration_ms",
                                          integerProperty("How long the movement takes."))
                             .addRequired("udid")
                             .addRequired("from_x")
                             .addRequired("from_y")
                             .addRequired("to_x")
                             .addRequired("to_y"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                const QPointF from = device->displayToNative(
                    QPointF(arguments.value("from_x").toDouble(),
                            arguments.value("from_y").toDouble()));
                const QPointF to = device->displayToNative(
                    QPointF(arguments.value("to_x").toDouble(), arguments.value("to_y").toDouble()));
                const int steps
                    = qMax(1, arguments.value("duration_ms").toInt(300) / swipeStepMs);
                if (const Utils::Result<> touched = device->touch(TouchPhase::Begin, from);
                    !touched) {
                    finishWithError(tool, touched.error());
                    return;
                }
                auto timer = new QTimer;
                timer->setInterval(swipeStepMs);
                auto step = std::make_shared<int>(0);
                QObject::connect(timer, &QTimer::timeout, timer, [=] {
                    ++*step;
                    const QPointF point = from + (to - from) * (qreal(*step) / steps);
                    if (*step < steps) {
                        device->touch(TouchPhase::Move, point);
                        return;
                    }
                    const Utils::Result<> lifted = device->touch(TouchPhase::End, point);
                    timer->deleteLater();
                    if (!lifted) {
                        finishWithError(tool, lifted.error());
                        return;
                    }
                    finishWith(tool, deviceState(*device));
                });
                timer->start();
            });
            return ResultOk;
        });
}

static void registerKeyboardTools()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_type_text")
            .title("Type text into the iOS simulator")
            .description("Types the text on the simulator's hardware keyboard into whatever "
                         "has keyboard focus; tap a text field first. Newlines press Return. "
                         "Only characters of a US keyboard layout can be typed; the call fails "
                         "before typing anything if the text has others.")
            .inputSchema(Tool::InputSchema{}
                             .addProperty("udid", udidProperty())
                             .addProperty("text", QJsonObject{{"type", "string"}})
                             .addRequired("udid")
                             .addRequired("text"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                if (const Utils::Result<> typed = device->typeText(arguments.value("text").toString());
                    !typed) {
                    finishWithError(tool, typed.error());
                    return;
                }
                finishWith(tool, deviceState(*device));
            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_press_key")
            .title("Press a key on the iOS simulator")
            .description("Presses and releases one named key on the simulator's hardware "
                         "keyboard.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("udid", udidProperty())
                    .addProperty("key",
                                 QJsonObject{{"type", "string"},
                                             {"enum",
                                              QJsonArray{"return", "tab", "space", "backspace",
                                                         "forwarddelete", "escape", "left",
                                                         "right", "up", "down", "home", "end",
                                                         "pageup", "pagedown"}}})
                    .addRequired("udid")
                    .addRequired("key"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                if (const Utils::Result<> pressed = device->pressKey(arguments.value("key").toString());
                    !pressed) {
                    finishWithError(tool, pressed.error());
                    return;
                }
                finishWith(tool, deviceState(*device));
            });
            return ResultOk;
        });
}

static void registerControlTools()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_press_button")
            .title("Press a hardware button of the iOS simulator")
            .description("Presses a hardware button and releases it after duration_ms "
                         "(default 100). \"home\" works on every device; the others depend on "
                         "the model, and ios_simulator_screenshot lists them, for example "
                         "\"power\", \"volume-up\", \"volume-down\" or \"action\". A switch "
                         "such as \"mute\" toggles.")
            .inputSchema(Tool::InputSchema{}
                             .addProperty("udid", udidProperty())
                             .addProperty("button", QJsonObject{{"type", "string"}})
                             .addProperty("duration_ms",
                                          integerProperty("How long the button stays down."))
                             .addRequired("udid")
                             .addRequired("button"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                const QString button = arguments.value("button").toString();
                if (const Utils::Result<> pressed = device->setButtonPressed(button, true); !pressed) {
                    finishWithError(tool, pressed.error());
                    return;
                }
                QTimer::singleShot(qMax(0, arguments.value("duration_ms").toInt(100)),
                                   device.get(), [device, button, tool] {
                                       device->setButtonPressed(button, false);
                                       finishWith(tool, deviceState(*device));
                                   });
            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_rotate")
            .title("Rotate the iOS simulator")
            .description("Turns the device to the given orientation, as if the user turned it. "
                         "landscape_left is the device turned counter-clockwise. Screens that "
                         "do not support the orientation, like the iPhone home screen, stay "
                         "as they are relative to the device, and then appear sideways.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("udid", udidProperty())
                    .addProperty("orientation",
                                 QJsonObject{{"type", "string"},
                                             {"enum",
                                              QJsonArray{"portrait", "portrait_upside_down",
                                                         "landscape_left", "landscape_right"}}})
                    .addRequired("udid")
                    .addRequired("orientation"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).idempotentHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                const QString name = arguments.value("orientation").toString();
                DeviceOrientation orientation = DeviceOrientation::Portrait;
                if (name == "portrait_upside_down")
                    orientation = DeviceOrientation::PortraitUpsideDown;
                else if (name == "landscape_left")
                    orientation = DeviceOrientation::LandscapeLeft;
                else if (name == "landscape_right")
                    orientation = DeviceOrientation::LandscapeRight;
                if (const Utils::Result<> rotated = device->setOrientation(orientation); !rotated) {
                    finishWithError(tool, rotated.error());
                    return;
                }
                finishWith(tool, deviceState(*device));
            });
            return ResultOk;
        });
}

static void registerFoldTool()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("ios_simulator_fold")
            .title("Fold or unfold a foldable iOS simulator")
            .description("Moves the hinge of a foldable simulator such as the iPhone Duo: "
                         "\"folded\" closes it onto its cover screen, \"half_folded\" and "
                         "\"unfolded\" open it onto its inner screen, or angle sets the hinge "
                         "in degrees (0 to 180). For a posture it returns once the device "
                         "shows the screen of that posture, the cover screen when folded and "
                         "the inner one otherwise; for an angle it waits for the hinge to "
                         "settle. Screenshots, taps and swipes use the screen the result names. "
                         "ios_simulator_screenshot reports whether a device is foldable.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("udid", udidProperty())
                    .addProperty("posture",
                                 QJsonObject{{"type", "string"},
                                             {"enum", QJsonArray{"folded", "half_folded",
                                                                 "unfolded"}}})
                    .addProperty("angle",
                                 QJsonObject{{"type", "number"},
                                             {"description", "Hinge angle in degrees, instead "
                                                             "of a posture."}})
                    .addRequired("udid"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).idempotentHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withDevice(arguments, tool, [arguments](const std::shared_ptr<SimulatorDevice> &device,
                                                    const ToolInterface &tool) {
                qreal angle = -1;
                const QString posture = arguments.value("posture").toString();
                if (arguments.contains("angle"))
                    angle = arguments.value("angle").toDouble(-1);
                else if (posture == "folded")
                    angle = foldedHingeAngle;
                else if (posture == "half_folded")
                    angle = halfFoldedHingeAngle;
                else if (posture == "unfolded")
                    angle = unfoldedHingeAngle;
                else {
                    finishWithError(tool, QString("Pass a posture or an angle."));
                    return;
                }
                if (const Utils::Result<> set = device->setHingeAngle(angle); !set) {
                    finishWithError(tool, set.error());
                    return;
                }
                if (arguments.contains("angle")) {
                    QTimer::singleShot(foldSettleMs, device.get(), [device, tool] {
                        finishWith(tool, deviceState(*device));
                    });
                    return;
                }
                const bool wantCover = posture == "folded";
                const auto reached = [device, wantCover] {
                    return (device->activeScreenId() == coverScreenId) == wantCover;
                };
                if (reached()) {
                    finishWith(tool, deviceState(*device));
                    return;
                }
                auto context = new QObject;
                const auto finish = [device, tool, context] {
                    if (context->property("done").toBool())
                        return;
                    context->setProperty("done", true);
                    context->deleteLater();
                    finishWith(tool, deviceState(*device));
                };
                QObject::connect(device.get(), &SimulatorDevice::layoutChanged, context,
                                 [reached, finish] {
                                     if (reached())
                                         finish();
                                 });
                QTimer::singleShot(foldTimeoutMs, context, finish);
            });
            return ResultOk;
        });
}

void registerSimulatorMcpTools()
{
    registerListTool();
    registerBootTools();
    registerScreenshotTool();
    registerTouchTools();
    registerKeyboardTools();
    registerControlTools();
    registerFoldTool();
}

} // Ios::Internal
