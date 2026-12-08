# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Checks how arkrelease.py lets an application go that its ArkTS debugger holds.

A fake ArkTS debugger listens on a local port, as the one forwarded from the
device does, and records what arrives. Every check ends on something the other
side does, so nothing waits for time to pass.

    python tst_arkrelease.py
"""

import json
import os
import socket
import struct
import sys
import threading

DEBUGGER_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            '..', '..', '..', 'share', 'qtcreator', 'debugger')
sys.path.insert(0, os.path.normpath(DEBUGGER_DIR))

import arkrelease

failures = []


def expect(what, actual, expected):
    if actual == expected:
        print('  PASS  %s: %r' % (what, actual))
    else:
        failures.append('%s: %r, expected %r' % (what, actual, expected))
        print('  FAIL  %s: %r, expected %r' % (what, actual, expected))


def methods(messages):
    return [message.get('method') for message in messages]


class Peer:
    """The fake debugger's side of one connection."""

    def __init__(self, connection):
        self.connection = connection
        self.connection.settimeout(10)
        self.buffer = b''
        self.received = []

    def read(self, count):
        while len(self.buffer) < count:
            data = self.connection.recv(65536)
            if not data:
                raise EOFError()
            self.buffer += data
        data, self.buffer = self.buffer[:count], self.buffer[count:]
        return data

    def handshake(self, status='101 Switching Protocols'):
        while b'\r\n\r\n' not in self.buffer:
            data = self.connection.recv(65536)
            if not data:
                raise EOFError()
            self.buffer += data
        self.buffer = self.buffer.split(b'\r\n\r\n', 1)[1]
        self.connection.sendall(('HTTP/1.1 %s\r\nUpgrade: websocket\r\n'
                                 'Connection: Upgrade\r\n\r\n' % status).encode())

    def receiveFrame(self):
        first, second = self.read(2)
        length = second & 0x7f
        if length == 126:
            length = struct.unpack('>H', self.read(2))[0]
        elif length == 127:
            length = struct.unpack('>Q', self.read(8))[0]
        mask = self.read(4)
        data = bytes(byte ^ mask[i % 4] for i, byte in enumerate(self.read(length)))
        return first & 0x0f, data

    def receive(self):
        opcode, data = self.receiveFrame()
        message = json.loads(data.decode())
        self.received.append(message)
        return message

    def sendFrame(self, opcode, data, final=True):
        first = (0x80 if final else 0) | opcode
        if len(data) < 126:
            header = bytes([first, len(data)])
        else:
            header = bytes([first, 126]) + struct.pack('>H', len(data))
        self.connection.sendall(header + data)

    def send(self, message):
        self.sendFrame(0x1, json.dumps(message).encode())

    def reply(self, message):
        self.send({'id': message['id'], 'result': {}})

    def receiveUntilClosed(self):
        try:
            while True:
                self.receive()
        except (EOFError, ConnectionError):
            pass


class FakeArkDebugger:
    """Runs the given conversation on the first connection in a thread."""

    def __init__(self, conversation):
        self.server = socket.socket()
        self.server.bind(('127.0.0.1', 0))
        self.server.listen(1)
        self.port = self.server.getsockname()[1]
        self.peer = None
        self.error = None
        self.thread = threading.Thread(target=self.serve, args=(conversation,), daemon=True)
        self.thread.start()

    def serve(self, conversation):
        connection, _ = self.server.accept()
        try:
            self.peer = Peer(connection)
            conversation(self.peer)
        except Exception as error:
            self.error = error
        finally:
            connection.close()
            self.server.close()

    def finish(self):
        self.thread.join(10)
        return self.peer.received if self.peer else []


class States:
    """The state of the process, the same each time, and how often it was asked."""

    def __init__(self, state, enough=0):
        self.state = state
        self.asked = 0
        self.enough = enough
        self.askedEnough = threading.Event()

    def __call__(self):
        self.asked += 1
        if self.asked >= self.enough:
            self.askedEnough.set()
        return self.state


def releaseAgainst(conversation, state=States('running'), budget=10, poll=0.5):
    debugger = FakeArkDebugger(conversation)
    try:
        outcome = arkrelease.release(debugger.port, state, budget=budget, poll=poll)
    except Exception as error:
        outcome = '%s: %s' % (type(error).__name__, error)
    return outcome, debugger.finish(), debugger.error


def startConversation(peer):
    peer.handshake()
    for _ in range(3):
        peer.reply(peer.receive())


def pauseAndResume(peer):
    peer.send({'method': 'Debugger.paused', 'params': {}})
    peer.reply(peer.receive())
    peer.receiveUntilClosed()


def letGo(peer):
    startConversation(peer)
    # Big enough for the extended length field.
    peer.send({'method': 'Debugger.scriptParsed', 'params': {'url': 'x' * 300}})
    pauseAndResume(peer)


def neverPause(peer):
    startConversation(peer)
    peer.connection.shutdown(socket.SHUT_WR)
    peer.receiveUntilClosed()


def neverAnswer(peer):
    startConversation(peer)
    peer.receiveUntilClosed()


def closeOnResume(peer):
    startConversation(peer)
    peer.send({'method': 'Debugger.paused', 'params': {}})
    peer.receive()


def refuse(peer):
    peer.handshake('404 Not Found')


def hangUp(peer):
    pass


def closeEarly(peer):
    peer.handshake()
    peer.reply(peer.receive())


def pauseOnceAsked(states):
    def conversation(peer):
        startConversation(peer)
        states.askedEnough.wait(10)
        pauseAndResume(peer)
    return conversation


pongs = []


