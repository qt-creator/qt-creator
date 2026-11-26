// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "debugger_global.h"

#include <QMetaType>
#include <QString>

#include <utils/filepath.h>
#include <utils/textutils.h>

namespace Debugger {

class DebuggerRunParameters;

namespace Internal {

class GdbMi;

// Whether a file holds source of a language that compiles to classes a Java
// virtual machine can be stopped in. Kotlin names its sources in the class
// files it produces exactly as Java does, so nothing below this tells the two
// apart.
DEBUGGER_EXPORT bool isJvmSource(const Utils::FilePath &file);

// "com.example.Foo.bar". Go writes "main.main" as well, so this only means a
// class member in a session that debugs a virtual machine.
DEBUGGER_EXPORT bool isJvmMember(const QString &name);

// The name without surrounding whitespace and a trailing "()".
DEBUGGER_EXPORT QString jvmMemberSpec(const QString &name);

//////////////////////////////////////////////////////////////////
//
// BreakpointData
//
//////////////////////////////////////////////////////////////////

//! \enum Debugger::Internal::BreakpointType

// Note: Keep synchronized with similar definitions in dumper.py
enum BreakpointType
{
    UnknownBreakpointType,
    BreakpointByFileAndLine,
    BreakpointByFunction,
    BreakpointByAddress,
    BreakpointAtThrow,
    BreakpointAtCatch,
    BreakpointAtMain,
    BreakpointAtFork,
    BreakpointAtExec,
    BreakpointAtSysCall,
    WatchpointAtAddress,
    WatchpointAtExpression,
    BreakpointOnQmlSignalEmit,
    BreakpointAtJavaScriptThrow,
    LastBreakpointType
};

//! \enum Debugger::Internal::BreakpointState
enum BreakpointState
{
    BreakpointNew,
    BreakpointInsertionRequested,  //!< Inferior was told about bp, not ack'ed.
    BreakpointInsertionProceeding,
    BreakpointInserted,
    BreakpointUpdateRequested,
    BreakpointUpdateProceeding,
    BreakpointRemoveRequested,
    BreakpointRemoveProceeding,
    BreakpointDead
};

//! \enum Debugger::Internal::BreakpointPathUsage
enum BreakpointPathUsage
{
    BreakpointPathUsageEngineDefault, //!< Default value that suits the engine.
    BreakpointUseFullPath,            //!< Use full path to avoid ambiguities. Slow with gdb.
    BreakpointUseShortPath            //!< Use filename only, in case source files are relocated.
};

//! \enum Debugger::Internal::WatchpointAccess
enum WatchpointAccess
{
    WatchpointWrite,     //!< Stop when the data is written.
    WatchpointRead,      //!< Stop when the data is read.
    WatchpointReadWrite  //!< Stop when the data is read or written.
};

enum BreakpointColumns
{
    BreakpointNumberColumn,
    BreakpointFunctionColumn,
    BreakpointFileColumn,
    BreakpointLineColumn,
    BreakpointAddressColumn,
    BreakpointConditionColumn,
    BreakpointIgnoreColumn,
    BreakpointThreadsColumn
};

enum BreakpointPart
{
    NoParts         = 0,
    FileAndLinePart = (1 <<  0),
    FunctionPart    = (1 <<  1),
    AddressPart     = (1 <<  2),
    ExpressionPart  = (1 <<  3),
    ConditionPart   = (1 <<  4),
    IgnoreCountPart = (1 <<  5),
    ThreadSpecPart  = (1 <<  6),
    ModulePart      = (1 <<  7),
    TracePointPart  = (1 <<  8),

    EnabledPart     = (1 <<  9),
    TypePart        = (1 << 10),
    PathUsagePart   = (1 << 11),
    CommandPart     = (1 << 12),
    MessagePart     = (1 << 13),
    OneShotPart     = (1 << 14),
    AccessPart      = (1 << 15),
    HardwarePart    = (1 << 16),

    AllConditionParts = ConditionPart|IgnoreCountPart|ThreadSpecPart
               |OneShotPart,

