# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

cmake_minimum_required(VERSION 3.22)
project(QtcHarmonyOsTemplate LANGUAGES CXX)
find_package(Qt6 REQUIRED COMPONENTS Gui)
qt_standard_project_setup()

set(QTC_HARMONYOS_TEMPLATE_BUNDLE "" CACHE STRING
    "Bundle name of the template, which Qt Creator replaces")
set(QTC_HARMONYOS_TARGET_SDK_VERSION "" CACHE STRING
    "targetSdkVersion of the template, as build-profile.json5 names it")
if (NOT QTC_HARMONYOS_TEMPLATE_BUNDLE OR NOT QTC_HARMONYOS_TARGET_SDK_VERSION)
  message(FATAL_ERROR
    "QTC_HARMONYOS_TEMPLATE_BUNDLE and QTC_HARMONYOS_TARGET_SDK_VERSION are required")
endif()

qt_add_executable(QtcHarmonyOsTemplate main.cpp)
set_target_properties(QtcHarmonyOsTemplate PROPERTIES
    QT_HARMONYOS_APP_BUNDLE_NAME "${QTC_HARMONYOS_TEMPLATE_BUNDLE}"
    QT_HARMONYOS_TARGET_SDK_VERSION "${QTC_HARMONYOS_TARGET_SDK_VERSION}")
target_link_libraries(QtcHarmonyOsTemplate PRIVATE Qt6::Gui)
qt_add_harmonyos_permission(QtcHarmonyOsTemplate NAME ohos.permission.INTERNET)