def ping(peer):
    startConversation(peer)
    peer.sendFrame(0x9, b'are you there')
    pongs.append(peer.receiveFrame())
    pauseAndResume(peer)


def pauseInFragments(peer):
    startConversation(peer)
    paused = json.dumps({'method': 'Debugger.paused', 'params': {}}).encode()
    peer.sendFrame(0x1, paused[:10], final=False)
    peer.sendFrame(0x0, paused[10:])
    peer.reply(peer.receive())
    peer.receiveUntilClosed()


def sendWhatIsNoMessage(peer):
    startConversation(peer)
    peer.send([1, 2])
    peer.send('paused')
    peer.sendFrame(0x1, b'{"method": ')
    pauseAndResume(peer)


print('--- the conversation resumes only a paused runtime ---')
conversation = arkrelease.Conversation()
opening = conversation.opening()
expect('it opens with the runtime, the debugger and the run', methods(opening),
       ['Runtime.enable', 'Debugger.enable', 'Runtime.runIfWaitingForDebugger'])
expect('the replies ask for nothing',
       [conversation.answer({'id': message['id'], 'result': {}}) for message in opening],
       [[], [], []])
expect('nor does a parsed script',
       conversation.answer({'method': 'Debugger.scriptParsed', 'params': {}}), [])
resume = conversation.answer({'method': 'Debugger.paused', 'params': {}})
expect('the pause is answered with a resume', methods(resume), ['Debugger.resume'])
expect('a second pause gets no second resume',
       conversation.answer({'method': 'Debugger.paused', 'params': {}}), [])
expect('it is not done before the resume is answered', conversation.finished, False)
conversation.answer({'id': resume[0]['id'], 'result': {}})
expect('the answered resume finishes it', conversation.finished, True)
expect('what is not an object asks for nothing',
       [arkrelease.Conversation().answer(message) for message in ([1], 'x', None)],
       [[], [], []])

print('')
print('--- a held application is let go ---')
outcome, received, error = releaseAgainst(letGo)
expect('released', outcome, True)
expect('in this order', methods(received),
       ['Runtime.enable', 'Debugger.enable', 'Runtime.runIfWaitingForDebugger',
        'Debugger.resume'])
expect('the fake saw nothing wrong', error, None)

print('')
print('--- no resume before the pause ---')
outcome, received, error = releaseAgainst(neverPause)
expect('a close before the pause fails',
       outcome, 'ReleaseError: The ArkTS debugger closed the connection.')
expect('and nothing was resumed', 'Debugger.resume' in methods(received), False)

print('')
print('--- a close after the resume lets it go as well ---')
outcome, received, error = releaseAgainst(closeOnResume)
expect('released', outcome, True)

print('')
print('--- what the debugger sends besides messages ---')
outcome, received, error = releaseAgainst(ping)
expect('a ping gets its payload back', pongs, [(0xa, b'are you there')])
expect('and the application is let go', outcome, True)
outcome, received, error = releaseAgainst(pauseInFragments)
expect('a pause in two frames is resumed', methods(received)[-1:], ['Debugger.resume'])
expect('released after the fragmented pause', outcome, True)
outcome, received, error = releaseAgainst(sendWhatIsNoMessage)
expect('what is no message is passed over', outcome, True)

print('')
print('--- only time the process runs counts ---')
# A budget of two polls, and a stopped process is asked ten times as often.
states = States('stopped', enough=20)
outcome, received, error = releaseAgainst(pauseOnceAsked(states), states, budget=0.02,
                                          poll=0.01)
expect('a stopped process is waited for beyond the budget', outcome, True)
outcome, received, error = releaseAgainst(neverAnswer, States('running'), budget=0.02,
                                          poll=0.01)
expect('a running one that gets no answer fails, but is not refused', outcome,
       'ReleaseError: The ArkTS debugger did not answer.')
outcome, received, error = releaseAgainst(neverAnswer, States('gone'), budget=0.02,
                                          poll=0.01)
expect('a process that is gone is not released', outcome, False)

print('')
print('--- refused ---')
outcome, received, error = releaseAgainst(refuse)
expect('a refused handshake fails', outcome,
       'RefusedError: The ArkTS debugger refused the connection: HTTP/1.1 404 Not Found')
outcome, received, error = releaseAgainst(hangUp)
expect('a connection closed at once fails', outcome,
       'RefusedError: The ArkTS debugger refused the connection: no answer')

print('')
print('--- closed early ---')
outcome, received, error = releaseAgainst(closeEarly)
expect('a close after the handshake fails', outcome,
       'ReleaseError: The ArkTS debugger closed the connection.')

print('')
print('--- what Windows reports as aborted counts as a close ---')
receiveSome = arkrelease._Connection.receiveSome


def abortInsteadOfClose(connection):
    try:
        receiveSome(connection)
    except ConnectionResetError:
        raise ConnectionAbortedError()


arkrelease._Connection.receiveSome = abortInsteadOfClose
try:
    outcome, received, error = releaseAgainst(hangUp)
    expect('an aborted handshake fails as refused', outcome,
           'RefusedError: The ArkTS debugger refused the connection: no answer')
    outcome, received, error = releaseAgainst(closeEarly)
    expect('an abort after the handshake fails', outcome,
           'ReleaseError: The ArkTS debugger closed the connection.')
    outcome, received, error = releaseAgainst(closeOnResume)
    expect('an abort after the resume lets it go', outcome, True)
finally:
    arkrelease._Connection.receiveSome = receiveSome

print('')
if failures:
    print('FAILED (%d):' % len(failures))
    for failure in failures:
        print('  %s' % failure)
    sys.exit(1)
print('PASSED')
