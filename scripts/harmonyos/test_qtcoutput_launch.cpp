// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtcoutput_launch.h"

#include <cstdio>
#include <string>
#include <string_view>

using namespace QtcOutput;

static int failures = 0;

static void check(bool condition, const char *what)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
}

static void testParseLaunchUri()
{
    const std::string token(32, 'a');
    const std::string prefix = "qtcreator-run-0123://run/";
    const std::string uri = prefix + "4242/" + token;
    const auto target = parseLaunchUri(uri);
    check(target && target->port == 4242 && target->token == token, "valid uri");

    check(!parseLaunchUri("other://run/4242/" + token), "foreign scheme");
    check(!parseLaunchUri("qtcreator-run-0123://stop/4242/" + token), "wrong host");
    check(!parseLaunchUri(prefix + "4242" + token), "no separator");
    check(!parseLaunchUri(prefix + "0/" + token), "port 0");
    check(!parseLaunchUri(prefix + "65536/" + token), "port out of range");
    check(!parseLaunchUri(prefix + "42x/" + token), "port with junk");
    check(!parseLaunchUri(prefix + "/" + token), "empty port");
    check(!parseLaunchUri(prefix + "4242/" + token.substr(1)), "short token");
    check(!parseLaunchUri(prefix + "4242/" + token + "a"), "long token");
    check(!parseLaunchUri(prefix + "4242/" + std::string(32, 'A')), "upper-case token");
    check(!parseLaunchUri(prefix + "4242/" + std::string(32, 'g')), "non-hex token");
}

static void testAppendArguments()
{
    using namespace std::string_view_literals;
    std::string arguments;
    check(appendArguments(arguments, "[\"a\","sv) == ArgumentsState::Incomplete, "first part");
    check(appendArguments(arguments, "\"b\"]\0"sv) == ArgumentsState::Complete, "last part");
    check(arguments == "[\"a\",\"b\"]", "joined parts");

    std::string empty;
    check(appendArguments(empty, "\0"sv) == ArgumentsState::Complete && empty.empty(),
          "terminator only");

    std::string trailing;
    check(appendArguments(trailing, "[]\0x"sv) == ArgumentsState::Invalid,
          "bytes after the terminator");

    std::string large(64 * 1024, 'x');
    check(appendArguments(large, "\0"sv) == ArgumentsState::Complete, "largest arguments");
    std::string tooLarge(64 * 1024, 'x');
    check(appendArguments(tooLarge, "y"sv) == ArgumentsState::Invalid, "arguments too long");
}

int main()
{
    testParseLaunchUri();
    testAppendArguments();
    return failures == 0 ? 0 : 1;
}
