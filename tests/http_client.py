#!/usr/bin/env python3
"""Minimal HTTP/1.1 test client for the webserver test suites."""

import socket
import time


class Response:
    def __init__(self, head, body):
        self.head = head
        self.body = body
        line = head.split(b"\r\n", 1)[0]
        parts = line.split(b" ")
        if len(parts) < 2:
            raise AssertionError("bad status line: %r" % line)
        self.status = int(parts[1])

        self.headers = {}
        for raw_line in head.split(b"\r\n")[1:]:
            if b":" not in raw_line:
                continue
            name, value = raw_line.split(b":", 1)
            self.headers[name.strip().lower()] = value.strip()

    def header(self, name, default=None):
        return self.headers.get(name.lower(), default)

    def header_int(self, name, default=None):
        value = self.header(name)
        if value is None:
            return default
        return int(value)

    def connection(self):
        return (self.header(b"connection", b"") or b"").lower()


class Client:
    def __init__(self, port, timeout=10.0):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.buf = b""
        self.timeout = timeout

    def send(self, data):
        self.sock.sendall(data)

    def response(self, head_only=False):
        self.sock.settimeout(self.timeout)
        while b"\r\n\r\n" not in self.buf:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise EOFError("connection closed before headers: %r" % self.buf[:120])
            self.buf += chunk

        head, _, rest = self.buf.partition(b"\r\n\r\n")
        resp = Response(head, b"")
        content_length = resp.header_int(b"content-length")
        if content_length is None:
            raise AssertionError("response missing Content-Length: %r" % head[:200])

        if head_only:
            self.buf = rest
            return resp

        while len(rest) < content_length:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise EOFError("connection closed before body (%d/%d)" %
                               (len(rest), content_length))
            rest += chunk

        resp.body = rest[:content_length]
        self.buf = rest[content_length:]
        return resp

    def recv_eof(self, timeout=3.0):
        self.sock.settimeout(timeout)
        try:
            return self.sock.recv(1024) == b""
        except (ConnectionResetError, BrokenPipeError):
            return True
        except socket.timeout:
            return False

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()


def one_request(port, raw, timeout=10.0, delay=0.0, head_only=False):
    client = Client(port, timeout=timeout)
    try:
        client.send(raw)
        if delay:
            time.sleep(delay)
        return client.response(head_only=head_only)
    finally:
        client.close()


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def wait_port(port, proc, timeout=5.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            raise RuntimeError("server exited during startup (code %s)" % proc.returncode)
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(0.2)
        try:
            s.connect(("127.0.0.1", port))
            s.close()
            return
        except OSError:
            s.close()
            time.sleep(0.05)
    raise RuntimeError("server did not listen on port %d" % port)
