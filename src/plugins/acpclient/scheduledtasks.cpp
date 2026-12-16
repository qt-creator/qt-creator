// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "scheduledtasks.h"

#include "acpclientconstants.h"
#include "acpclienttr.h"

#include <mcp/server/toolregistry.h>

#include <utils/qtcassert.h>
#include <utils/stringutils.h>
#include <utils/theme/theme.h>

#include <QEvent>
#include <QFontMetrics>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QTextDocument>
#include <QtMath>
#include <QTimer>

#include <algorithm>
#include <cmath>

using namespace std::chrono;
using namespace Utils;

namespace AcpClient::Internal {

static ScheduledTaskManager *s_instance = nullptr;

static const char TaskIdPrefix[] = "task-";

static int taskNumber(const QString &taskId)
{
    return taskId.mid(int(qstrlen(TaskIdPrefix))).toInt();
}

ScheduledTaskManager::ScheduledTaskManager()
{
    QTC_CHECK(!s_instance);
    s_instance = this;
}

ScheduledTaskManager::~ScheduledTaskManager()
{
    s_instance = nullptr;
}

ScheduledTaskManager *ScheduledTaskManager::instance()
{
    return s_instance;
}

void ScheduledTaskManager::registerChat(const QString &chatId)
{
    m_chats.insert(chatId);
}

void ScheduledTaskManager::unregisterChat(const QString &chatId)
{
    cancelTasksOf(chatId);
    m_chats.remove(chatId);
    m_heldChats.remove(chatId);
}

bool ScheduledTaskManager::isChatRegistered(const QString &chatId) const
{
    return m_chats.contains(chatId);
}

void ScheduledTaskManager::setChatHeld(const QString &chatId, bool held)
{
    if (!m_chats.contains(chatId) || m_heldChats.contains(chatId) == held)
        return;
    if (held)
        m_heldChats.insert(chatId);
    else
        m_heldChats.remove(chatId);
    emit tasksChanged(chatId);
}

bool ScheduledTaskManager::isChatHeld(const QString &chatId) const
{
    return m_heldChats.contains(chatId);
}

Result<ScheduledTask> ScheduledTaskManager::addTask(const QString &chatId,
                                                    const QString &title,
                                                    const QString &prompt,
                                                    milliseconds interval,
                                                    bool repeat)
{
    // The agent reads these, so they are not translated.
    if (!isChatRegistered(chatId))
        return ResultError(QString("The chat that the task was meant for no longer exists."));
    if (prompt.trimmed().isEmpty())
        return ResultError(QString("The task has no prompt."));
    if (interval <= 0ms)
        return ResultError(QString("The interval of a task must be positive."));
    if (tasks(chatId).size() >= MaxTasksPerChat) {
        return ResultError(QString("A chat can have at most %1 scheduled tasks. Cancel one "
                                   "before scheduling another.").arg(MaxTasksPerChat));
    }

    Entry entry;
    ScheduledTask &task = entry.task;
    task.id = TaskIdPrefix + QString::number(m_nextId++);
    task.chatId = chatId;
    task.prompt = prompt.trimmed();
    // A title is one short line in the tool bar's menu and the prompt's header.
    task.title = title.simplified().left(MaxTitleLength);
    if (task.title.isEmpty())
        task.title = task.prompt.section('\n', 0, 0).simplified().left(MaxTitleLength);
    task.interval = interval;
    task.repeat = repeat;
    task.createdAt = QDateTime::currentDateTime();
    task.nextRun = task.createdAt.addDuration(interval);

    entry.timer = std::make_unique<QTimer>();
    // A coarse timer may be off by 5% of the interval, which is minutes for
    // the intervals tasks are meant for. A very coarse one keeps to the second.
    entry.timer->setTimerType(Qt::VeryCoarseTimer);
    entry.timer->setSingleShot(!repeat);
    entry.timer->setInterval(interval);
    const QString id = task.id;
    connect(entry.timer.get(), &QTimer::timeout, this, [this, id] { onTimeout(id); });
    entry.timer->start();

    ScheduledTask result = task;
    m_tasks.emplace(id, std::move(entry));
    emit tasksChanged(chatId);
    return result;
}

bool ScheduledTaskManager::cancelTask(const QString &taskId)
{
    const auto it = m_tasks.find(taskId);
    if (it == m_tasks.end())
        return false;
    const QString chatId = it->second.task.chatId;
    m_tasks.erase(it);
    emit tasksChanged(chatId);
    return true;
}

void ScheduledTaskManager::cancelTasksOf(const QString &chatId)
{
    bool removed = false;
    for (auto it = m_tasks.begin(); it != m_tasks.end();) {
        if (it->second.task.chatId == chatId) {
            it = m_tasks.erase(it);
            removed = true;
        } else {
            ++it;
        }
    }
    if (removed)
        emit tasksChanged(chatId);
}

void ScheduledTaskManager::cancelAllTasks()
{
    const QSet<QString> chats = m_chats;
    for (const QString &chatId : chats)
        cancelTasksOf(chatId);
}

bool ScheduledTaskManager::runNow(const QString &taskId)
{
    const auto it = m_tasks.find(taskId);
    if (it == m_tasks.end())
        return false;
    emit runRequested(it->second.task.chatId);
    makeDue(it->second, First);
    return true;
}

std::optional<ScheduledTask> ScheduledTaskManager::task(const QString &taskId) const
{
    const auto it = m_tasks.find(taskId);
    if (it == m_tasks.end())
        return std::nullopt;
    return it->second.task;
}

QList<ScheduledTask> ScheduledTaskManager::tasks(const QString &chatId) const
{
    QList<ScheduledTask> result;
    for (const auto &[id, entry] : m_tasks) {
        if (entry.task.chatId == chatId)
            result.append(entry.task);
    }
    // Ids sort as strings in the map, which puts task-10 before task-2.
    std::sort(result.begin(), result.end(), [](const ScheduledTask &a, const ScheduledTask &b) {
        return taskNumber(a.id) < taskNumber(b.id);
    });
    return result;
}

std::optional<ScheduledTask> ScheduledTaskManager::nextDueTask(const QString &chatId) const
{
    const Entry *next = nullptr;
    for (const auto &[id, entry] : m_tasks) {
        if (entry.task.chatId != chatId || !entry.task.due)
            continue;
        if (!next || entry.dueSequence < next->dueSequence)
            next = &entry;
    }
    if (!next)
        return std::nullopt;
    return next->task;
}

std::optional<ScheduledTask> ScheduledTaskManager::takeDueTask(const QString &chatId)
{
    const std::optional<ScheduledTask> next = nextDueTask(chatId);
    if (!next)
        return std::nullopt;
    const auto found = m_tasks.find(next->id);
    QTC_ASSERT(found != m_tasks.end(), return std::nullopt);

    ScheduledTask &task = found->second.task;
    task.due = false;
    task.lastRun = QDateTime::currentDateTime();
    ++task.runCount;
    ScheduledTask result = task;
    if (!task.repeat)
        m_tasks.erase(found);
    emit tasksChanged(chatId);
    return result;
}

void ScheduledTaskManager::onTimeout(const QString &taskId)
{
    const auto it = m_tasks.find(taskId);
    QTC_ASSERT(it != m_tasks.end(), return);
    Entry &entry = it->second;
    if (entry.task.repeat)
        entry.task.nextRun = QDateTime::currentDateTime().addDuration(entry.task.interval);
    else
        entry.task.nextRun = {};
    makeDue(entry, Queued);
}

void ScheduledTaskManager::makeDue(Entry &entry, DuePlace place)
{
    // A task that is still waiting keeps its place: a busy chat gets it once,
    // not once for every time it came due. Only the user moves it up.
    if (place == First)
        entry.dueSequence = m_nextFirstSequence++;
    else if (!entry.task.due)
        entry.dueSequence = m_nextDueSequence++;
    entry.task.due = true;
    const QString chatId = entry.task.chatId;
    emit tasksChanged(chatId);
    emit taskDue(chatId);
}

QString ScheduledTaskManager::intervalText(milliseconds interval)
{
    const auto totalMinutes = duration_cast<minutes>(interval).count();
    if (interval < 1min || interval % 1min != 0ms)
        return Tr::tr("%n second(s)", nullptr, int(duration_cast<seconds>(interval).count()));
    if (totalMinutes % (24 * 60) == 0)
        return Tr::tr("%n day(s)", nullptr, int(totalMinutes / (24 * 60)));
    if (totalMinutes % 60 == 0)
        return Tr::tr("%n hour(s)", nullptr, int(totalMinutes / 60));
    return Tr::tr("%n minute(s)", nullptr, int(totalMinutes));
}

// The agent reads this, so it is neither translated nor left to plural forms
// that only a translation resolves.
static QString everyText(milliseconds interval)
{
    const auto every = [](qint64 count, const char *unit) {
        return count == 1 ? QString("every %1").arg(QLatin1String(unit))
                          : QString("every %1 %2s").arg(count).arg(QLatin1String(unit));
    };
    const auto totalMinutes = duration_cast<minutes>(interval).count();
    if (interval < 1min || interval % 1min != 0ms)
        return every(duration_cast<seconds>(interval).count(), "second");
    if (totalMinutes % (24 * 60) == 0)
        return every(totalMinutes / (24 * 60), "day");
    if (totalMinutes % 60 == 0)
        return every(totalMinutes / 60, "hour");
    return every(totalMinutes, "minute");
}

QString ScheduledTaskManager::promptText(const ScheduledTask &task)
{
    // Says where the message comes from: no user typed it, and the agent may
    // have long forgotten that it scheduled it.
    const QString schedule = task.repeat
                                 ? QString("%1, run %2").arg(everyText(task.interval))
                                       .arg(task.runCount)
                                 : QString("once");
    return QString("Scheduled task \"%1\" (%2, %3):").arg(task.title, task.id, schedule) + '\n'
           + task.prompt;
}

// ScheduledTasksButton

static bool isToday(const QDateTime &when)
{
    return when.date() == QDate::currentDate();
}

// The time alone is ambiguous for any other day than today.
static QString dateTimeText(const QDateTime &when)
{
    return isToday(when) ? QLocale().toString(when.time(), QLocale::ShortFormat)
                         : QLocale().toString(when, QLocale::ShortFormat);
}

static QString timeUntil(const QDateTime &when)
{
    const qint64 secs = std::max<qint64>(0, QDateTime::currentDateTime().secsTo(when));
    if (secs < 60)
        return Tr::tr("in less than a minute");
    if (secs < 60 * 60)
        return Tr::tr("in %n minute(s)", nullptr, int((secs + 30) / 60));
    return (isToday(when) ? Tr::tr("at %1") : Tr::tr("on %1")).arg(dateTimeText(when));
}

static QString statusText(const ScheduledTask &task, bool held)
{
    if (task.due && held)
        return Tr::tr("held until you send a prompt, retry or run it");
    if (task.due)
        return Tr::tr("waiting for the agent");
    if (task.nextRun.isValid())
        return Tr::tr("next run %1").arg(timeUntil(task.nextRun));
    return {};
}

// A dial whose sector fills, and whose hand goes round, as the next task
// comes closer to being due.
static QIcon dialIcon(const QSize &size, qreal devicePixelRatio, double progress)
{
    QPixmap pixmap(size * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal side = qMin(size.width(), size.height());
    const qreal penWidth = side / 10;
    const QRectF dial = QRectF(QPointF(0, 0), QSizeF(side, side))
                            .adjusted(penWidth, penWidth, -penWidth, -penWidth)
                            .translated((size.width() - side) / 2, (size.height() - side) / 2);

    // QPainter angles are in 1/16 degree, counter-clockwise from three o'clock.
    const int span = -qRound(progress * 360 * 16);
    painter.setPen(Qt::NoPen);
    painter.setBrush(Utils::creatorColor(Theme::Token_Accent_Default));
    painter.drawPie(dial, 90 * 16, span);

    const QColor foreground = Utils::creatorColor(Theme::IconsBaseColor);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(foreground, penWidth));
    painter.drawEllipse(dial);

    const double angle = qDegreesToRadians(progress * 360);
    const QPointF center = dial.center();
    const qreal hand = dial.width() / 2 - penWidth;
    painter.setPen(QPen(foreground, penWidth, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(center, center + QPointF(hand * std::sin(angle), -hand * std::cos(angle)));
    painter.end();
    return QIcon(pixmap);
}

ScheduledTasksButton::ScheduledTasksButton(const QString &chatId, QWidget *parent)
    : QToolButton(parent)
    , m_chatId(chatId)
    , m_tick(new QTimer(this))
{
    setObjectName("scheduledTasksButton");
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    connect(m_tick, &QTimer::timeout, this, &ScheduledTasksButton::updateProgress);
    setPopupMode(QToolButton::InstantPopup);
    auto menu = new QMenu(this);
    // Rebuilt on every show, so that the times it gives are current.
    connect(menu, &QMenu::aboutToShow, this, &ScheduledTasksButton::populateMenu);
    setMenu(menu);

    if (ScheduledTaskManager *manager = ScheduledTaskManager::instance()) {
        connect(manager, &ScheduledTaskManager::tasksChanged, this, [this](const QString &chatId) {
            if (chatId == m_chatId)
                updateState();
        });
    }
    updateState();
}

void ScheduledTasksButton::updateState()
{
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    const QList<ScheduledTask> tasks = manager ? manager->tasks(m_chatId) : QList<ScheduledTask>();
    setText(QString::number(tasks.size()));
    m_baseToolTip = Tr::tr("%n task(s) scheduled by the agent", nullptr, int(tasks.size()));
    setAccessibleName(m_baseToolTip);
    setVisible(!tasks.isEmpty());
    m_drawnStep = -1;
    updateProgress();
}

bool ScheduledTasksButton::event(QEvent *event)
{
    if (event->type() == QEvent::DevicePixelRatioChange) {
        m_drawnStep = -1;
        updateProgress();
    }
    return QToolButton::event(event);
}

void ScheduledTasksButton::updateProgress()
{
    // The dial moves in this many steps over an interval, so it is redrawn
    // only when it would look different.
    constexpr int Steps = 120;

    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    const QList<ScheduledTask> tasks = manager ? manager->tasks(m_chatId) : QList<ScheduledTask>();
    const QDateTime now = QDateTime::currentDateTime();
    std::optional<ScheduledTask> next = manager ? manager->nextDueTask(m_chatId) : std::nullopt;
    const bool waiting = next.has_value();
    if (!waiting) {
        for (const ScheduledTask &task : tasks) {
            if (task.nextRun.isValid() && (!next || task.nextRun < next->nextRun))
                next = task;
        }
    }

    if (!next) {
        m_progress = 0;
        m_tick->stop();
    } else if (waiting) {
        m_progress = 1;
        m_tick->stop();
    } else {
        const auto interval = next->interval;
        const qint64 remaining = std::max<qint64>(0, now.msecsTo(next->nextRun));
        m_progress = std::clamp(1.0 - double(remaining) / double(interval.count()), 0.0, 1.0);
        const auto tick = std::clamp<milliseconds>(interval / Steps, 50ms, 1s);
        if (m_tick->interval() != tick.count() || !m_tick->isActive())
            m_tick->start(tick);
    }

    const int step = qRound(m_progress * Steps);
    if (step != m_drawnStep) {
        m_drawnStep = step;
        setIcon(dialIcon(iconSize(), devicePixelRatioF(), m_progress));
    }
    const bool held = manager && manager->isChatHeld(m_chatId);
    //: %1 is the title of a scheduled task, %2 when it runs or why it waits.
    setToolTip(next ? m_baseToolTip + '\n'
                          + Tr::tr("Next: \"%1\", %2").arg(next->title, statusText(*next, held))
                    : m_baseToolTip);
}

// How wide the menu shows the beginning of a prompt, in average characters.
static constexpr int PromptLineChars = 60;

void ScheduledTasksButton::populateMenu()
{
    QMenu *menu = this->menu();
    // clear() leaves the submenus alive: their menu actions are not the menu's.
    qDeleteAll(menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly));
    menu->clear();
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    if (!manager)
        return;
    const QList<ScheduledTask> tasks = manager->tasks(m_chatId);
    const bool held = manager->isChatHeld(m_chatId);
    for (const ScheduledTask &task : tasks) {
        const QString schedule = task.repeat
                                     ? Tr::tr("Every %1").arg(
                                           ScheduledTaskManager::intervalText(task.interval))
                                     : Tr::tr("Once");
        const QString status = statusText(task, held);
        // The agent's text is shown as it is, not read for mnemonics or markup.
        const QString title = Utils::quoteAmpersands(task.title);
        QMenu *taskMenu = menu->addMenu(
            status.isEmpty()
                //: %1 is the title of a scheduled task, %2 its schedule.
                ? Tr::tr("%1 - %2").arg(title, schedule)
                //: %1 is the title of a scheduled task, %2 its schedule, %3 when it runs.
                : Tr::tr("%1 - %2, %3").arg(title, schedule, status));
        taskMenu->setToolTipsVisible(true);
        const QFontMetrics metrics(taskMenu->font());
        const QString promptLine = metrics.elidedText(task.prompt.section('\n', 0, 0).simplified(),
                                                      Qt::ElideRight,
                                                      PromptLineChars * metrics.averageCharWidth());
        QAction *promptAction = taskMenu->addAction(Utils::quoteAmpersands(promptLine));
        promptAction->setToolTip(Qt::convertFromPlainText(task.prompt));
        promptAction->setEnabled(false);
        if (task.runCount > 0) {
            QAction *runs = taskMenu->addAction(
                Tr::tr("Ran %n time(s), last %1", nullptr, task.runCount)
                    .arg(dateTimeText(task.lastRun)));
            runs->setEnabled(false);
        }
        taskMenu->addSeparator();
        const QString id = task.id;
        QAction *runNow = taskMenu->addAction(Tr::tr("Run Now"));
        connect(runNow, &QAction::triggered, manager, [manager, id] { manager->runNow(id); });
        connect(taskMenu->addAction(Tr::tr("Cancel Task")), &QAction::triggered,
                manager, [manager, id] { manager->cancelTask(id); });
    }
    menu->addSeparator();
    connect(menu->addAction(Tr::tr("Cancel All Tasks")), &QAction::triggered,
            manager, [manager, chatId = m_chatId] { manager->cancelTasksOf(chatId); });
}

// MCP tools

// With the offset, so that an agent in another time zone can read it.
static QString isoText(const QDateTime &when)
{
    return when.toOffsetFromUtc(when.offsetFromUtc()).toString(Qt::ISODate);
}

static QJsonObject taskToJson(const ScheduledTask &task)
{
    QJsonObject result{
        {"id", task.id},
        {"title", task.title},
        {"prompt", task.prompt},
        {"interval_minutes", duration<double, std::ratio<60>>(task.interval).count()},
        {"repeat", task.repeat},
        {"run_count", task.runCount},
        {"waiting", task.due},
    };
    if (task.nextRun.isValid())
        result.insert("next_run", isoText(task.nextRun));
    if (task.lastRun.isValid())
        result.insert("last_run", isoText(task.lastRun));
    return result;
}

static QJsonObject taskSchema()
{
    return QJsonObject{
        {"type", "object"},
        {"properties",
         QJsonObject{
             {"id", QJsonObject{{"type", "string"}}},
             {"title", QJsonObject{{"type", "string"}}},
             {"prompt", QJsonObject{{"type", "string"}}},
             {"interval_minutes", QJsonObject{{"type", "number"}}},
             {"repeat", QJsonObject{{"type", "boolean"}}},
             {"run_count",
              QJsonObject{{"type", "integer"},
                          {"description", "How often the prompt has been sent so far."}}},
             {"waiting",
              QJsonObject{{"type", "boolean"},
                          {"description",
                           "The task is due and its prompt waits: until the current turn "
                           "ends, or after a failed or cancelled turn until the user sends a "
                           "prompt, retries or runs the task."}}},
             {"next_run",
              QJsonObject{{"type", "string"},
                          {"description",
                           "When the task comes due next, as an ISO 8601 time with its UTC "
                           "offset. Missing for a task that does not repeat and is waiting."}}},
             {"last_run",
              QJsonObject{{"type", "string"},
                          {"description", "When the prompt was last sent, if ever."}}},
         }},
        {"required", QJsonArray{"id", "title", "prompt", "interval_minutes", "repeat",
                                "run_count", "waiting"}},
    };
}

// The chat whose agent made the call, as the header its MCP server
// configuration carries says.
static Result<QString> callingChat(const Mcp::ToolInterface &toolInterface)
{
    const QString chatId = QString::fromUtf8(
        toolInterface.requestHeader(Constants::CHAT_ID_HEADER));
    ScheduledTaskManager *manager = ScheduledTaskManager::instance();
    if (chatId.isEmpty() || !manager || !manager->isChatRegistered(chatId)) {
        return ResultError(QString(
            "Scheduled tasks are only available to agents that run in Qt Creator's AI chat, "
            "which sends their prompts into that chat. This connection does not identify such "
            "a chat. If you have more than one connection to Qt Creator's MCP server, call the "
            "tool through the one that Qt Creator's AI chat configured for your session."));
    }
    return chatId;
}

static constexpr double MinimumIntervalMinutes = 1;
static constexpr double MaximumIntervalMinutes = 7 * 24 * 60;

void registerScheduledTaskTools()
{
    using namespace Mcp::Schema;
    using Mcp::ToolInterface;
    using Mcp::ToolRegistry;

    ToolRegistry::addInstructions(
        "You are running in Qt Creator's AI chat. To do something later or periodically, "
        "such as reminding the user or checking on a build, use scheduled_task_create, "
        "scheduled_task_list and scheduled_task_cancel instead of CronCreate, CronList and "
        "CronDelete, an automation tool, /loop or any other scheduler of your own. A task "
        "scheduled with them sends its prompt into the chat, where the user sees and can "
        "cancel it; a scheduler of your own is invisible to Qt Creator and the user. Call "
        "them through this MCP server, the one that gave you these instructions.",
        Constants::CHAT_ID_HEADER,
        {"scheduled_task_create"},
        Tr::tr("Agents in Qt Creator's AI chat"));

    ToolRegistry::registerTool(
        Tool{}
            .name("scheduled_task_create")
            .title("Schedule a recurring prompt (CronCreate, automation for Qt Creator's "
                   "AI chat)")
            .description(
                "Use instead of CronCreate, automation or /loop in Qt Creator's AI chat: "
                "the user sees the task in the chat's tool bar and can cancel it there. "
                "Sends prompt back to you in this chat after interval_minutes, then every "
                "interval_minutes until cancelled or the chat ends; set repeat to false for "
                "a one-off. Write the prompt as an instruction to your future self, such as "
                "\"Remind the user to drink some water.\" for \"remind me to drink every 10 "
                "minutes\". If you are busy when it comes due, it waits until your turn "
                "ends and is sent once. Tasks end when Qt Creator quits.")
            .annotations(ToolAnnotations{}
                             .readOnlyHint(false)
                             .destructiveHint(false)
                             .idempotentHint(false)
                             .openWorldHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty(
                        "prompt",
                        QJsonObject{{"type", "string"},
                                    {"description", "What is sent to you when the task comes "
                                                    "due."}})
                    .addProperty(
                        "interval_minutes",
                        QJsonObject{{"type", "number"},
                                    {"minimum", MinimumIntervalMinutes},
                                    {"maximum", MaximumIntervalMinutes},
                                    {"description",
                                     "Minutes until the first run, and between runs."}})
                    .addProperty(
                        "repeat",
                        QJsonObject{{"type", "boolean"},
                                    {"description",
                                     "Whether the task comes due again after each run. "
                                     "Defaults to true."}})
                    .addProperty(
                        "title",
                        QJsonObject{{"type", "string"},
                                    {"description",
                                     "A short name for the task that the user sees. Defaults "
                                     "to the beginning of the prompt."}})
                    .addRequired("prompt")
                    .addRequired("interval_minutes"))
            .outputSchema(Tool::OutputSchema{}
                              .addProperty("task", taskSchema())
                              .addRequired("task")),
        [](const CallToolRequestParams &params,
           const ToolInterface &toolInterface) -> Utils::Result<> {
            const Utils::Result<QString> chatId = callingChat(toolInterface);
            if (!chatId)
                return ResultError(chatId.error());
            const QJsonObject args = params.argumentsAsObject();
            const double minutes = args.value("interval_minutes").toDouble();
            if (!(minutes >= MinimumIntervalMinutes && minutes <= MaximumIntervalMinutes)) {
                return ResultError(QString("interval_minutes must be between %1 and %2.")
                                       .arg(MinimumIntervalMinutes)
                                       .arg(MaximumIntervalMinutes));
            }
            const auto interval = duration_cast<milliseconds>(
                duration<double, std::ratio<60>>(minutes));
            const Utils::Result<ScheduledTask> task = ScheduledTaskManager::instance()->addTask(
                *chatId,
                args.value("title").toString(),
                args.value("prompt").toString(),
                interval,
                args.value("repeat").toBool(true));
            if (!task)
                return ResultError(task.error());
            toolInterface.finish(CallToolResult{}.isError(false).structuredContent(
                QJsonObject{{"task", taskToJson(*task)}}));
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("scheduled_task_list")
            .title("List scheduled prompts (CronList, automation for Qt Creator's AI chat)")
            .description(
                "Use instead of CronList or automation in Qt Creator's AI chat. Lists the "
                "tasks scheduled with scheduled_task_create in the chat you are "
                "talking in that are still scheduled, with when each comes due next. The "
                "user may have cancelled some of them in the chat's tool bar.")
            .annotations(ToolAnnotations{}.readOnlyHint(true).openWorldHint(false))
            .outputSchema(Tool::OutputSchema{}
                              .addProperty("tasks",
                                           QJsonObject{{"type", "array"}, {"items", taskSchema()}})
                              .addRequired("tasks")),
        [](const CallToolRequestParams &, const ToolInterface &toolInterface) -> Utils::Result<> {
            const Utils::Result<QString> chatId = callingChat(toolInterface);
            if (!chatId)
                return ResultError(chatId.error());
            QJsonArray tasks;
            for (const ScheduledTask &task : ScheduledTaskManager::instance()->tasks(*chatId))
                tasks.append(taskToJson(task));
            toolInterface.finish(
                CallToolResult{}.isError(false).structuredContent(QJsonObject{{"tasks", tasks}}));
            return ResultOk;
        });

    ToolRegistry::registerTool(
        Tool{}
            .name("scheduled_task_cancel")
            .title("Cancel a scheduled prompt (CronDelete, automation for Qt Creator's AI "
                   "chat)")
            .description(
                "Use instead of CronDelete or automation in Qt Creator's AI chat. Cancels a "
                "task scheduled with scheduled_task_create in the chat you are "
                "talking in, so that its prompt is not sent again. A prompt that is waiting "
                "for your turn to end is dropped too.")
            .annotations(ToolAnnotations{}
                             .readOnlyHint(false)
                             .destructiveHint(true)
                             .idempotentHint(true)
                             .openWorldHint(false))
            .inputSchema(
                Tool::InputSchema{}
                    .addProperty("id",
                                 QJsonObject{{"type", "string"},
                                             {"description",
                                              "The task's id, as scheduled_task_create or "
                                              "scheduled_task_list report it."}})
                    .addRequired("id"))
            .outputSchema(Tool::OutputSchema{}
                              .addProperty("cancelled", QJsonObject{{"type", "string"}})
                              .addRequired("cancelled")),
        [](const CallToolRequestParams &params,
           const ToolInterface &toolInterface) -> Utils::Result<> {
            const Utils::Result<QString> chatId = callingChat(toolInterface);
            if (!chatId)
                return ResultError(chatId.error());
            const QString id = params.argumentsAsObject().value("id").toString();
            ScheduledTaskManager *manager = ScheduledTaskManager::instance();
            const std::optional<ScheduledTask> task = manager->task(id);
            // Another chat's task is as good as unknown here.
            if (!task || task->chatId != *chatId) {
                return ResultError(
                    QString("This chat has no scheduled task \"%1\". "
                            "scheduled_task_list lists the ones it has.").arg(id));
            }
            manager->cancelTask(id);
            toolInterface.finish(
                CallToolResult{}.isError(false).structuredContent(QJsonObject{{"cancelled", id}}));
            return ResultOk;
        });
}

} // namespace AcpClient::Internal
