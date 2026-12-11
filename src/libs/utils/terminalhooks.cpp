// Copyright (C) 2022 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#include "terminalhooks.h"

#include "externalterminalprocessimpl.h"
#include "filepath.h"
#include "qtcprocess.h"
#include "synchronizedvalue.h"
#include "utilstr.h"

namespace Utils::Terminal {

Result<FilePath> defaultShellForDevice(const FilePath &deviceRoot)
{
    if (deviceRoot.osType() == OsTypeWindows)
        return deviceRoot.findCmdExe();

    const Result<Environment> env = deviceRoot.deviceEnvironmentWithError();
    if (!env)
        return ResultError(env.error());

    FilePath shell = FilePath::fromUserInput(env->value_or("SHELL", "/bin/sh"));

    if (!shell.isAbsolutePath())
        shell = env->searchInPath(shell.nativePath());

    if (shell.isEmpty())
        return ResultError(Tr::tr("Could not find any shell."));

    return deviceRoot.withNewMappedPath(shell);
}

class HooksPrivate
{
public:
    HooksPrivate()
    {
        auto openTerminal = [](const OpenTerminalParameters &parameters) {
            parameters.workingDirectory.value_or(FilePath{})
                    .openTerminal(parameters.environment.value_or(Environment{}));
        };
        auto createProcessInterface = [] { return new ExternalTerminalProcessImpl; };

        addCallbackSet("External", {openTerminal, createProcessInterface});
    }

    void addCallbackSet(const QString &name, const Hooks::CallbackSet &callbackSet)
    {
        m_callbackSets.writeLocked()->push_back(qMakePair(name, callbackSet));
    }

    void removeCallbackSet(const QString &name)
    {
        if (name == "External")
            return;

        m_callbackSets.writeLocked()->removeIf(
            [name](const auto &pair) { return pair.first == name; });
    }

    Hooks::CreateTerminalProcessInterface createTerminalProcessInterface() const
    {
        return m_callbackSets.readLocked()->back().second.createTerminalProcessInterface;
    }

    Hooks::OpenTerminal openTerminal() const
    {
        return m_callbackSets.readLocked()->back().second.openTerminal;
    }

    Hooks::SendInput sendInput() const
    {
        return m_callbackSets.readLocked()->back().second.sendInput;
    }

private:
    SynchronizedValue<QList<QPair<QString, Hooks::CallbackSet>>> m_callbackSets;
};

Hooks &Hooks::instance()
{
    static Hooks manager;
    return manager;
}

Hooks::Hooks()
    : d(new HooksPrivate())
{}

Hooks::~Hooks() = default;

void Hooks::openTerminal(const OpenTerminalParameters &parameters) const
{
    d->openTerminal()(parameters);
}

ProcessInterface *Hooks::createTerminalProcessInterface() const
{
    return d->createTerminalProcessInterface()();
}

/*!
    Returns whether the current terminal implementation can write input into a
    terminal it opened.
*/
bool Hooks::canSendInput() const
{
    return bool(d->sendInput());
}

/*!
    Writes \a input into the running terminal that was opened with the
    identifier \a identifier, as if it had been typed there.

    Returns \c false if there is no such terminal, or if the current terminal
    implementation cannot write input.
*/
bool Hooks::sendInput(Id identifier, const QString &input) const
{
    const SendInput send = d->sendInput();
    return send && send(identifier, input);
}

void Hooks::addCallbackSet(const QString &name, const CallbackSet &callbackSet)
{
    d->addCallbackSet(name, callbackSet);
}

void Hooks::removeCallbackSet(const QString &name)
{
    d->removeCallbackSet(name);
}

} // namespace Utils::Terminal
