// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

// Holds a HarmonyOS application at startup so that a debugger can be attached to one that
// has not run yet. Built for the device and added to the application library's DT_NEEDED
// entries, which the loader initializes before the library that names them - so before any
// static initializer of the application and before main(). Nothing here comes from the
// application or from Qt, so a plain C++ program is held the same way a Qt one is.
//
// The device refuses PTRACE_TRACEME, which leaves starting the debug server to the
// application itself, and there is no channel that tells a launch it should wait: the
// framework passes no environment, the parameter store is root-only, and nothing the host
// can write is readable this early. What is left is the device's own loopback. A listener
// on the gate port means the tools are waiting on the other side, and a refused connect is
// an ordinary launch.
//
// The connection stays open and carries lines. The application says
// "hello pid <n> uid <u> name <process>", and the listener answers "go" for a launch it does
// not debug or "hold". After "hold" the application starts the server and says
// "ready <server>", or "error <text>" and goes on, and later "released" or
// "error timed out". From then on a closed gate ends the hold. A listener that closes the
// connection before it answers, as an hdc reverse forward from a host does, gets the hold
// without that last part.

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// Cleared by the debugger once it has attached and placed the modules.
extern "C" __attribute__((visibility("default"))) volatile bool qtc_waitForDebugger = true;

// Read straight out of the process by the debugger. Nothing else reports from here: hilog
// carries nothing this early, and the platform will stat a file in the application sandbox
// but not transfer it.
extern "C" __attribute__((visibility("default"))) char qtc_launchDump[1024] = {0};

extern "C" char **environ;

#ifndef QTC_WAIT_TIMEOUT_MS
#define QTC_WAIT_TIMEOUT_MS 60000
#endif
#ifndef QTC_ANSWER_TIMEOUT_MS
#define QTC_ANSWER_TIMEOUT_MS 10000
#endif
#ifndef QTC_SERVER_TIMEOUT_MS
#define QTC_SERVER_TIMEOUT_MS 10000
#endif
#ifndef QTC_SOCKET_FOLDERS
#define QTC_SOCKET_FOLDERS \
    "/data/storage/el2/base/files", "/data/storage/el2/base/temp", "/data/storage/el2/base/cache"
#endif

static const int pollIntervalMs = 10;

enum class Answer { Go, Hold, Closed };

static long long nowMs()
{
    timespec now = {};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000LL + now.tv_nsec / 1000000;
}

static void note(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    const size_t at = ::strlen(qtc_launchDump);
    ::vsnprintf(qtc_launchDump + at, sizeof(qtc_launchDump) - at - 1, format, args);
    va_end(args);
}

static void say(int gate, const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    const int length = ::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length > 0)
        ::send(gate, line, size_t(std::min(length, int(sizeof(line)) - 1)), MSG_NOSIGNAL);
}

