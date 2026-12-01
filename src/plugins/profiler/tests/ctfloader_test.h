// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QObject>

namespace Profiler::Internal {

class CtfLoaderTest : public QObject
{
    Q_OBJECT

private slots:
    void testThreadsFromPacketContext();
    void testThreadsFromEachPacketContext();
    void testEpochClockOffsetKeepsResolution();
    void testATimestampPastTheClockIsNotWrapped();
    void testClocklessStreamKeepsResolution();
    void testStreamOfAnUndeclaredClockKeepsResolution();
    void testThreadLanesStayDistinctAcrossTraces();
    void testUnnamedTraceIsCalledAfterItsRecording();
    void testProvidersOfATrace();
    void testLoadRestrictedToOneProvider();
    void testEventsOfNoProviderAreAlwaysLoaded();
    void testRestrictingAProviderReloadsTheTrace();
    void testThreadsAreKnownByNameAcrossTraces();
    void testAThreadRestrictionOutlivesAProviderChange();
    void testARestrictionReplacesOneFromAClearedProvider();
    void testTheShownRangeOutlivesAProviderChange();
    void testClearedViewsShowTheNextTraceWhole();
    void testClearingDuringALoadShowsTheNextTrace();
    void testRestrictionToASilentProviderSaysSo();
};

} // namespace Profiler::Internal
