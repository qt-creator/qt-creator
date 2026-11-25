// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <coreplugin/locator/ilocatorfilter.h>

namespace ProjectExplorer::Internal {

Core::LocatorFileCache::ResultDecorator projectTopicDecorator();

class AllProjectsFilter final : public Core::ILocatorFilter
{
public:
    AllProjectsFilter();

private:
    Core::LocatorMatcherTasks matchers() final;
    Core::LocatorFileCache m_cache;
};

} // namespace ProjectExplorer::Internal