static int openGate()
{
    const int gate = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (gate < 0) {
        note("gate: no socket (errno %d)\n", errno);
        return -1;
    }
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = ::htons(QTC_GATE_PORT);
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    if (::connect(gate, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        note("gate: connect to port %d failed (errno %d)\n", QTC_GATE_PORT, errno);
        ::close(gate);
        return -1;
    }
    return gate;
}

static Answer readAnswer(int gate)
{
    std::string line;
    for (const long long deadline = nowMs() + QTC_ANSWER_TIMEOUT_MS; nowMs() < deadline;) {
        pollfd ready = {gate, POLLIN, 0};
        if (::poll(&ready, 1, pollIntervalMs) <= 0)
            continue;
        char byte;
        const ssize_t got = ::recv(gate, &byte, 1, 0);
        if (got < 0 && errno == EINTR)
            continue;
        if (got != 1)
            return Answer::Closed;
        if (byte != '\n') {
            line += byte;
            continue;
        }
        if (line == "go")
            return Answer::Go;
        if (line == "hold")
            return Answer::Hold;
        line.clear();
    }
    return Answer::Closed;
}

// The platform names the process of an application after its bundle.
static std::string processName()
{
    std::string name;
    const int file = ::open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (file < 0)
        return "?";
    char buffer[256];
    const ssize_t got = ::read(file, buffer, sizeof(buffer) - 1);
    ::close(file);
    for (ssize_t at = 0; at < got && buffer[at] != '\0'; ++at)
        name += (buffer[at] > ' ' && buffer[at] < 0x7f) ? buffer[at] : '?';
    return name.empty() ? "?" : name;
}

static bool gateClosed(int gate)
{
    char byte;
    const ssize_t got = ::recv(gate, &byte, 1, MSG_DONTWAIT);
    return got == 0 || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

static const char *const serverCandidates[] = {
    QTC_SERVER_PATH,
#ifdef QTC_PACKAGED_SERVER_PATH
    QTC_PACKAGED_SERVER_PATH,
#endif
};
static const int serverCandidateCount = int(sizeof(serverCandidates) / sizeof(*serverCandidates));

static const char *serverName(int candidate)
{
    return candidate >= 0 && candidate < serverCandidateCount ? serverCandidates[candidate]
                                                              : "lldb-server";
}

static int startedCandidate(int report)
{
    int started = -1;
    for (;;) {
        unsigned char candidate;
        const ssize_t got = ::read(report, &candidate, 1);
        if (got == 1)
            started = candidate;
        else if (got == 0 || errno != EINTR)
            return started;
    }
}

static bool startServer(int gate, std::string *started)
{
    static const char *folders[] = {QTC_SOCKET_FOLDERS};
    std::string socketFile;
    for (const char *folder : folders) {
        if (::access(folder, W_OK) == 0) {
            socketFile = std::string(folder) + "/qtcwait-server";
            break;
        }
    }
    if (socketFile.empty()) {
        note("server: no writable folder for the socket file\n");
        say(gate, "error no writable folder for the debug server's socket file\n");
        return false;
    }
    ::unlink(socketFile.c_str());
    const std::string listen = "*:" + std::to_string(QTC_SERVER_PORT);
    const char *const arguments[]
        = {"lldb-server",
           "platform",
           "--listen",
           listen.c_str(),
           "--socket-file",
           socketFile.c_str(),
           nullptr};
    char *const *const argv = const_cast<char *const *>(arguments);

    // The platform looks for its gdbserver as "lldb-server" beside itself unless told.
    static const char serverVariable[] = "LLDB_DEBUGSERVER_PATH=";
    std::vector<char *> inherited;
    for (char **entry = environ; entry && *entry; ++entry) {
        if (::strncmp(*entry, serverVariable, sizeof(serverVariable) - 1) != 0)
            inherited.push_back(*entry);
    }
    std::vector<std::string> settings;
    std::vector<std::vector<char *>> environments;
    for (const char *candidate : serverCandidates)
        settings.push_back(std::string(serverVariable) + candidate);
    for (std::string &setting : settings) {
        environments.push_back(inherited);
        environments.back().push_back(&setting[0]);
        environments.back().push_back(nullptr);
    }
    inherited.push_back(nullptr);

    int report[2] = {-1, -1};
    const pid_t child = ::pipe2(report, O_CLOEXEC) == 0 ? ::fork() : -1;
    if (child < 0) {
        const int failure = errno;
        ::close(report[0]);
        ::close(report[1]);
        note("server: no fork (errno %d)\n", failure);
        say(gate, "error cannot start the debug server (errno %d)\n", failure);
        return false;
    }
    if (child == 0) {
        ::close(report[0]);
        for (int candidate = 0; candidate <= serverCandidateCount; ++candidate) {
            const unsigned char word = static_cast<unsigned char>(candidate);
            while (::write(report[1], &word, 1) < 0 && errno == EINTR)
                continue;
            if (candidate < serverCandidateCount) {
                ::execve(serverCandidates[candidate], argv, environments[candidate].data());
            } else {
                environ = inherited.data();
                ::execvp("lldb-server", argv);
            }
        }
        ::_exit(127);
    }
    ::close(report[1]);
    const int candidate = startedCandidate(report[0]);
    ::close(report[0]);
    *started = serverName(candidate);
    const char *const server = started->c_str();

    for (const long long deadline = nowMs() + QTC_SERVER_TIMEOUT_MS; nowMs() < deadline;) {
        struct stat info;
        if (::stat(socketFile.c_str(), &info) == 0 && info.st_size > 0) {
            ::unlink(socketFile.c_str());
            note("server: %d (%s) listening on %d\n", int(child), server, QTC_SERVER_PORT);
            return true;
        }
        int status = 0;
        if (::waitpid(child, &status, WNOHANG) == child) {
            if (candidate == serverCandidateCount && WIFEXITED(status) && WEXITSTATUS(status) == 127) {
                note("server: none could be started\n");
                say(gate, "error no debug server could be started\n");
            } else {
                note("server: %s ended at once (status 0x%x)\n", server, status);
                say(gate, "error the debug server %s ended at once (status 0x%x)\n", server, status);
            }
            return false;
        }
        ::usleep(pollIntervalMs * 1000);
    }
    ::kill(child, SIGKILL);
    while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR)
        continue;
    note("server: not listening after %d ms\n", QTC_SERVER_TIMEOUT_MS);
    say(gate, "error the debug server did not start listening\n");
    return false;
}

__attribute__((constructor)) static void qtcWait()
{
    const std::string name = processName();
    const int gate = openGate();
    if (gate < 0) {
        note("verdict: ordinary launch\n");
        return;
    }
    say(gate, "hello pid %d uid %d name %s\n", int(::getpid()), int(::getuid()), name.c_str());
    const Answer answer = readAnswer(gate);
    if (answer == Answer::Go) {
        ::close(gate);
        note("verdict: told to go on\n");
        return;
    }
    std::string server;
    if (!startServer(gate, &server)) {
        ::close(gate);
        note("verdict: no server\n");
        return;
    }
    const bool closedEndsHold = answer == Answer::Hold;
    if (closedEndsHold)
        say(gate, "ready %s\n", server.c_str());

    note("verdict: waiting to be released\n");
    const long long deadline = nowMs() + QTC_WAIT_TIMEOUT_MS;
    while (qtc_waitForDebugger && nowMs() < deadline) {
        if (closedEndsHold && gateClosed(gate))
            break;
        ::usleep(pollIntervalMs * 1000);
    }
    if (!qtc_waitForDebugger) {
        say(gate, "released\n");
        note("verdict: released\n");
    } else if (nowMs() >= deadline) {
        say(gate, "error timed out\n");
        note("verdict: timed out\n");
    } else {
        note("verdict: the gate closed\n");
    }
    ::close(gate);
}
