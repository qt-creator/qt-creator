// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

package org.qtproject.jdwptest;

// Methods whose code is not Java, which the virtual machine cannot stop
// inside: a step into one of them is handed over to the debugger of the
// native code.
public class NativeCall
{
    public static native int doubled(int value);

    // Two of one name, which is what makes the entry point of the native code
    // carry the types of its arguments as well.
    static native int twice(int value);

    static native String twice(String value);

    // A name the class declares native once and in Java besides, which is
    // none of the linker's business: the short form is what it goes by.
    static native int single(int value);

    static String single(String value)
    {
        return value + value;
    }

    static void load(String library)
    {
        System.load(library);
    }

    static int work(int value)
    {
        int result = doubled(value); // native-call
        return result; // native-return
    }

    static int overloaded(int value)
    {
        int result = twice(value); // native-overloaded-call
        return result; // native-overloaded-return
    }

    static int shared(int value)
    {
        int result = single(value); // native-shared-call
        return result; // native-shared-return
    }
}
