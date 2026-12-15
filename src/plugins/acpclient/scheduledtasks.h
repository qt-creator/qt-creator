// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/result.h>

#include <QDateTime>
#include <QObject>
#include <QSet>
#include <QToolButton>

#include <chrono>
#include <limits>
#include <map>
#include <memory>
#include <optional>

class QTimer;

namespace AcpClient::Internal {

class ScheduledTask
{
public:
    QString id;
    QString chatId;
    QString title;
    QString prompt;
    std::chrono::milliseconds interval{0};
    bool repeat = true;
    QDateTime createdAt;
    // Invalid once a task that does not repeat has come due.
    QDateTime nextRun;
    QDateTime lastRun;
    int runCount = 0;
    // Came due while its chat was busy, and waits for the chat to be idle.
    bool due = false;
};

class ScheduledTaskManager : public QObject
{
    Q_OBJECT

public:
    static constexpr int MaxTasksPerChat = 20;
    static constexpr int MaxTitleLength = 60;

    ScheduledTaskManager();
    ~ScheduledTaskManager() override;

    // Exists while the plugin is loaded.
    static ScheduledTaskManager *instance();

    // A chat can only have tasks while it is registered.
    void registerChat(const QString &chatId);
    void unregisterChat(const QString &chatId);
    bool isChatRegistered(const QString &chatId) const;
    // The chat holds its due tasks until the user acts, after a turn that
    // failed or was cancelled.
    void setChatHeld(const QString &chatId, bool held);
    bool isChatHeld(const QString &chatId) const;

    Utils::Result<ScheduledTask> addTask(const QString &chatId,
                                         const QString &title,
                                         const QString &prompt,
                                         std::chrono::milliseconds interval,
                                         bool repeat);
    bool cancelTask(const QString &taskId);
    void cancelTasksOf(const QString &chatId);
    void cancelAllTasks();
    // Makes the task due now, as the user asked, ahead of the chat's other due
    // tasks. A repeating task keeps its schedule.
    bool runNow(const QString &taskId);

    std::optional<ScheduledTask> task(const QString &taskId) const;
    QList<ScheduledTask> tasks(const QString &chatId) const;

    // The due task the chat gets next: the tasks the user ran in the order
    // they were run, then the others in the order they came due.
    std::optional<ScheduledTask> nextDueTask(const QString &chatId) const;
    // Hands out nextDueTask() and counts it as run. A task that does not
    // repeat is removed with that.
    std::optional<ScheduledTask> takeDueTask(const QString &chatId);

    // The text a due task sends to the agent.
    static QString promptText(const ScheduledTask &task);
    static QString intervalText(std::chrono::milliseconds interval);

signals:
    void tasksChanged(const QString &chatId);
    // At least one of the chat's tasks is due.
    void taskDue(const QString &chatId);
    // The user asked to run one of the chat's tasks now. Emitted before the
    // task becomes due.
    void runRequested(const QString &chatId);

private:
    struct Entry
    {
        ScheduledTask task;
        std::unique_ptr<QTimer> timer;
        // Orders the due tasks of a chat: the lowest goes first.
        qint64 dueSequence = 0;
    };
    enum DuePlace { Queued, First };

    void onTimeout(const QString &taskId);
    void makeDue(Entry &entry, DuePlace place);

    std::map<QString, Entry> m_tasks;
    QSet<QString> m_chats;
    QSet<QString> m_heldChats;
    int m_nextId = 1;
    // Both count up. The tasks the user runs start below any other.
    qint64 m_nextDueSequence = 1;
    qint64 m_nextFirstSequence = std::numeric_limits<qint64>::min();
};

// Shows the scheduled tasks of one chat, and lets the user run or cancel them.
class ScheduledTasksButton : public QToolButton
{
    Q_OBJECT

public:
    explicit ScheduledTasksButton(const QString &chatId, QWidget *parent = nullptr);

    // How far the task that comes due next is through its interval, from 0
    // (just ran) to 1 (due). 1 while a task waits for the agent.
    double progress() const { return m_progress; }

protected:
    bool event(QEvent *event) override;

private:
    void updateState();
    void updateProgress();
    void populateMenu();

    QString m_chatId;
    QTimer *m_tick = nullptr;
    QString m_baseToolTip;
    double m_progress = 0;
    int m_drawnStep = -1;
};

void registerScheduledTaskTools();

} // namespace AcpClient::Internal
