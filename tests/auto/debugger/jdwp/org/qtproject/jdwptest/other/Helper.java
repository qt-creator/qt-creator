// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

package org.qtproject.jdwptest.other;

import org.qtproject.jdwptest.NativeCall;

public class Helper
{
    public static int describe()
    {
        int answer = 2; // other-describe
        return answer;
    }

    // Another package than the call it makes: a breakpoint here waits for
    // this package only, so the class that is called is first heard of when
    // it is entered.
    public static int callNative()
    {
        int answer = NativeCall.doubled(21); // native-first
        return answer;
    }
}
