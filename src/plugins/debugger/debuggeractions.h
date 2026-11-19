// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/aspects.h>

#include <QMap>

namespace Utils { class Environment; }

namespace Debugger::Internal {

// Stored as the index of DebuggerSettings::debugInfoDMode.
enum DebugInfoDMode {
    DebugInfoDDisabled = 0,
    DebugInfoDFromEnvironment,
    DebugInfoDCustom
};

class DebuggerSettings
{
public:
    DebuggerSettings();

    static QString dump();

    // Page 1: General
    Utils::BoolAspect &useAlternatingRowColors;
    Utils::BoolAspect &useAnnotationsInMainEditor;
    Utils::BoolAspect &useToolTipsInMainEditor;
    Utils::BoolAspect &closeSourceBuffersOnExit;
    Utils::BoolAspect &closeMemoryBuffersOnExit;
    Utils::BoolAspect &raiseOnInterrupt;
    Utils::BoolAspect &raiseInferiorOnContinue;
    Utils::BoolAspect &breakpointsFullPathByDefault;
    Utils::BoolAspect &resolveBreakpointSymlinks;
    Utils::BoolAspect &lookUpSourcesOnDebuggerDevice;
    Utils::BoolAspect &warnOnReleaseBuilds;
    Utils::BoolAspect &collapseMachineryFrames;
    Utils::BoolAspect &useGenericDebugger;
    Utils::IntegerAspect &maximalStackDepth;

    Utils::BoolAspect &fontSizeFollowsEditor;
    Utils::BoolAspect &switchModeOnExit;
    Utils::BoolAspect &showQmlObjectTree;
    Utils::BoolAspect &stationaryEditorWhileStepping;
    Utils::BoolAspect &showSourceBesideDisassembly;
    Utils::BoolAspect &forceLoggingToConsole;
    Utils::BoolAspect &showUnsupportedBreakpointWarning;

    Utils::TypedAspect<QMap<QString, QString>> &sourcePathMap;

    Utils::BoolAspect &registerForPostMortem;

    // Page 2: Gdb
    Utils::IntegerAspect &gdbWatchdogTimeout;
    Utils::BoolAspect &skipKnownFrames;
    Utils::BoolAspect &useMessageBoxForSignals;
    Utils::BoolAspect &adjustBreakpointLocations;
    Utils::BoolAspect &useDynamicType;
    Utils::BoolAspect &loadGdbInit;
    Utils::BoolAspect &loadGdbDumpers;
    Utils::BoolAspect &intelFlavor;
    Utils::BoolAspect &usePseudoTracepoints;
    Utils::BoolAspect &useIndexCache;
    Utils::SelectionAspect &debugInfoDMode;
    Utils::StringAspect &debugInfoDUrls;
    Utils::IntegerAspect &debugInfoDTimeout;
    Utils::StringAspect &gdbStartupCommands;
    Utils::StringAspect &gdbPostAttachCommands;

    Utils::BoolAspect &targetAsync;
    Utils::BoolAspect &targetNonStop;
    Utils::BoolAspect &autoEnrichParameters;
    Utils::BoolAspect &breakOnThrow;
    Utils::BoolAspect &breakOnCatch;
    Utils::BoolAspect &breakOnWarning;
    Utils::BoolAspect &breakOnFatal;
    Utils::BoolAspect &breakOnAbort;
    Utils::BoolAspect &breakOnSanitizer;
    Utils::BoolAspect &enableReverseDebugging;
    Utils::BoolAspect &multiInferior;

    // Page 4: Locals and expressions
    Utils::BoolAspect &useDebuggingHelpers;
    Utils::BoolAspect &allowInferiorCalls;
    Utils::BoolAspect &useCodeModel;
    Utils::BoolAspect &showThreadNames;
    Utils::FilePathAspect &extraDumperFile;   // For loading a file. Recommended.
    Utils::StringAspect &extraDumperCommands; // To modify an existing setup.

    Utils::BoolAspect &showStdNamespace;
    Utils::BoolAspect &showQtNamespace;
    Utils::BoolAspect &showQObjectNames;
    Utils::BoolAspect &showVariablesFromAllScopes;

    Utils::IntegerAspect &maximalStringLength;
    Utils::IntegerAspect &displayStringLimit;
    Utils::IntegerAspect &defaultArraySize;

    // Page 5: CDB
    Utils::StringAspect cdbAdditionalArguments;
    Utils::StringListAspect cdbBreakEvents;
    Utils::BoolAspect cdbBreakOnCrtDbgReport;
    Utils::BoolAspect useCdbConsole;
    Utils::BoolAspect cdbUsePythonDumper;
    Utils::BoolAspect cdbJustMyCode;
    Utils::BoolAspect firstChanceExceptionTaskEntry;
    Utils::BoolAspect secondChanceExceptionTaskEntry;
    Utils::BoolAspect ignoreFirstChanceAccessViolation;
    Utils::BoolAspect enableHeapDebugging;

    // Page 6: CDB Paths
    Utils::StringListAspect cdbSymbolPaths;
    Utils::StringListAspect cdbSourcePaths;

    // Without pages
    Utils::BoolAspect alwaysAdjustColumnWidths;
    Utils::BaseAspect settingsDialog;
    Utils::BoolAspect autoQuit;
    Utils::BoolAspect lockView;
    Utils::BoolAspect logTimeStamps;

    // Stack
    Utils::BaseAspect expandStack;
    Utils::BaseAspect createFullBacktrace;
    Utils::BoolAspect useToolTipsInStackView;

    // Watchers & Locals
    Utils::BoolAspect autoDerefPointers;
    Utils::BoolAspect sortStructMembers;
    Utils::BoolAspect useToolTipsInLocalsView;

    // Breakpoints
    Utils::BoolAspect synchronizeBreakpoints; // ?
    Utils::BoolAspect allPluginBreakpoints;
    Utils::BoolAspect selectedPluginBreakpoints;
    Utils::BoolAspect noPluginBreakpoints;
    Utils::StringAspect selectedPluginBreakpointsPattern;
    Utils::BoolAspect useToolTipsInBreakpointsView;

    // QML Tools
    Utils::BoolAspect showAppOnTop;

    Utils::AspectContainer all; // All
    Utils::AspectContainer page5; // CDB
    Utils::AspectContainer page6; // CDB Paths

private:
    DebuggerSettings(const DebuggerSettings &) = delete;
    DebuggerSettings &operator=(const DebuggerSettings &) = delete;
};

DebuggerSettings &settings();

bool isDebugInfoDEnabled();
void setupDebugInfoDEnvironment(Utils::Environment &environment);

QString msgSetBreakpointAtFunction(const char *function);
QString msgSetBreakpointAtFunctionToolTip(const char *function, const QString &hint = {});

} // Debugger::Internal
