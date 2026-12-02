// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "languagehandoff.h"

#include "debuggerengine.h"
#include "debuggertr.h"
#include "enginemanager.h"
#include "jdwp/jdwpimpl.h"
#include "stackhandler.h"
#include "threadshandler.h"

#include <utils/algorithm.h>
#include <utils/qtcassert.h>

namespace Debugger::Internal {

LanguageHandoff::LanguageHandoff(const QList<QPointer<DebuggerEngine>> &engines)
{
    for (const QPointer<DebuggerEngine> &engine : engines) {
        if (!engine)
            continue;
        if (engine->engineLanguage() == JavaLanguage && !m_machine)
            m_machine = engine;
        else if (engine->engineLanguage() == CppLanguage && !m_native)
            m_native = engine;
    }
    if (!m_machine || !m_native)
        return;

    m_machine->setHandoffPossible(true);
    connect(m_machine, &DebuggerEngine::nativeMethodEntered,
            this, &LanguageHandoff::handleNativeMethodEntered);
    connect(EngineManager::instance(), &EngineManager::engineStateChanged,
            this, &LanguageHandoff::handleEngineStateChanged);
    connect(m_native->stackHandler(), &StackHandler::stackChanged,
            this, &LanguageHandoff::handleNativeStackChanged);
    connect(m_native->threadsHandler(), &ThreadsHandler::threadsReported,
            this, &LanguageHandoff::handleNativeThreadsReported);
    m_native->setStepOutHandover([this] { return handleNativeStepOut(); });
}

LanguageHandoff::~LanguageHandoff()
{
    if (m_native)
        m_native->setStepOutHandover({});
    // A machine held at a method entry has nothing else that would let it go.
    if (m_awaitingInsertion && m_machine)
        m_machine->resumeAfterHandoff(HandoffOutcome::NotArmed);
    // Nobody is left to hand anything over to, which also lets go of a machine
    // that reached a method entry with nothing here to hear about it.
    if (m_machine)
        m_machine->setHandoffPossible(false);
    forget();
}

void LanguageHandoff::handleNativeMethodEntered(const NativeMethodEntry &entry)
{
    QTC_ASSERT(m_machine, return);
    forget();

    const QString symbol = jniEntryPoint(entry.className, entry.methodName,
                                         entry.signature, entry.overloaded);
    const DebuggerState nativeState = m_native ? m_native->state() : DebuggerNotReady;
    if (nativeState != InferiorRunOk && nativeState != InferiorStopOk) {
        answerHandoff(HandoffOutcome::NotArmed);
        return;
    }

    m_machineFrames = StackFrame::parseFrames(entry.frames, m_machine->runParameters());
    // The first frame is the native method itself, which the native stack shows already.
    if (!m_machineFrames.isEmpty()
            && m_machineFrames.first().function == entry.className + '.' + entry.methodName)
        m_machineFrames.removeFirst();
    for (StackFrame &frame : m_machineFrames) {
        frame.language = JavaLanguage;
        frame.ofCompanion = true;
        // The levels of the machine would clash with those of the native stack.
        frame.level.clear();
    }
    m_entrySymbol = symbol;
    m_steppingThreadName = entry.threadName;

    m_machine->showMessage(Tr::tr("Stepping into %1.%2(), whose native code is %3.")
                               .arg(entry.className, entry.methodName, symbol),
                           LogMisc);

    BreakpointParameters params(BreakpointByFunction);
    params.functionName = symbol;
    m_entryBreakpoint = BreakpointManager::createInternalBreakpointForEngine(params, m_native);
    m_entryClaim = Utils::findOrDefault(m_native->breakHandler()->breakpoints(),
                                        [this](const Breakpoint &bp) {
        return bp->globalBreakpoint() == m_entryBreakpoint;
    });
    if (!m_entryClaim) {
        // No engine took it, so nothing is going to stop in the native code.
        answerHandoff(HandoffOutcome::NotArmed);
        return;
    }

    // The machine stays where it is until the breakpoint is in, or it would
    // run the native method out before anything could stop in it.
    m_awaitingInsertion = true;
    const auto decide = [this] {
        if (!m_awaitingInsertion)
            return;
        if (!m_entryClaim || !m_native) {
            answerHandoff(HandoffOutcome::NotArmed);
            return;
        }
        if (m_entryClaim->state() == BreakpointDead) {
            answerHandoff(HandoffOutcome::NotArmed);
            return;
        }
        if (m_entryClaim->state() != BreakpointInserted)
            return;
        // In, but standing nowhere: the debugger of the native code knows no
        // symbol by that name, which is what a method registered at run time
        // rather than named after its class comes out as.
        const bool resolved = m_entryClaim->address() != 0
                              || !m_entryClaim->fileName().isEmpty();
        if (!resolved) {
            m_native->showMessage(Tr::tr("No %1 is there to break at. A native method that is "
                                         "registered while the program runs does not go by the "
                                         "name the Java Native Interface would give it.")
                                      .arg(m_entrySymbol), LogMisc);
        }
        answerHandoff(resolved ? HandoffOutcome::Armed
                                : HandoffOutcome::NotArmed);
    };
    // Queued: the engine reports from inside the state change that emits
    // these, and is not done with the breakpoint when the signal comes.
    m_onBreakpointChanged = connect(m_native->breakHandler(), &QAbstractItemModel::dataChanged,
                                    this, decide, Qt::QueuedConnection);
    m_onBreakpointGone = connect(m_entryClaim.data(), &QObject::destroyed,
                                 this, decide, Qt::QueuedConnection);
    decide();
}

void LanguageHandoff::answerHandoff(HandoffOutcome outcome)
{
    m_awaitingInsertion = false;
    disconnect(m_onBreakpointChanged);
    disconnect(m_onBreakpointGone);
    if (outcome == HandoffOutcome::NotArmed)
        forget();
    QTC_ASSERT(m_machine, return);
    m_machine->resumeAfterHandoff(outcome);
}

void LanguageHandoff::forget()
{
    m_awaitingInsertion = false;
    disconnect(m_onBreakpointChanged);
    disconnect(m_onBreakpointGone);
    m_arrived = false;
    m_arrivedThread.clear();
    m_arrivedThreadKnown = false;
    m_entrySymbol.clear();
    m_steppingThreadName.clear();
    m_machineFrames.clear();
    if (m_native && !m_rebuildingStack)
        showMachineFrames(false);
    m_machineFramesShown = false;
    if (m_entryBreakpoint)
        m_entryBreakpoint->deleteBreakpoint();
    m_entryBreakpoint.clear();
    m_entryClaim.clear();
}

bool LanguageHandoff::standsAtTheEntryPoint() const
{
    if (m_entrySymbol.isEmpty() || !m_native)
        return false;
    StackHandler *handler = m_native->stackHandler();
    for (int i = 0, n = handler->stackSize(); i != n; ++i) {
        if (StackHandler::jniSymbolOf(handler->frameAt(i).function) == m_entrySymbol)
            return true;
    }
    return false;
}

QString LanguageHandoff::currentNativeThread() const
{
    const Thread thread = m_native->threadsHandler()->currentThread();
    return thread ? thread->id() : QString();
}

bool LanguageHandoff::standsInTheArrivalThread() const
{
    return !m_arrivedThreadKnown || currentNativeThread() == m_arrivedThread;
}

bool LanguageHandoff::standsInTheSteppingThread() const
{
    if (m_steppingThreadName.isEmpty())
        return true;
    ThreadsHandler *threads = m_native->threadsHandler();
    const Thread thread = threads->currentThread();
    const QString name = thread ? thread->threadData.name : QString();
    if (name.isEmpty())
        return true;
    // The system keeps 15 characters of a thread's name, from either end. A
    // shorter name was not cut and has to match as it is.
    const auto sameThread = [this](const QString &other) {
        constexpr qsizetype truncatedLength = 15;
        if (other == m_steppingThreadName)
            return true;
        const bool otherIsShorter = other.size() < m_steppingThreadName.size();
        const QString &shorter = otherIsShorter ? other : m_steppingThreadName;
        const QString &longer = otherIsShorter ? m_steppingThreadName : other;
        return shorter.size() == truncatedLength
               && (longer.startsWith(shorter) || longer.endsWith(shorter));
    };
    if (sameThread(name))
        return true;
    // The native side does not always know a thread by its Java name: the main
    // thread is "main" in one and the name of the process in the other. Only
    // when another thread does carry the name is this one known to be foreign.
    bool otherCarriesTheName = false;
    threads->forItemsAtLevel<1>([&](ThreadItem *item) {
        if (item != thread.data() && !item->threadData.name.isEmpty()
                && sameThread(item->threadData.name))
            otherCarriesTheName = true;
    });
    return !otherCarriesTheName;
}

void LanguageHandoff::showMachineFrames(bool show)
{
    if (m_machineFramesShown == show)
        return;
    m_machineFramesShown = show;
    m_rebuildingStack = true;
    m_native->stackHandler()->setCompanionFrames(show ? m_machineFrames : StackFrames(),
                                                     m_entrySymbol);
    m_rebuildingStack = false;
}

void LanguageHandoff::handleNativeThreadsReported()
{
    const bool decideNow = m_stackLeftUndecided;
    m_stackLeftUndecided = false;
    m_threadsReportedInThisStop = true;
    if (m_arrived && !m_arrivedThreadKnown) {
        m_arrivedThread = currentNativeThread();
        m_arrivedThreadKnown = true;
    }
    // A stack that came before the threads was left undecided.
    if (decideNow)
        handleNativeStackChanged();
}

void LanguageHandoff::handleNativeStackChanged()
{
    if (m_rebuildingStack || m_entrySymbol.isEmpty())
        return;
    // Until the threads are reported, the current thread is still the one of
    // the previous stop, which says nothing about this stack.
    if (m_arrived && m_arrivedThreadKnown && !m_threadsReportedInThisStop) {
        m_stackLeftUndecided = true;
        return;
    }
    if (m_arrived && !standsInTheArrivalThread()) {
        // The frames the virtual machine had behind the call are the ones of
        // the thread that made it, and no other thread has them below its own.
        showMachineFrames(false);
        return;
    }
    if (!standsAtTheEntryPoint()) {
        // Either the stop is somewhere else entirely, or the native method has
        // been left behind. Either way the frames of the virtual machine are
        // no longer the ones below these. A stack cut short above the entry
        // point says nothing about that.
        if (m_arrived && !m_native->stackHandler()->isStackTruncated())
            forget();
        return;
    }
    if (m_arrived) {
        showMachineFrames(true);
        return;
    }

    // Another thread that calls the same native method did not step into it,
    // and the breakpoint stays for the one that did.
    if (!m_threadsReportedInThisStop && !m_steppingThreadName.isEmpty()) {
        m_stackLeftUndecided = true;
        return;
    }
    if (!standsInTheSteppingThread())
        return;

    // The program reached the native code, so the handover came about: the
    // breakpoint that led here has done its work, and the frames the virtual
    // machine had behind the call belong under the native ones.
    m_arrived = true;
    m_arrivedThread = currentNativeThread();
    m_arrivedThreadKnown = m_threadsReportedInThisStop;
    if (m_entryBreakpoint)
        m_entryBreakpoint->deleteBreakpoint();
    m_entryBreakpoint.clear();
    m_entryClaim.clear();
    showMachineFrames(true);
}

void LanguageHandoff::handleEngineStateChanged(DebuggerEngine *engine)
{
    if (engine == m_native) {
        m_threadsReportedInThisStop = false;
        m_stackLeftUndecided = false;
    }
    if (engine == m_machine && engine->state() == InferiorStopOk) {
        // The virtual machine is standing again, which is where the step that
        // was handed over ends. Nothing of the native side belongs to it.
        forget();
        return;
    }
    // The breakpoint is what the machine is held for, and a debugger that is
    // on its way out is not going to report one either way. Waiting for it
    // would leave the machine standing there for the rest of the session.
    // Inserting it can take a temporary stop, so the requested states in
    // between do not count.
    if (engine == m_native && m_awaitingInsertion) {
        switch (engine->state()) {
        case DebuggerNotReady:
        case EngineSetupFailed:
        case EngineRunFailed:
        case InferiorRunFailed:
        case InferiorStopFailed:
        case InferiorShutdownRequested:
        case InferiorShutdownFinished:
        case EngineShutdownRequested:
        case EngineShutdownFinished:
        case DebuggerFinished:
            answerHandoff(HandoffOutcome::NotArmed);
            break;
        default:
            break;
        }
    }
}

bool LanguageHandoff::handleNativeStepOut()
{
    if (!m_native || !m_machine || m_native->state() != InferiorStopOk)
        return false;
    StackFrame frame = m_native->stackHandler()->currentFrame();
    if (frame.ofCompanion) {
        // The Java callers stand below the entry point: leaving any of them
        // means leaving the native method first.
        if (!m_arrived || !standsInTheArrivalThread())
            return false;
        frame.function = m_entrySymbol;
    }
    const QString symbol = StackHandler::jniSymbolOf(frame.function);
    if (symbol.isEmpty())
        return false;

    // The step out is armed for the thread that made the call only.
    if (m_arrived && symbol == m_entrySymbol && standsInTheArrivalThread()) {
        // The step out of the native frame is still armed in the virtual
        // machine, so letting the native code run out brings the program back.
        m_machine->showMessage(Tr::tr("Stepping out of %1 and back into the Java code that "
                                      "called it.").arg(symbol), LogMisc);
        m_native->handleExecContinue();
        return true;
    }

    // Reached without a handover, so the virtual machine has nothing armed. Its
    // agent would only learn of a step out once the native code runs, which may
    // be after the code has returned, so the native debugger steps out itself.
    return false;
}

} // namespace Debugger::Internal
