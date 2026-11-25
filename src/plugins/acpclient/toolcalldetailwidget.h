// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "collapsibleframe.h"

#include <acp/acpv2.h>

#include <utils/icon.h>

#include <functional>
#include <optional>

class QAbstractButton;
class QLabel;

namespace Utils {
class ElidingLabel;
class MarkdownBrowser;
} // namespace Utils

namespace AcpClient::Internal {

QWidget *toolCallStatusWidget(Acp::V2::ToolCallStatus status, QWidget *parent = nullptr);
std::optional<Utils::Icon> iconForToolKind(std::optional<Acp::V2::ToolKind> kind);

// Returns the name under which a session is shown to the user.
using SessionNameResolver = std::function<QString(const QString &sessionId)>;

class ToolCallDetailWidget : public CollapsibleFrame
{
    Q_OBJECT

public:
    explicit ToolCallDetailWidget(const Acp::V2::ToolCallUpdate &toolCall,
                                  const SessionNameResolver &sessionName = {},
                                  QWidget *parent = nullptr);

    Acp::V2::ToolCallStatus status() const { return m_status; }
    void applyStatus(Acp::V2::ToolCallStatus status);
    void updateContent(const Acp::V2::ToolCallUpdate &update);
    void setContentMaxWidth(int width);
    void addContentWidget(QWidget *widget);

    void addPermissionControls(const QList<Acp::V2::PermissionOption> &options,
                               bool addDenyFallback);
    void resolvePermission(const QString &text, bool accepted);

signals:
    void permissionOptionSelected(const QString &optionId);
    void permissionCancelled();
    void cancelRequested();

protected:
    void paintEvent(QPaintEvent *e) override;

private:
    void addDiffContent(const Acp::V2::Diff &diff);
    void addMarkdownContent(const QString &markdown);
    void addTextContent(const Acp::V2::Content &content);
    void addSessionReference(const Acp::V2::SessionReference &reference);
    void addLocations(const QList<Acp::V2::ToolCallLocation> &locations);
    void addRawInputContent(const QJsonValue &rawInput);
    void addBodyWidget(QWidget *widget);
    void updateCancelButton();

    SessionNameResolver m_sessionName;
    QWidget *m_statusWidget = nullptr;
    Utils::ElidingLabel *m_titleLabel = nullptr;
    QLabel *m_commandLabel = nullptr;
    CollapsibleFrame *m_rawInputFrame = nullptr;
    Utils::MarkdownBrowser *m_rawInputContent = nullptr;
    Acp::V2::ToolCallStatus m_status = Acp::V2::ToolCallStatus::in_progress;
    int m_contentMaxWidth = -1;
    bool m_hasTitle = false;

    QAbstractButton *m_cancelButton = nullptr;
    bool m_cancellable = false;
    bool m_cancelRequested = false;

    QWidget *m_permissionRow = nullptr;
    QLabel *m_permissionStatusLabel = nullptr;
    QList<QAbstractButton *> m_permissionButtons;
    bool m_collapsibleBeforePermission = false;
    bool m_collapsedBeforePermission = false;
};

} // namespace AcpClient::Internal
