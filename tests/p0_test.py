#!/usr/bin/env python3
"""P0 regression tests for the epoll webserver.

Runs the real binary against a temporary docroot. MySQL is optional: when it is
unavailable, /users must return 503 instead of preventing startup.
"""

import hashlib
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

from http_client import Client, one_request

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(REPO, "webserver")

INDEX = (b"<h1>Hello from File!</h1>\n"
         b"<p>This is index.html</p>\n"
         b'<img src="/photo.png">\n')
BIG_SIZE = 8 * 1024 * 1024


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


def request(port, raw, timeout=5.0, delay_read=0.0, head_only=False):
    resp = one_request(port, raw, timeout=timeout,
                       delay=delay_read, head_only=head_only)
    return resp.head + b"\r\n\r\n" + resp.body


def split_response(data):
    head, sep, body = data.partition(b"\r\n\r\n")
    if not sep:
        raise AssertionError("response has no header terminator: %r" % data[:200])
    return head, body


def status_of(head):
    line = head.split(b"\r\n", 1)[0]
    parts = line.split(b" ")
    if len(parts) < 2:
        raise AssertionError("bad status line: %r" % line)
    return int(parts[1])


def header_value(head, name):
    wanted = name.lower() + b":"
    for line in head.split(b"\r\n"):
        if line.lower().startswith(wanted):
            return int(line.split(b":", 1)[1].strip())
    return None


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def get(port, path, method=b"GET", extra=b""):
    raw = method + b" " + path + b" HTTP/1.1\r\nHost: test\r\n" + extra + b"\r\n"
    return request(port, raw, head_only=(method == b"HEAD"))


# ---------------------------------------------------------------- test cases

def t_basic(port):
    data = get(port, b"/")
    head, body = split_response(data)
    check(status_of(head) == 200, "GET / status %s" % status_of(head))
    check(body == INDEX, "GET / body mismatch: %r" % body[:80])

    data = get(port, b"/index.html")
    head, body = split_response(data)
    check(status_of(head) == 200, "GET /index.html status")
    check(body == INDEX, "GET /index.html body mismatch")
    check(header_value(head, b"content-length") == len(INDEX),
          "Content-Length mismatch for index.html")


def t_traversal(port, docroot):
    for path in (b"//etc/passwd", b"/etc/passwd"):
        head, body = split_response(get(port, path))
        check(status_of(head) in (403, 404),
              "%r should be rejected, got %d" % (path, status_of(head)))
        check(b"root:x:0:0" not in body, "%r leaked /etc/passwd" % path)

    head, body = split_response(get(port, b"/../../../../etc/passwd"))
    check(status_of(head) == 403, "dotdot traversal should be 403, got %d" %
          status_of(head))
    check(b"root:x:0:0" not in body, "dotdot traversal leaked /etc/passwd")

    link = os.path.join(docroot, "escape-link")
    if not os.path.exists(link):
        os.symlink("/etc/passwd", link)
    head, body = split_response(get(port, b"/escape-link"))
    check(status_of(head) == 403, "symlink escape should be 403, got %d" %
          status_of(head))
    check(b"root:x:0:0" not in body, "symlink escape leaked /etc/passwd")


def t_query(port):
    head, body = split_response(get(port, b"/index.html?x=1"))
    check(status_of(head) == 200, "query string should not break static lookup")
    check(body == INDEX, "query string body mismatch")


def t_404(port):
    head, body = split_response(get(port, b"/definitely-not-here"))
    check(status_of(head) == 404, "expected 404, got %d" % status_of(head))
    check(header_value(head, b"content-length") == len(body),
          "Content-Length != actual body length for 404")
    check(body.endswith(b"</h1>\n"), "404 body truncated: %r" % body)


def t_method(port):
    for method in (b"POST", b"PUT", b"DELETE"):
        data = get(port, b"/", method=method)
        head, body = split_response(data)
        check(status_of(head) == 405,
              "%s should be 405, got %d" % (method, status_of(head)))
        check(b"Allow: GET" in head, "%s response missing Allow header" % method)
        del body

    # P1 起支持 HEAD：200，且不得发送 body
    head, body = split_response(get(port, b"/", method=b"HEAD"))
    check(status_of(head) == 200, "HEAD should be 200, got %d" %
          status_of(head))
    check(body == b"", "HEAD must not send a body")
    check(header_value(head, b"content-length") == len(INDEX),
          "HEAD Content-Length mismatch")


