// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

// The code behind the native methods of NativeCall.java, built by the test
// itself against the headers of whichever JDK it found.

#include <jni.h>

extern "C" JNIEXPORT jint JNICALL
Java_org_qtproject_jdwptest_NativeCall_doubled(JNIEnv *, jclass, jint value)
{
    return value * 2;
}

// The name of an overloaded method carries the types of its arguments, so
// this one answers to the long form alone.
extern "C" JNIEXPORT jint JNICALL
Java_org_qtproject_jdwptest_NativeCall_twice__I(JNIEnv *, jclass, jint value)
{
    return value + value;
}

// Declared native once and in Java besides, which leaves it the short name.
extern "C" JNIEXPORT jint JNICALL
Java_org_qtproject_jdwptest_NativeCall_single(JNIEnv *, jclass, jint value)
{
    return value + 1;
}
