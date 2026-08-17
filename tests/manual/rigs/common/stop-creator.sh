#!/bin/bash
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0
#
# Stop the Qt Creator + Xvfb that launch-creator.sh started, killing ONLY the
# exact PIDs it tracked. Never uses a broad pattern kill (pkill -f qtcreator /
# pkill -f Xvfb) - that would also reach other instances on this machine.
# Qt Creator is asked to quit through the app_quit MCP tool first, so that it
# saves its settings. kill is only the fallback.
#
#   QTC_RUN_DIR   pid/log dir used by launch-creator.sh (default: ./.rig-run)
#
# The display and the MCP port are read back from QTC_RUN_DIR.
set -u

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
QTC_RUN_DIR=${QTC_RUN_DIR:-$PWD/.rig-run}
export QTC_RUN_DIR
QTC_DISPLAY=$(cat "$QTC_RUN_DIR/xvfb.display" 2>/dev/null)
QTC_MCP_PORT=$(cat "$QTC_RUN_DIR/mcp.port" 2>/dev/null)
[ -n "$QTC_MCP_PORT" ] && export QTC_MCP_PORT

qtc_pid=$(cat "$QTC_RUN_DIR/qtcreator.pid" 2>/dev/null)
if [ -n "$qtc_pid" ] && kill -0 "$qtc_pid" 2>/dev/null; then
    "$here/mcpcli.py" 'app_quit' >/dev/null 2>&1
    for _ in $(seq 1 50); do
        kill -0 "$qtc_pid" 2>/dev/null || break
        sleep 0.2
    done
fi

xvfb_killed=
for f in qtcreator.pid xvfb.pid; do
    pid=$(cat "$QTC_RUN_DIR/$f" 2>/dev/null) || continue
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        if kill "$pid" 2>/dev/null; then
            echo "killed $f=$pid"
            [ "$f" = xvfb.pid ] && xvfb_killed=1
        fi
    fi
    rm -f "$QTC_RUN_DIR/$f"
done

sleep 1
[ -n "$xvfb_killed" ] && [ -n "$QTC_DISPLAY" ] && rm -f "/tmp/.X11-unix/X${QTC_DISPLAY#:}" 2>/dev/null
echo "stopped."