def t_bad_requests(port):
    head, _ = split_response(request(port, b"\r\n\r\n"))
    check(status_of(head) == 400, "empty request line should be 400")

    head, _ = split_response(request(port, b"GET / HTTP/1.1\r\nHost: x\r\n\r\nGET / HTTP/1.1\r\n\r\n"))
    check(status_of(head) == 200, "pipelined request should still get first response")

    raw = b"GET /" + b"A" * 3000 + b" HTTP/1.1\r\nHost: x\r\n\r\n"
    head, _ = split_response(request(port, raw))
    check(status_of(head) == 414, "long URI should be 414, got %d" %
          status_of(head))

    prefix = b"GET / HTTP/1.1\r\nX: "
    raw = prefix + b"A" * (8192 - len(prefix))
    head, _ = split_response(request(port, raw))
    check(status_of(head) == 431, "oversized header should be 431, got %d" %
          status_of(head))


def t_split_request(port):
    client = Client(port)
    try:
        client.send(b"GET /index.ht")
        time.sleep(0.15)
        client.send(b"ml HTTP/1.1\r\nHost: test\r\n\r\n")
        resp = client.response()
    finally:
        client.close()
    check(resp.status == 200, "split request should be 200, got %d" %
          resp.status)
    check(resp.body == INDEX, "split request body mismatch")


def t_big_file(port, big):
    data = request(port, b"GET /big.bin HTTP/1.1\r\nHost: test\r\n\r\n",
                   timeout=20, delay_read=1.2)
    head, body = split_response(data)
    check(status_of(head) == 200, "big file status %d" % status_of(head))
    check(header_value(head, b"content-length") == len(big),
          "big file Content-Length mismatch")
    check(len(body) == len(big), "big file truncated: %d/%d" %
          (len(body), len(big)))
    check(hashlib.sha256(body).digest() == hashlib.sha256(big).digest(),
          "big file checksum mismatch")


def t_rst(port, proc):
    for _ in range(100):
        s = socket.create_connection(("127.0.0.1", port), timeout=3)
        try:
            s.sendall(b"GET /big.bin HTTP/1.1\r\nHost: test\r\n\r\n")
            s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                         struct.pack("ii", 1, 0))
        finally:
            s.close()
    time.sleep(0.5)
    check(proc.poll() is None, "server died after client RST (SIGPIPE?)")
    head, body = split_response(get(port, b"/"))
    check(status_of(head) == 200, "server unusable after RST")
    check(body == INDEX, "bad body after RST")


def t_idle_timeout(port, proc):
    s = socket.create_connection(("127.0.0.1", port), timeout=5)
    try:
        s.sendall(b"GET / HTTP/1.1\r\nHost: test\r\n")
        time.sleep(6.2)  # CONN_IDLE_TIMEOUT=5
        s.settimeout(2)
        closed = False
        try:
            closed = (s.recv(100) == b"")
        except (ConnectionResetError, BrokenPipeError):
            closed = True
        except socket.timeout:
            closed = False
        check(closed, "idle connection was not closed by timeout")
    finally:
        s.close()
    check(proc.poll() is None, "server died during idle timeout sweep")


