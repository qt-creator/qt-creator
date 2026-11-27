// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "emulatormcp.h"

#include "emulatorconnection.h"
#include "emulatorskin.h"

#include <mcp/server/toolregistry.h>

#include <utils/filepath.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QPainter>
#include <QTimer>

#include <chrono>

using namespace Mcp::Schema;
using namespace std::chrono_literals;
using namespace Utils;

namespace Android::Internal {

using Mcp::ToolInterface;
using Mcp::ToolRegistry;

using ConnectionPtr = std::shared_ptr<EmulatorConnection>;
using ConnectionCallback = std::function<void(const ConnectionPtr &, const ToolInterface &)>;

const int swipeStepMs = 20;
const int shutdownPollIntervalMs = 250;
const std::chrono::seconds shutdownTimeout = 60s;

static void finishWith(const ToolInterface &tool, const QJsonObject &result)
{
    tool.finish(CallToolResult{}.isError(false).structuredContent(result));
}

static void finishWithError(const ToolInterface &tool, const QString &message)
{
    tool.finish(ResultError(message));
}

// Opens the connection and runs the callback once the emulator's screen is known.
static void withEmulator(const QJsonObject &arguments, const ToolInterface &tool,
                         const ConnectionCallback &callback)
{
    const Utils::Result<ConnectionPtr> opened
        = EmulatorConnection::open(arguments.value("avd").toString());
    if (!opened) {
        finishWithError(tool, opened.error());
        return;
    }
    const ConnectionPtr connection = *opened;
    connection->refresh([connection, tool, callback](const Utils::Result<> &result) {
        if (!result) {
            finishWithError(tool, result.error());
            return;
        }
        if (!connection->isBooted()) {
            finishWithError(tool, QString("The emulator is still booting."));
            return;
        }
        callback(connection, tool);
    });
}

static QString orientationName(EmulatorRotation rotation)
{
    switch (rotation) {
    case EmulatorRotation::Landscape:
        return "landscape_left";
    case EmulatorRotation::ReversePortrait:
        return "portrait_upside_down";
    case EmulatorRotation::ReverseLandscape:
        return "landscape_right";
    case EmulatorRotation::Portrait:
        break;
    }
    return "portrait";
}

static const QList<std::pair<EmulatorPosture, QString>> &postureNames()
{
    static const QList<std::pair<EmulatorPosture, QString>> names{
        {EmulatorPosture::Closed, "closed"},
        {EmulatorPosture::HalfOpen, "half_open"},
        {EmulatorPosture::Open, "open"},
        {EmulatorPosture::Flipped, "flipped"},
        {EmulatorPosture::Tent, "tent"}};
    return names;
}

static QJsonObject emulatorState(const EmulatorConnection &connection)
{
    const QSize size = connection.displaySize();
    QJsonObject state{{"avd", connection.avdName()},
                      {"serial", connection.serialNumber()},
                      {"width", size.width()},
                      {"height", size.height()},
                      {"orientation", orientationName(connection.rotation())}};
    const QList<EmulatorPosture> postures = connection.postures();
    if (!postures.isEmpty()) {
        QJsonArray names;
        for (const auto &[posture, name] : postureNames()) {
            if (postures.contains(posture))
                names.append(name);
            if (posture == connection.foldPosture())
                state["fold_posture"] = name;
        }
        state["postures"] = names;
        state["folded"] = connection.isFolded();
    }
    return state;
}

// Finishes the tool with the emulator's state, or with the error.
static EmulatorConnection::Done finishWithState(const ConnectionPtr &connection,
                                                const ToolInterface &tool)
{
    return [connection, tool](const Utils::Result<> &result) {
        if (result)
            finishWith(tool, emulatorState(*connection));
        else
            finishWithError(tool, result.error());
    };
}

static QJsonObject avdProperty()
{
    return QJsonObject{{"type", "string"},
                       {"description", "Name of the Android Virtual Device, as "
                                       "android_emulator_list reports it."}};
}

static QJsonObject integerProperty(const QString &description)
{
    return QJsonObject{{"type", "integer"}, {"description", description}};
}

static const char coordinatesNote[]
    = "Coordinates are pixels of the image that android_emulator_screenshot returns, with "
      "the origin at its top left, so they follow the device's orientation.";

static void registerListTool()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_list")
            .title("List the Android emulators")
            .description("Lists the Android Virtual Devices (AVDs) with whether an emulator "
                         "runs them and, if so, its adb serial number. Only running emulators "
                         "can be driven by the other android_emulator_ tools.")
            .annotations(ToolAnnotations{}.readOnlyHint(true)),
        [](const CallToolRequestParams &, const ToolInterface &tool) -> Utils::Result<> {
            const QList<RunningEmulator> running = runningEmulators();
            QJsonArray avds;
            for (const QString &avd : emulatorAvdNames()) {
                QJsonObject entry{{"avd", avd}, {"running", false}};
                for (const RunningEmulator &emulator : running) {
                    if (emulator.avdName == avd) {
                        entry["running"] = true;
                        entry["serial"] = emulator.serialNumber;
                    }
                }
                avds.append(entry);
            }
            finishWith(tool, QJsonObject{{"avds", avds}});
            return ResultOk;
        });
}

