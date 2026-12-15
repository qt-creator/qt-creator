// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

namespace AcpClient::Constants {

inline constexpr char ACTION_ID[] = "AcpClient.Action";
inline constexpr char MENU_ID[] = "AcpClient.Menu";
inline constexpr char SHOW_CHAT_ACTION_ID[] = "AcpClient.ShowChat";
inline constexpr char OUTPUT_PANE_ID[] = "AcpClient.ChatPanel";
inline constexpr char INSPECT_ACTION_ID[] = "AcpClient.Inspect";
inline constexpr char SHOW_CHAT_SIDEPANEL_ACTION_ID[] = "AcpClient.ShowChatSidePanel";
inline constexpr char C_ACP_CHAT[] = "AcpClient.Chat";
inline constexpr char CHAT_EDITOR_ID[] = "AcpClient.ChatEditor";
inline constexpr char AGENT_PROJECT_WIZARD_CATEGORY[] = "C.AI";
// Sent to Qt Creator's own MCP server by the agent of a chat, so that a tool
// call can tell which chat it came from.
inline constexpr char CHAT_ID_HEADER[] = "X-Qt-Creator-Chat";

} // namespace AcpClient::Constants
