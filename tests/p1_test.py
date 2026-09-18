#!/usr/bin/env python3
"""P1 regression tests: keep-alive, HEAD, Range, URL decode, logs, async DB."""

import os
import shutil
import subprocess
import sys
import tempfile
import time

from http_client import Client, free_port, one_request, wait_port

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(REPO, "webserver")

INDEX = (b"<h1>Hello from File!</h1>\n"
         b"<p>This is index.html</p>\n"
         b'<img src="/photo.png">\n')
BIG_SIZE = 1024 * 1024
BIG = bytes(range(256)) * (BIG_SIZE // 256)
HELLO = b"hello world\n"


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def request(port, path, method=b"GET", extra=b"", head_only=False, timeout=10):
    raw = method + b" " + path + b" HTTP/1.1\r\nHost: test\r\n" + extra + b"\r\n"
    return one_request(port, raw, timeout=timeout, head_only=head_only)


def expect(port, path, status, method=b"GET", extra=b"", head_only=False):
    resp = request(port, path, method=method, extra=extra, head_only=head_only)
    check(resp.status == status, "%s %s expected %d, got %d" %
          (method.decode(), path.decode("latin1"), status, resp.status))
    return resp


# ---------------------------------------------------------------- test cases

def t_keepalive(port):
    client = Client(port)
    try:
        for i in range(3):
            client.send(b"GET /index.html HTTP/1.1\r\nHost: test\r\n\r\n")
            resp = client.response()
            check(resp.status == 200, "keep-alive request %d status %d" %
                  (i, resp.status))
            check(resp.body == INDEX, "keep-alive request %d body mismatch" % i)
            check(resp.connection() == b"keep-alive",
                  "request %d missing keep-alive connection header" % i)
            check(resp.header_int(b"content-length") == len(INDEX),
                  "request %d Content-Length mismatch" % i)
    finally:
        client.close()


def t_pipeline(port):
    client = Client(port)
    try:
        client.send(b"GET /index.html HTTP/1.1\r\nHost: test\r\n\r\n" * 3)
        for i in range(3):
            resp = client.response()
            check(resp.status == 200, "pipeline response %d status %d" %
                  (i, resp.status))
            check(resp.body == INDEX, "pipeline response %d body mismatch" % i)
    finally:
        client.close()


def t_close_semantics(port):
    client = Client(port)
    try:
        client.send(b"GET / HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n")
        resp = client.response()
        check(resp.connection() == b"close", "Connection: close not honored")
        check(client.recv_eof(), "server did not close after Connection: close")
    finally:
        client.close()

    client = Client(port)
    try:
        client.send(b"GET / HTTP/1.0\r\n\r\n")
        resp = client.response()
        check(resp.connection() == b"close", "HTTP/1.0 should default to close")
        check(client.recv_eof(), "HTTP/1.0 connection not closed")
    finally:
        client.close()

    client = Client(port)
    try:
        client.send(b"GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\n")
        first = client.response()
        check(first.connection() == b"keep-alive",
              "HTTP/1.0 keep-alive not honored")
        client.send(b"GET /index.html HTTP/1.0\r\nConnection: keep-alive\r\n\r\n")
        second = client.response()
        check(second.status == 200 and second.body == INDEX,
              "HTTP/1.0 second request failed")
    finally:
        client.close()

    resp = request(port, b"/",
                   extra=b"Connection: keep-alive\r\nConnection: close\r\n")
    check(resp.connection() == b"close", "close should win over keep-alive")


def t_head(port):
    client = Client(port)
    try:
        client.send(b"HEAD /index.html HTTP/1.1\r\nHost: test\r\n\r\n")
        resp = client.response(head_only=True)
        check(resp.status == 200, "HEAD status %d" % resp.status)
        check(resp.header_int(b"content-length") == len(INDEX),
              "HEAD Content-Length mismatch")
        check(resp.body == b"", "HEAD must not send a body")

        # The connection must still be usable after a HEAD response.
        client.send(b"GET /index.html HTTP/1.1\r\nHost: test\r\n\r\n")
        after = client.response()
        check(after.status == 200 and after.body == INDEX,
              "connection unusable after HEAD")
    finally:
        client.close()

    resp = request(port, b"/nope", method=b"HEAD", head_only=True)
    check(resp.status == 404, "HEAD 404 status %d" % resp.status)
    check(resp.header_int(b"content-length") == 23,
          "HEAD 404 Content-Length mismatch")
    check(resp.body == b"", "HEAD 404 sent a body")


def t_range(port):
    resp = expect(port, b"/big.bin", 206, extra=b"Range: bytes=0-9\r\n")
    check(resp.body == BIG[:10], "Range 0-9 body mismatch")
    check(resp.header_int(b"content-length") == 10, "Range 0-9 length")
    check(resp.header(b"content-range") ==
          b"bytes 0-9/%d" % BIG_SIZE, "Range 0-9 Content-Range")
    check(resp.header(b"accept-ranges") == b"bytes", "missing Accept-Ranges")

    resp = expect(port, b"/big.bin", 206, extra=b"Range: bytes=100-199\r\n")
    check(resp.body == BIG[100:200], "Range 100-199 body mismatch")
    check(resp.header_int(b"content-length") == 100, "Range 100-199 length")

    resp = expect(port, b"/big.bin", 206, extra=b"Range: bytes=-16\r\n")
    check(resp.body == BIG[-16:], "suffix Range body mismatch")
    check(resp.header_int(b"content-length") == 16, "suffix Range length")

    resp = expect(port, b"/big.bin", 206, extra=b"Range: bytes=0-\r\n")
    check(resp.body == BIG, "open-ended Range body mismatch")
    check(resp.header_int(b"content-length") == BIG_SIZE, "open-ended length")

    resp = expect(port, b"/big.bin", 200)
    check(resp.body == BIG, "full file body mismatch")
    check(resp.header(b"accept-ranges") == b"bytes", "200 missing Accept-Ranges")

    resp = expect(port, b"/big.bin", 416,
                  extra=b"Range: bytes=99999999-\r\n")
    check(resp.header(b"content-range") == b"bytes */%d" % BIG_SIZE,
          "416 Content-Range mismatch")

    expect(port, b"/big.bin", 416, extra=b"Range: bytes=0-1,3-4\r\n")
    expect(port, b"/big.bin", 416, extra=b"Range: bytes=-0\r\n")
    expect(port, b"/big.bin", 416, extra=b"Range: bytes=abc\r\n")

    resp = request(port, b"/big.bin", method=b"HEAD",
                   extra=b"Range: bytes=0-9\r\n", head_only=True)
    check(resp.status == 206, "HEAD Range status %d" % resp.status)
    check(resp.header_int(b"content-length") == 10, "HEAD Range length")
    check(resp.body == b"", "HEAD Range sent a body")


def t_url_decode(port):
    resp = expect(port, b"/hello%20world.txt", 200)
    check(resp.body == HELLO, "percent-decoded file body mismatch")

    for path in (b"/%2e%2e/%2e%2e/etc/passwd",
                 b"/..%2f..%2fetc/passwd",
                 b"/sub%2F..%2Findex.html"):
        resp = request(port, path)
        check(resp.status == 403, "%r expected 403, got %d" %
              (path, resp.status))
        check(b"root:x:0:0" not in resp.body, "%r leaked /etc/passwd" % path)

    for path in (b"//etc/passwd", b"/etc/passwd", b"/%2Fetc%2Fpasswd"):
        resp = request(port, path)
        check(resp.status == 404, "%r expected 404, got %d" %
              (path, resp.status))
        check(b"root:x:0:0" not in resp.body, "%r leaked /etc/passwd" % path)

    resp = request(port, b"/escape-link")
    check(resp.status == 403, "symlink escape expected 403, got %d" %
          resp.status)
    check(b"root:x:0:0" not in resp.body, "symlink escape leaked /etc/passwd")

    expect(port, b"/%zz", 400)
    expect(port, b"/%00", 400)


def t_bad_requests(port):
    resp = request(port, b"/",
                   extra=b"Content-Length: 5\r\n")
    check(resp.status == 400, "GET with body expected 400, got %d" %
          resp.status)
    check(resp.connection() == b"close", "body rejection should close")

    resp = request(port, b"/", extra=b"Transfer-Encoding: chunked\r\n")
    check(resp.status == 400, "Transfer-Encoding expected 400")
    check(resp.connection() == b"close", "Transfer-Encoding should close")

    resp = request(port, b"/", extra=b"Bad-Header\r\n")
    check(resp.status == 400, "malformed header expected 400")

    resp = request(port, b"/", extra=b"Content-Length: abc\r\n")
    check(resp.status == 400, "invalid Content-Length expected 400")


def t_log(port, tmp):
    for _ in range(120):
        resp = request(port, b"/index.html")
        check(resp.status == 200, "log loop request failed")

    log_path = os.path.join(tmp, "access.log")
    rotated = os.path.join(tmp, "access.log.1")
    check(os.path.exists(log_path), "access.log missing")
    check(os.path.exists(rotated), "access.log.1 missing (no rotation)")

    data = b""
    for path in (rotated, log_path):
        try:
            with open(path, "rb") as f:
                data += f.read()
        except OSError:
            pass
    check(b"127.0.0.1" in data, "log does not contain real client IP")
    check(b"GET /index.html" in data, "log does not contain request line")


def t_max_keepalive(port):
    client = Client(port)
    try:
        for i in range(99):
            client.send(b"GET /index.html HTTP/1.1\r\nHost: test\r\n\r\n")
            resp = client.response()
            check(resp.status == 200, "keep-alive #%d status %d" %
                  (i + 1, resp.status))
            check(resp.connection() == b"keep-alive",
                  "keep-alive #%d should stay open" % (i + 1))

        # 第 100 个响应必须带 Connection: close，随后关闭。
        client.send(b"GET /index.html HTTP/1.1\r\nHost: test\r\n\r\n")
        resp = client.response()
        check(resp.status == 200, "100th request status %d" % resp.status)
        check(resp.connection() == b"close",
              "100th response should close the connection")
        check(client.recv_eof(), "server did not close after max keep-alive")
    finally:
        client.close()


def t_idle_keepalive(port):
    client = Client(port)
    try:
        client.send(b"GET / HTTP/1.1\r\nHost: test\r\n\r\n")
        resp = client.response()
        check(resp.status == 200, "idle keep-alive first request failed")
        time.sleep(6.2)  # CONN_IDLE_TIMEOUT=5
        check(client.recv_eof(), "idle keep-alive connection was not closed")
    finally:
        client.close()

    expect(port, b"/", 200)


def t_users(port):
    resp = request(port, b"/users")
    check(resp.status in (200, 503), "/users unexpected status %d" % resp.status)
    if resp.status == 503:
        check(b"error" in resp.body, "/users 503 body missing error")
        check(resp.header_int(b"content-length") == len(resp.body),
              "/users 503 Content-Length mismatch")
    else:
        check(resp.body.startswith(b"["), "/users 200 body is not JSON")

    resp = request(port, b"/users?limit=1")
    check(resp.status in (200, 503),
          "/users?limit=1 unexpected status %d" % resp.status)

    resp = request(port, b"/users", method=b"HEAD", head_only=True)
    check(resp.status in (200, 503), "/users HEAD unexpected status")
    check(resp.body == b"", "/users HEAD sent a body")


# ---------------------------------------------------------------- runner

def main():
    if not os.path.exists(BIN):
        print("missing %s; run make first" % BIN)
        return 1

    tmp = tempfile.mkdtemp(prefix="ws-p1-")
    docroot = os.path.join(tmp, "www")
    os.makedirs(docroot)
    os.makedirs(os.path.join(docroot, "sub"))

    with open(os.path.join(docroot, "index.html"), "wb") as f:
        f.write(INDEX)
    with open(os.path.join(docroot, "big.bin"), "wb") as f:
        f.write(BIG)
    with open(os.path.join(docroot, "hello world.txt"), "wb") as f:
        f.write(HELLO)
    os.symlink("/etc/passwd", os.path.join(docroot, "escape-link"))

    port = free_port()
    env = os.environ.copy()
    env["PORT"] = str(port)
    env["WEBSERVER_ROOT"] = docroot
    env["CONN_IDLE_TIMEOUT"] = "5"
    env["LOG_MAX_BYTES"] = "2048"
    env["LOG_PATH"] = "access.log"

    proc = None
    log = b""
    ok = True
    try:
        started = time.time()
        proc = subprocess.Popen([BIN], cwd=tmp, env=env,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        wait_port(port, proc)
        startup = time.time() - started
        check(startup < 2.0, "startup blocked by MySQL: %.2fs" % startup)
        print("server pid=%d port=%d startup=%.3fs" %
              (proc.pid, port, startup))

        cases = [
            ("keepalive", lambda: t_keepalive(port)),
            ("pipeline", lambda: t_pipeline(port)),
            ("close-semantics", lambda: t_close_semantics(port)),
            ("head", lambda: t_head(port)),
            ("range", lambda: t_range(port)),
            ("url-decode", lambda: t_url_decode(port)),
            ("bad-requests", lambda: t_bad_requests(port)),
            ("log-rotation", lambda: t_log(port, tmp)),
            ("max-keepalive", lambda: t_max_keepalive(port)),
            ("idle-keepalive", lambda: t_idle_keepalive(port)),
            ("users", lambda: t_users(port)),
        ]
        for name, fn in cases:
            fn()
            check(proc.poll() is None, "server died after %s" % name)
            print("PASS %s" % name)
    except Exception as exc:  # noqa: BLE001 - print server log below
        print("FAIL: %s" % exc)
        ok = False
    finally:
        if proc is not None:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
            try:
                log = proc.stdout.read() if proc.stdout else b""
            except Exception:  # noqa: BLE001
                log = b""
        shutil.rmtree(tmp, ignore_errors=True)

    if proc is not None and proc.returncode != 0:
        print("server exited with code %s" % proc.returncode)
        ok = False

    if not ok:
        print("---- server log ----")
        sys.stdout.write(log.decode("utf-8", "replace"))
        print("--------------------")

    if ok:
        print("ALL P1 TESTS PASSED")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
