// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "breakhandler.h"
#include "debuggerengineinterface.h"
#include "stackframe.h"

#include <QObject>
#include <QPointer>

namespace Debugger::Internal {

class DebuggerEngine;

// Brings the two debuggers of a session that runs a virtual machine over
// native code together, where a step in one language leads into the other.
//
// The virtual machine cannot stop inside a method it did not compile, and the
// native debugger cannot be asked anything while it holds the program: a stop
// of it freezes every thread of the process, and the agent that speaks for the
// machine is one of them. So everything here is driven from the side that can
// still be talked to. A step into a native method stops the machine at the
// entry of it, which is where the native debugger is asked to put a breakpoint
// into the code behind it, and only then is the machine let go. The step stays
// armed while the native code runs, so where that code returns is where the
// virtual machine stops again - which is what a step out of it comes back on.
class LanguageHandoff final : public QObject
{
public:
    explicit LanguageHandoff(const QList<QPointer<DebuggerEngine>> &engines);
    ~LanguageHandoff() override;

private:
    void handleNativeMethodEntered(const NativeMethodEntry &entry);
    void handleEngineStateChanged(DebuggerEngine *engine);
    void handleNativeStackChanged();
    void handleNativeThreadsReported();
    // Whether the step out was handed over, which leaves it to the engine of
    // the language the native method was called from.
    bool handleNativeStepOut();

    void answerHandoff(HandoffOutcome outcome);
    // Takes back what the handover left behind, the breakpoint at the entry
    // point first of all.
    void forget();
    bool standsAtTheEntryPoint() const;
    QString currentNativeThread() const;
    bool standsInTheArrivalThread() const;
    bool standsInTheSteppingThread() const;
    void showMachineFrames(bool show);

    QPointer<DebuggerEngine> m_machine;
    QPointer<DebuggerEngine> m_native;

    // The breakpoint at the entry point of the native code, which stands only
    // until the program reaches it.
    GlobalBreakpoint m_entryBreakpoint;
    Breakpoint m_entryClaim;
    QString m_entrySymbol;
    // The thread of the virtual machine that made the call.
    QString m_steppingThreadName;
    // The frames the virtual machine had behind the call, which is what the
    // native stack is shown above once the handover came about.
    StackFrames m_machineFrames;
    // What waits for the breakpoint to be in, which has to go again as soon
    // as it is: another handover would hear about the one before it.
    QMetaObject::Connection m_onBreakpointChanged;
    QMetaObject::Connection m_onBreakpointGone;
    bool m_awaitingInsertion = false;
    bool m_arrived = false;
    // The thread the program reached the native code in. Some engines report
    // the threads of a stop after its stack, so until they have, the current
    // thread is the one of the stop before and the arrival thread is not known.
    QString m_arrivedThread;
    bool m_arrivedThreadKnown = false;
    bool m_threadsReportedInThisStop = false;
    bool m_stackLeftUndecided = false;
    bool m_machineFramesShown = false;
    bool m_rebuildingStack = false;
};

} // namespace Debugger::Internal
