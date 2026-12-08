# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

# An application that HarmonyOS starts for debugging ("aa start -D") waits for a debugger
# of its ArkTS before any of its code runs, the native code included. That debugger speaks
# the Chrome DevTools protocol over a WebSocket, and this is just enough of it to let the
# application go. Only the standard library is used: it runs inside LLDB's Python.

import base64
import json
import os
import struct


class ReleaseError(Exception):
    pass


# The application stays held after this one, while any other failure ends the connection,
# which lets it go.
class RefusedError(ReleaseError):
    pass


class _Gone(Exception):
    pass


# What to send in answer to what arrives. Told to run, the runtime stops at the first line
# of ArkTS it runs, and a resume is only taken once it has.
class Conversation:
    def __init__(self):
        self.lastId = 0
        self.resumeId = None
        self.finished = False

    def request(self, method):
        self.lastId += 1
        return {'id': self.lastId, 'method': method, 'params': {}}

    def opening(self):
        return [self.request('Runtime.enable'), self.request('Debugger.enable'),
                self.request('Runtime.runIfWaitingForDebugger')]

    def answer(self, message):
        if not isinstance(message, dict):
            return []
        if self.resumeId is None and message.get('method') == 'Debugger.paused':
            resume = self.request('Debugger.resume')
            self.resumeId = resume['id']
            return [resume]
        if self.resumeId is not None and message.get('id') == self.resumeId:
            self.finished = True
        return []


class _Connection:
    # state() says 'running', 'stopped' or 'gone'. The runtime answers only while the
    # process runs, so only that time counts against the budget.
    def __init__(self, port, state, budget, poll, host):
        # Loaded with every LLDB session, and only HarmonyOS needs it.
        import socket
        self.timeout = socket.timeout
        self.state = state
        self.budget = budget
        self.poll = poll
        self.waited = 0.0
        self.buffer = b''
        self.socket = socket.create_connection((host, port), timeout=10)
        self.socket.settimeout(poll)

    def close(self):
        self.socket.close()

    def receiveSome(self):
        while True:
            try:
                data = self.socket.recv(65536)
            except self.timeout:
                state = self.state()
                if state == 'gone':
                    raise _Gone()
                if state == 'running':
                    self.waited += self.poll
                    if self.waited >= self.budget:
                        raise ReleaseError('The ArkTS debugger did not answer.')
                continue
            if not data:
                raise ConnectionResetError()
            self.buffer += data
            return

    def read(self, count):
        while len(self.buffer) < count:
            self.receiveSome()
        data, self.buffer = self.buffer[:count], self.buffer[count:]
        return data

    def readUntil(self, end):
        while end not in self.buffer:
            self.receiveSome()
        at = self.buffer.index(end) + len(end)
        data, self.buffer = self.buffer[:at], self.buffer[at:]
        return data

    def handshake(self, host, port):
        key = base64.b64encode(os.urandom(16)).decode()
        request = ('GET / HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\n'
                   'Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n'
                   'Sec-WebSocket-Version: 13\r\n\r\n' % (host, port, key))
        # hdc takes the connection and closes it when nothing on the device answers.
        try:
            self.socket.sendall(request.encode())
            response = self.readUntil(b'\r\n\r\n')
        except ConnectionError:
            response = b''
        status = response.split(b'\r\n', 1)[0].decode(errors='replace')
        if status.split(' ')[1:2] != ['101']:
            raise RefusedError('The ArkTS debugger refused the connection: %s'
                               % (status or 'no answer'))

    def sendFrame(self, opcode, payload):
        # A client masks what it sends.
        mask = os.urandom(4)
        header = bytes([0x80 | opcode])
        if len(payload) < 126:
            header += bytes([0x80 | len(payload)])
        elif len(payload) < 0x10000:
            header += bytes([0x80 | 126]) + struct.pack('>H', len(payload))
        else:
            header += bytes([0x80 | 127]) + struct.pack('>Q', len(payload))
        masked = bytes(byte ^ mask[i % 4] for i, byte in enumerate(payload))
        self.socket.sendall(header + mask + masked)

    def send(self, message):
        self.sendFrame(0x1, json.dumps(message).encode())

    def receive(self):
        payload = b''
        while True:
            first, second = self.read(2)
            length = second & 0x7f
            if length == 126:
                length = struct.unpack('>H', self.read(2))[0]
            elif length == 127:
                length = struct.unpack('>Q', self.read(8))[0]
            mask = self.read(4) if second & 0x80 else None
            data = self.read(length)
            if mask:
                data = bytes(byte ^ mask[i % 4] for i, byte in enumerate(data))
            opcode = first & 0x0f
            if opcode == 0x8:
                raise ConnectionResetError()
            if opcode == 0x9:
                self.sendFrame(0xa, data)
                continue
            if opcode in (0x0, 0x1, 0x2):
                payload += data
                if first & 0x80:
                    try:
                        return json.loads(payload.decode(errors='replace'))
                    except ValueError:
                        return None


def release(port, state, budget=30.0, poll=0.5, host='127.0.0.1'):
    """Lets the application behind the forwarded port go. Returns True once it runs, False
    when it went away first; raises RefusedError when the ArkTS debugger does not take the
    connection, and ReleaseError for any other failure."""
    conversation = Conversation()
    try:
        connection = _Connection(port, state, budget, poll, host)
    except OSError as error:
        raise RefusedError('Cannot connect to the ArkTS debugger: %s' % error)
    try:
        connection.handshake(host, port)
        for message in conversation.opening():
            connection.send(message)
        while not conversation.finished:
            for message in conversation.answer(connection.receive()):
                connection.send(message)
        return True
    except _Gone:
        return False
    except ConnectionError:
        # Closing the connection lets the application go as well.
        if conversation.resumeId is not None:
            return True
        raise ReleaseError('The ArkTS debugger closed the connection.')
    except (OSError, ValueError) as error:
        raise ReleaseError(str(error))
    finally:
        connection.close()
