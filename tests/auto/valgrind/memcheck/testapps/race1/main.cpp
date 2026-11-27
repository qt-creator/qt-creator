// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <thread>

static int counter = 0;

int main()
{
    std::thread thread([] { ++counter; });
    ++counter;
    thread.join();
    return 0;
}
