// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/aspects.h>

namespace QtProfiler {

class QtProfilerSettings : public Utils::AspectContainer
{
public:
    QtProfilerSettings();

    void addRecentFile(const Utils::FilePath &filePath);
    Utils::FilePaths sanitizedRecentFiles();

    Utils::FilePathAspect lastTraceFile{this};
    Utils::ByteArrayAspect windowGeometry{this};
    Utils::FilePathListAspect recentFiles{this};
    // Whether usage statistics are sent, and whether the user was asked yet.
    // Only meaningful in a build that has Qt Insight Tracker (see qtprofilerinsight.h).
    Utils::BoolAspect usageStatistics{this};
    Utils::BoolAspect usageStatisticsAsked{this};

    // Not persisted. A command line passed via --launch; the window sets every
    // backend's launch settings from these, overriding what they persisted (see
    // ProfilerRecorder::setLaunchTarget). Backend-specific recording options
    // (executable, arguments, interval, host/port, ...) live in each backend's
    // own settings.
    Utils::FilePathAspect recordExecutable{this};
    Utils::StringAspect recordArguments{this};
    Utils::BoolAspect exitOnError{this};
    Utils::BoolAspect withRpc{this};
    // Embedded in a host that supplies the trace itself (see --embedded). Hides
    // everything that would open, switch or close a trace behind the host's back.
    Utils::BoolAspect embedded{this};
};

QtProfilerSettings &settings();

} // namespace QtProfiler