    AllParts = FileAndLinePart|FunctionPart
               |ExpressionPart|AddressPart|ConditionPart
               |IgnoreCountPart|ThreadSpecPart|ModulePart|TracePointPart
               |EnabledPart|TypePart|PathUsagePart|CommandPart|MessagePart
               |OneShotPart|AccessPart|HardwarePart
};
Q_DECLARE_FLAGS(BreakpointParts, BreakpointPart)
Q_DECLARE_OPERATORS_FOR_FLAGS(BreakpointParts)

class DEBUGGER_EXPORT BreakpointParameters
{
public:
    explicit BreakpointParameters(BreakpointType = UnknownBreakpointType);
    BreakpointParts differencesTo(const BreakpointParameters &rhs) const;
    bool isValid() const;
    bool equals(const BreakpointParameters &rhs) const;
    bool conditionsMatch(const QString &other) const;
    bool isWatchpoint() const
        { return type == WatchpointAtAddress || type == WatchpointAtExpression; }
    bool isLocatedAt(const Utils::FilePath &file, int line, const Utils::FilePath &markerFile) const;
    // Enough for now.
    bool isBreakpoint() const { return !isWatchpoint() && !isTracepoint(); }
    bool isTracepoint() const { return tracepoint; }
    bool isCppBreakpoint() const;
    Utils::FilePath fileNameForDebugger() const;
    bool isQmlFileAndLineBreakpoint() const;
    QString toString() const;
    void updateLocation(const DebuggerRunParameters &rp, const QString &location); // file.cpp:42
    void updateFromGdbOutput(const GdbMi &bkpt, const DebuggerRunParameters &rp);

    bool operator==(const BreakpointParameters &p) const { return equals(p); }

    BreakpointType type;     //!< Type of breakpoint.
    bool enabled;            //!< Should we talk to the debugger engine?
    BreakpointPathUsage pathUsage;  //!< Should we use the full path when setting the bp?
    Utils::FilePath fileName;//!< Short name of source file.
    QString condition;       //!< Condition associated with breakpoint.
    int ignoreCount;         //!< Ignore count associated with breakpoint.
    Utils::Text::Position textPosition;     //!< Line and column in source file.
    quint64 address;         //!< Address for address based data breakpoints.
    QString expression;      //!< Expression for expression based data breakpoints.
    uint size;               //!< Size of watched area for data breakpoints.
    uint bitpos;             //!< Location of watched bitfield within watched area.
    uint bitsize;            //!< Size of watched bitfield within watched area.
    WatchpointAccess access = WatchpointWrite; //!< Access that triggers a data breakpoint.
    // Thread specification. A JVM object id there, so as wide as a pointer.
    qint64 threadSpec;
    QString functionName;
    QString module;          //!< module for file name
    QString command;         //!< command to execute
    QString message;         //!< message
    bool tracepoint;
    bool oneShot;            //!< Should this breakpoint trigger only once?
    bool hardware = false;   //!< Use a hardware breakpoint unit, not a written trap?

    bool pending = true;     //!< Breakpoint not fully resolved.
    std::optional<int> hitCount; //!< Number of times this has been hit.
};

// A tracepoint message carries captures: the $ADDRESS family, or an expression
// in braces. The order is gdbtracepoint.py's capture types, which is what the
// dumper side is told.
enum class TracepointCaptureType {
    Address, Caller, Callstack, FilePos, Function,
    Pid, ProcessName, Tick, Tid, ThreadName, Expression
};

class TracepointCapture
{
public:
    TracepointCaptureType type;
    QString expression;
    int start = 0;
    int end = 0;
};

// Not for a native debugger, nor for an interpreter it drives. Without
// \a javaDebugging a dotted name is taken as native.
DEBUGGER_EXPORT bool isVirtualMachineBreakpoint(BreakpointType type,
                                                const Utils::FilePath &fileName,
                                                const QString &functionName,
                                                bool javaDebugging);

DEBUGGER_EXPORT bool isVirtualMachineBreakpoint(const BreakpointParameters &params,
                                                bool javaDebugging);

QString gdbWatchCommand(WatchpointAccess access);
QString breakpointInsertionHint(const QString &gdbOutput);

QList<TracepointCapture> parseTracepointCaptures(const QString &message);
QString formatTracepointMessage(const QString &message,
                                const QList<TracepointCapture> &captures,
                                const GdbMi &values,
                                const GdbMi &expressions);
QString tracepointCommandOutput(const GdbMi &result);

} // namespace Internal
} // namespace Debugger

Q_DECLARE_OPERATORS_FOR_FLAGS(Debugger::Internal::BreakpointParts)