static void registerBootTools()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_boot")
            .title("Start an Android emulator")
            .description("Starts the emulator for the AVD without a window of its own and "
                         "returns once Android has booted, which can take minutes. If the AVD "
                         "already runs, waits for it to finish booting. Use "
                         "android_emulator_screenshot to see the screen.")
            .inputSchema(Tool::InputSchema{}.addProperty("avd", avdProperty()).addRequired("avd"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).idempotentHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QString avd = params.argumentsAsObject().value("avd").toString();
            if (!runningEmulator(avd)) {
                // The emulator exits at once for an unknown AVD, which only
                // the boot timeout would tell.
                if (!emulatorAvdNames().contains(avd)) {
                    return ResultError(
                        QString("Unknown AVD \"%1\". Use android_emulator_list.").arg(avd));
                }
                if (const Utils::Result<> launched = launchEmulator(avd); !launched)
                    return launched;
            }
            EmulatorConnection::waitForBoot(avd, qApp,
                                            [tool](const Utils::Result<ConnectionPtr> &connection) {
                                                if (!connection) {
                                                    finishWithError(tool, connection.error());
                                                    return;
                                                }
                                                finishWith(tool, emulatorState(**connection));
                                            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_shutdown")
            .title("Shut down an Android emulator")
            .description("Shuts the emulator down cleanly and returns once it has deregistered, "
                         "which it does as it exits.")
            .inputSchema(Tool::InputSchema{}.addProperty("avd", avdProperty()).addRequired("avd"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).destructiveHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QString avd = params.argumentsAsObject().value("avd").toString();
            const Utils::Result<ConnectionPtr> connection = EmulatorConnection::open(avd);
            if (!connection)
                return ResultError(connection.error());
            (*connection)->shutdown([tool, avd](const Utils::Result<> &result) {
                if (!result) {
                    finishWithError(tool, result.error());
                    return;
                }
                auto timer = new QTimer(qApp);
                timer->setInterval(shutdownPollIntervalMs);
                const QDeadlineTimer deadline(shutdownTimeout);
                QObject::connect(timer, &QTimer::timeout, timer, [timer, tool, avd, deadline] {
                    if (!runningEmulator(avd)) {
                        timer->deleteLater();
                        finishWith(tool, QJsonObject{{"avd", avd}, {"running", false}});
                    } else if (deadline.hasExpired()) {
                        timer->deleteLater();
                        finishWithError(tool, QString("The emulator did not exit."));
                    }
                });
                timer->start();
            });
            return ResultOk;
        });
}

static void registerScreenshotTool()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_screenshot")
            .title("Take a screenshot of an Android emulator")
            .description("Captures the emulator's screen as a PNG, turned the way the device "
                         "is held. Its pixels are the coordinate system of android_emulator_tap "
                         "and android_emulator_swipe. With device_frame the image shows the "
                         "device in the frame of its AVD's skin instead; such an image is for "
                         "looking at, not for coordinates, and the call fails for an AVD without "
                         "a skin. The result carries avd, serial, width, height and orientation, "
                         "plus base64_png when embedded and path when saved.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("avd", avdProperty())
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
                    .addRequired("avd"))
            .annotations(ToolAnnotations{}.readOnlyHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withEmulator(arguments, tool, [arguments](const ConnectionPtr &connection,
                                                      const ToolInterface &tool) {
                connection->screenshot([connection, arguments,
                                        tool](const Utils::Result<QImage> &image) {
                    if (!image) {
                        finishWithError(tool, image.error());
                        return;
                    }
                    QImage picture = *image;
                    const bool withFrame = arguments.value("device_frame").toBool(false);
                    if (withFrame) {
                        const FilePath skinDirectory = connection->skinDirectory();
                        if (skinDirectory.isEmpty()) {
                            finishWithError(tool, QString("The AVD has no skin."));
                            return;
                        }
                        const Utils::Result<EmulatorSkin> skin
                            = EmulatorSkin::load(skinDirectory, connection->screenSize());
                        if (!skin) {
                            finishWithError(tool, skin.error());
                            return;
                        }
                        picture = QImage(skin->size(connection->rotation()),
                                         QImage::Format_ARGB32_Premultiplied);
                        picture.fill(Qt::transparent);
                        QPainter painter(&picture);
                        skin->paint(painter, QRectF(picture.rect()), connection->rotation(),
                                    *image);
                    }
                    QByteArray bytes;
                    QBuffer buffer(&bytes);
                    buffer.open(QIODevice::WriteOnly);
                    picture.save(&buffer, "PNG");

                    QJsonObject result = emulatorState(*connection);
                    result["width"] = picture.width();
                    result["height"] = picture.height();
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
            });
            return ResultOk;
        });
}

static void registerTouchTools()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_tap")
            .title("Tap the Android emulator screen")
            .description(QString("Touches the screen at x, y and lifts the finger after "
                                 "duration_ms (default 50; use 600 or more for a long press). "
                                 "Returns once the finger is lifted. ")
                         + coordinatesNote)
            .inputSchema(Tool::InputSchema{}
                             .addProperty("avd", avdProperty())
                             .addProperty("x", integerProperty("Horizontal pixel position."))
                             .addProperty("y", integerProperty("Vertical pixel position."))
                             .addProperty("duration_ms",
                                          integerProperty("How long the finger stays down."))
                             .addRequired("avd")
                             .addRequired("x")
                             .addRequired("y"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withEmulator(arguments, tool, [arguments](const ConnectionPtr &connection,
                                                      const ToolInterface &tool) {
                const QPointF point(arguments.value("x").toDouble(),
                                    arguments.value("y").toDouble());
                connection->touch(TouchPhase::Begin, point);
                QTimer::singleShot(qMax(0, arguments.value("duration_ms").toInt(50)),
                                   connection.get(), [connection, point, tool] {
                                       connection->touch(TouchPhase::End, point,
                                                         finishWithState(connection, tool));
                                   });
            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_swipe")
            .title("Swipe across the Android emulator screen")
            .description(QString("Drags a finger in a straight line from from_x, from_y to "
                                 "to_x, to_y over duration_ms (default 300) and lifts it. "
                                 "Returns once the finger is lifted. ")
                         + coordinatesNote)
            .inputSchema(Tool::InputSchema{}
                             .addProperty("avd", avdProperty())
                             .addProperty("from_x", integerProperty("Start, horizontal."))
                             .addProperty("from_y", integerProperty("Start, vertical."))
                             .addProperty("to_x", integerProperty("End, horizontal."))
                             .addProperty("to_y", integerProperty("End, vertical."))
                             .addProperty("duration_ms",
                                          integerProperty("How long the movement takes."))
                             .addRequired("avd")
                             .addRequired("from_x")
                             .addRequired("from_y")
                             .addRequired("to_x")
                             .addRequired("to_y"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withEmulator(arguments, tool, [arguments](const ConnectionPtr &connection,
                                                      const ToolInterface &tool) {
                const QPointF from(arguments.value("from_x").toDouble(),
                                   arguments.value("from_y").toDouble());
                const QPointF to(arguments.value("to_x").toDouble(),
                                 arguments.value("to_y").toDouble());
                const int steps = qMax(1, arguments.value("duration_ms").toInt(300) / swipeStepMs);
                connection->touch(TouchPhase::Begin, from);
                auto timer = new QTimer(connection.get());
                timer->setInterval(swipeStepMs);
                auto step = std::make_shared<int>(0);
                QObject::connect(timer, &QTimer::timeout, timer, [=] {
                    ++*step;
                    const QPointF point = from + (to - from) * (qreal(*step) / steps);
                    if (*step < steps) {
                        connection->touch(TouchPhase::Move, point);
                        return;
                    }
                    timer->deleteLater();
                    connection->touch(TouchPhase::End, point, finishWithState(connection, tool));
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
            .name("android_emulator_type_text")
            .title("Type text into the Android emulator")
            .description("Types the text into whatever has keyboard focus; tap a text field "
                         "first. The text goes through the emulator's hardware keyboard, or "
                         "through the device's input command if the AVD has no keyboard "
                         "(hw.keyboard). Only printable ASCII "
                         "characters can be typed; the call fails before typing anything if "
                         "the text has others. Use android_emulator_press_key with \"Enter\" "
                         "for a new line.")
            .inputSchema(Tool::InputSchema{}
                             .addProperty("avd", avdProperty())
                             .addProperty("text", QJsonObject{{"type", "string"}})
                             .addRequired("avd")
                             .addRequired("text"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            const QString text = arguments.value("text").toString();
            for (const QChar c : text) {
                if (c.unicode() < 32 || c.unicode() >= 127)
                    return ResultError(QString("Cannot type the character U+%1.")
                                           .arg(int(c.unicode()), 4, 16, QChar(u'0')));
            }
            withEmulator(arguments, tool, [text](const ConnectionPtr &connection,
                                                 const ToolInterface &tool) {
                connection->typeText(text, finishWithState(connection, tool));
            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_press_key")
            .title("Press a key on the Android emulator")
            .description("Presses and releases one key, on the emulator's hardware keyboard or, "
                         "if the AVD has none, through the device's input command. "
                         "The key is named as browsers name key values, for example "
                         "\"Enter\", \"Backspace\", \"Tab\", \"Escape\", \"ArrowLeft\", "
                         "\"ArrowDown\", \"Home\", \"PageDown\" or a single character, or is "
                         "one of the phone keys \"GoBack\", \"GoHome\", \"AppSwitch\", "
                         "\"Power\", \"AudioVolumeUp\" and \"AudioVolumeDown\".")
            .inputSchema(Tool::InputSchema{}
                             .addProperty("avd", avdProperty())
                             .addProperty("key", QJsonObject{{"type", "string"}})
                             .addRequired("avd")
                             .addRequired("key"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            withEmulator(arguments, tool, [arguments](const ConnectionPtr &connection,
                                                      const ToolInterface &tool) {
                connection->sendKey(arguments.value("key").toString(), KeyAction::Press,
                                    finishWithState(connection, tool));
            });
            return ResultOk;
        });
}

static const QHash<QString, QString> &buttonKeys()
{
    static const QHash<QString, QString> keys{{"back", "GoBack"},
                                              {"home", "GoHome"},
                                              {"overview", "AppSwitch"},
                                              {"power", "Power"},
                                              {"volume_up", "AudioVolumeUp"},
                                              {"volume_down", "AudioVolumeDown"}};
    return keys;
}

static QJsonArray buttonNames()
{
    return QJsonArray{"back", "home", "overview", "power", "volume_up", "volume_down"};
}

static void registerControlTools()
{
    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_press_button")
            .title("Press a button of the Android emulator")
            .description("Presses one of the device's navigation or hardware buttons and "
                         "releases it after duration_ms (default 100). Holding it for 500 or "
                         "more is a long press. What that does depends on the device; for "
                         "\"power\" it is usually the power menu or the assistant. Returns "
                         "once the button is released.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("avd", avdProperty())
                    .addProperty("button",
                                 QJsonObject{{"type", "string"}, {"enum", buttonNames()}})
                    .addProperty("duration_ms",
                                 integerProperty("How long the button stays down."))
                    .addRequired("avd")
                    .addRequired("button"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            const QString key = buttonKeys().value(arguments.value("button").toString());
            if (key.isEmpty())
                return ResultError(QString("Unknown button \"%1\".")
                                       .arg(arguments.value("button").toString()));
            const int durationMs = qMax(0, arguments.value("duration_ms").toInt(100));
            withEmulator(arguments, tool, [key, durationMs](const ConnectionPtr &connection,
                                                            const ToolInterface &tool) {
                connection->sendKey(key, KeyAction::Down);
                QTimer::singleShot(durationMs, connection.get(), [connection, key, tool] {
                    connection->sendKey(key, KeyAction::Up, finishWithState(connection, tool));
                });
            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_press_buttons")
            .title("Press several buttons of the Android emulator together")
            .description("Presses the buttons together, in the given order, holds them for "
                         "duration_ms (default 100) and releases them in the reverse order, "
                         "like a key chord on a phone. What a chord does depends on the "
                         "device; usually [\"power\", \"volume_down\"] takes a screenshot, "
                         "and on Pixels [\"power\", \"volume_up\"] held for 1000 ms or more "
                         "brings up the power menu. Returns once the buttons are released.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("avd", avdProperty())
                    .addProperty("buttons",
                                 QJsonObject{{"type", "array"},
                                             {"minItems", 1},
                                             {"items",
                                              QJsonObject{{"type", "string"},
                                                          {"enum", buttonNames()}}}})
                    .addProperty("duration_ms",
                                 integerProperty("How long the buttons stay down."))
                    .addRequired("avd")
                    .addRequired("buttons"))
            .annotations(ToolAnnotations{}.readOnlyHint(false)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            QStringList keys;
            for (const QJsonValue &button : arguments.value("buttons").toArray()) {
                const QString key = buttonKeys().value(button.toString());
                if (key.isEmpty())
                    return ResultError(QString("Unknown button \"%1\".").arg(button.toString()));
                keys.append(key);
            }
            if (keys.isEmpty())
                return ResultError(QString("No buttons given."));
            const int durationMs = qMax(0, arguments.value("duration_ms").toInt(100));
            withEmulator(arguments, tool, [keys, durationMs](const ConnectionPtr &connection,
                                                             const ToolInterface &tool) {
                connection->sendKeyChord(keys, KeyAction::Down);
                QTimer::singleShot(durationMs, connection.get(), [connection, keys, tool] {
                    connection->sendKeyChord(keys, KeyAction::Up,
                                             finishWithState(connection, tool));
                });
            });
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_rotate")
            .title("Rotate the Android emulator")
            .description("Turns the device to the given orientation, as if the user turned it, "
                         "and returns once the screen has followed. landscape_left is the "
                         "device turned counter-clockwise. Screens that do not support the "
                         "orientation, like the home screen of most phones, stay as they are "
                         "relative to the device, and then appear sideways.")
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("avd", avdProperty())
                    .addProperty("orientation",
                                 QJsonObject{{"type", "string"},
                                             {"enum",
                                              QJsonArray{"portrait", "portrait_upside_down",
                                                         "landscape_left", "landscape_right"}}})
                    .addRequired("avd")
                    .addRequired("orientation"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).idempotentHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            const QString name = arguments.value("orientation").toString();
            EmulatorRotation rotation = EmulatorRotation::Portrait;
            if (name == "portrait_upside_down")
                rotation = EmulatorRotation::ReversePortrait;
            else if (name == "landscape_left")
                rotation = EmulatorRotation::Landscape;
            else if (name == "landscape_right")
                rotation = EmulatorRotation::ReverseLandscape;
            else if (name != "portrait")
                return ResultError(QString("Unknown orientation \"%1\".").arg(name));
            withEmulator(arguments, tool, [rotation](const ConnectionPtr &connection,
                                                     const ToolInterface &tool) {
                connection->setRotation(rotation, finishWithState(connection, tool));
            });
            return ResultOk;
        });
}

static void registerPostureTool()
{
    QJsonArray names;
    for (const auto &[posture, name] : postureNames())
        names.append(name);
    ToolRegistry::registerTool(
        Tool{}
            .name("android_emulator_set_posture")
            .title("Fold or unfold an Android emulator")
            .description("Folds or unfolds a foldable device and returns once the emulator "
                         "shows the screen that goes with the posture: the fold posture "
                         "shows the folded screen, the others the main one. The fold "
                         "posture is \"closed\" for a device that folds in and usually "
                         "\"flipped\" for one that folds out. The state of a foldable, as "
                         "every android_emulator_ tool returns it, lists the postures the "
                         "device supports, its fold_posture and whether it is folded. Fails "
                         "for a device that does not fold or does not support the posture.")
            .inputSchema(Tool::InputSchema{}
                             .addProperty("avd", avdProperty())
                             .addProperty("posture",
                                          QJsonObject{{"type", "string"}, {"enum", names}})
                             .addRequired("avd")
                             .addRequired("posture"))
            .annotations(ToolAnnotations{}.readOnlyHint(false).idempotentHint(true)),
        [](const CallToolRequestParams &params, const ToolInterface &tool) -> Utils::Result<> {
            const QJsonObject arguments = params.argumentsAsObject();
            const QString name = arguments.value("posture").toString();
            const auto found = std::find_if(postureNames().cbegin(), postureNames().cend(),
                                            [&name](const auto &entry) {
                                                return entry.second == name;
                                            });
            if (found == postureNames().cend())
                return ResultError(QString("Unknown posture \"%1\".").arg(name));
            const EmulatorPosture posture = found->first;
            withEmulator(arguments, tool, [posture](const ConnectionPtr &connection,
                                                    const ToolInterface &tool) {
                connection->setPosture(posture, finishWithState(connection, tool));
            });
            return ResultOk;
        });
}

void registerEmulatorMcpTools()
{
    registerListTool();
    registerBootTools();
    registerScreenshotTool();
    registerTouchTools();
    registerKeyboardTools();
    registerControlTools();
    registerPostureTool();
}

} // Android::Internal