def t_idle_under_load(port, proc):
    """Idle connections must be swept even when epoll never times out."""
    slow = socket.create_connection(("127.0.0.1", port), timeout=5)
    slow.sendall(b"GET / HTTP/1.1\r\nHost: test\r\n")

    stop = threading.Event()
    errors = []

    def load():
        while not stop.is_set():
            try:
                head, _ = split_response(get(port, b"/index.html"))
                if status_of(head) != 200:
                    raise AssertionError("status %d" % status_of(head))
            except Exception as exc:  # noqa: BLE001 - reported below
                errors.append(repr(exc))
                return
            time.sleep(0.02)

    t = threading.Thread(target=load)
    t.start()
    try:
        time.sleep(6.2)  # CONN_IDLE_TIMEOUT=5, with continuous traffic
        slow.settimeout(2)
        closed = False
        try:
            closed = (slow.recv(100) == b"")
        except (ConnectionResetError, BrokenPipeError):
            closed = True
        except socket.timeout:
            closed = False
        check(closed, "idle connection was not swept while server was busy")
    finally:
        stop.set()
        t.join()
        slow.close()

    check(not errors, "load thread failed: %s" % errors[:3])
    check(proc.poll() is None, "server died during sweep-under-load")


def t_concurrency(port, index):
    errors = []
    lock = threading.Lock()

    def worker():
        for _ in range(100):
            try:
                head, body = split_response(get(port, b"/index.html"))
                if status_of(head) != 200 or body != index:
                    raise AssertionError("status=%d body=%r" %
                                         (status_of(head), body[:40]))
            except Exception as exc:  # noqa: BLE001 - reported below
                with lock:
                    errors.append(repr(exc))
                return

    threads = [threading.Thread(target=worker) for _ in range(24)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    check(not errors, "concurrent requests failed: %s" % errors[:3])


def t_users(port):
    data = get(port, b"/users")
    head, body = split_response(data)
    status = status_of(head)
    check(status in (200, 500, 503), "/users unexpected status %d" % status)
    if status == 200:
        check(body.startswith(b"["), "/users 200 body is not JSON array")
    else:
        check(b"error" in body, "/users error body missing")

    head, body = split_response(get(port, b"/users?limit=1"))
    status = status_of(head)
    check(status in (200, 500, 503),
          "/users?limit=1 unexpected status %d" % status)


def t_fd_leak(port, proc):
    fd_dir = "/proc/%d/fd" % proc.pid
    before = len(os.listdir(fd_dir))
    for _ in range(300):
        head, _ = split_response(get(port, b"/index.html"))
        check(status_of(head) == 200, "fd-leak loop request failed")
    time.sleep(0.6)
    after = len(os.listdir(fd_dir))
    check(after - before <= 8, "fd leak: %d -> %d" % (before, after))


# ---------------------------------------------------------------- runner

def main():
    if not os.path.exists(BIN):
        print("missing %s; run make first" % BIN)
        return 1

    tmp = tempfile.mkdtemp(prefix="ws-p0-")
    docroot = os.path.join(tmp, "www")
    os.makedirs(docroot)
    with open(os.path.join(docroot, "index.html"), "wb") as f:
        f.write(INDEX)
    big = bytes(range(256)) * (BIG_SIZE // 256)
    with open(os.path.join(docroot, "big.bin"), "wb") as f:
        f.write(big)

    port = free_port()
    env = os.environ.copy()
    env["PORT"] = str(port)
    env["WEBSERVER_ROOT"] = docroot
    env["CONN_IDLE_TIMEOUT"] = "5"

    proc = None
    log = b""
    ok = True
    try:
        proc = subprocess.Popen([BIN], cwd=tmp, env=env,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        wait_port(port, proc)
        print("server pid=%d port=%d docroot=%s" % (proc.pid, port, docroot))

        cases = [
            ("basic", lambda: t_basic(port)),
            ("traversal", lambda: t_traversal(port, docroot)),
            ("query", lambda: t_query(port)),
            ("404-body", lambda: t_404(port)),
            ("method", lambda: t_method(port)),
            ("bad-requests", lambda: t_bad_requests(port)),
            ("split-request", lambda: t_split_request(port)),
            ("big-file", lambda: t_big_file(port, big)),
            ("users", lambda: t_users(port)),
            ("rst-100x", lambda: t_rst(port, proc)),
            ("idle-timeout", lambda: t_idle_timeout(port, proc)),
            ("idle-under-load", lambda: t_idle_under_load(port, proc)),
            ("fd-leak", lambda: t_fd_leak(port, proc)),
            ("concurrency", lambda: t_concurrency(port, INDEX)),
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
        print("ALL P0 TESTS PASSED")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
