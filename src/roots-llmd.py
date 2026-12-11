#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Single-flight kernel broker for a trusted local llama-server instance."""
import argparse
import errno
import json
import os
import struct
import socket
from pathlib import Path
import sys
import urllib.request
import urllib.error
import http.client

HEADER = struct.Struct("=QIi")
LIMIT = 65536
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def infer(prompt, port, timeout, n_predict):
    body = json.dumps({"prompt": prompt.decode("utf-8"), "n_predict": n_predict,
                       "stream": False, "cache_prompt": False, "temperature": 0}).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{port}/completion", data=body,
                                 headers={"Content-Type": "application/json", "Connection": "close"},
                                 method="POST")
    with OPENER.open(req, timeout=timeout) as response:
        raw = response.read(4 * LIMIT + 1)
        if len(raw) > 4 * LIMIT:
            raise ValueError("HTTP response exceeds limit")
    content = json.loads(raw)["content"]
    if not isinstance(content, str):
        raise ValueError("completion is not a string")
    return content.encode("utf-8")


def invoke(backend, prompt):
    try:
        result = backend(prompt)
        if len(result) > LIMIT:
            return -errno.EMSGSIZE, b""
        return 0, result
    except Exception as exc:
        reason = exc.reason if isinstance(exc, urllib.error.URLError) else exc
        # Log the failure, not the user's prompt or an HTTP error body.
        if isinstance(exc, urllib.error.HTTPError):
            detail = f"HTTP {exc.code}"
        elif isinstance(reason, OSError):
            detail = f"{type(reason).__name__}: {reason}"
        else:
            detail = type(reason).__name__
        print(f"backend error: {detail}", file=sys.stderr, flush=True)
        if isinstance(reason, TimeoutError):
            status = errno.ETIMEDOUT
        elif isinstance(reason, ConnectionRefusedError):
            status = errno.ECONNREFUSED
        elif isinstance(reason, (ConnectionResetError, http.client.RemoteDisconnected)):
            status = errno.ECONNRESET
        else:
            status = errno.EIO
        return -status, b""


def serve(fd, backend):
    while True:
        frame = os.read(fd, HEADER.size + LIMIT)
        if len(frame) < HEADER.size:
            raise RuntimeError("short broker frame")
        ident, size, status = HEADER.unpack_from(frame)
        if status or not size or size > LIMIT or len(frame) != HEADER.size + size:
            raise RuntimeError("invalid broker frame")
        status, result = invoke(backend, frame[HEADER.size:])
        reply = HEADER.pack(ident, len(result), status) + result
        try:
            if os.write(fd, reply) != len(reply):
                raise RuntimeError("short broker response write")
        except OSError as exc:
            if exc.errno != errno.ESTALE:
                raise
            # Client closed/reopened while inference was outstanding.


def recv_exact(conn, size):
    data = bytearray()
    while len(data) < size:
        chunk = conn.recv(size - len(data))
        if not chunk:
            raise EOFError("socket closed")
        data.extend(chunk)
    return bytes(data)


def serve_socket(path, backend):
    # A private Linux directory prevents replacement and unauthorized access.
    parent = Path(path).parent
    parent.mkdir(mode=0o700, parents=False, exist_ok=True)
    info = parent.stat()
    if info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise PermissionError("socket parent must be owned by caller and mode 0700")
    if Path(path).is_symlink() or os.path.lexists(path):
        raise FileExistsError("socket exists; stop the other broker or remove a stale socket manually")
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as server:
        old_mask = os.umask(0o077)
        try:
            server.bind(path)
        finally:
            os.umask(old_mask)
        try:
            os.chmod(path, 0o600)
            server.listen(8)
            print(f"Roots socket listening: {path}", flush=True)
            while True:
                conn, _ = server.accept()
                with conn:
                    conn.settimeout(10)
                    try:
                        ident, size, status = HEADER.unpack(recv_exact(conn, HEADER.size))
                        if not ident or status or not 0 < size <= LIMIT:
                            raise ValueError("invalid request")
                        prompt = recv_exact(conn, size)
                        status, result = invoke(backend, prompt)
                        conn.sendall(HEADER.pack(ident, len(result), status) + result)
                    except (OSError, EOFError, ValueError):
                        continue
        finally:
            os.unlink(path)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--device", default="/dev/llm-broker")
    p.add_argument("--socket", help="Use private Unix socket instead of kernel broker (WSL2 fallback)")
    p.add_argument("--port", type=int, default=18081)
    p.add_argument("--timeout", type=float, default=120)
    p.add_argument("--n-predict", type=int, default=256)
    p.add_argument("--echo", action="store_true", help="Transport smoke test; no AI inference")
    a = p.parse_args()
    if not 1 <= a.port <= 65535 or not 0 < a.timeout <= 3600 or not 1 <= a.n_predict <= 4096:
        p.error("invalid port/timeout/token limit")
    if not a.echo:
        print(f"Backend: http://127.0.0.1:{a.port}/completion; timeout={a.timeout}s; n_predict={a.n_predict}", flush=True)
    backend = (lambda prompt: b"echo: " + prompt) if a.echo else (lambda prompt: infer(prompt, a.port, a.timeout, a.n_predict))
    if a.socket:
        try:
            serve_socket(a.socket, backend)
        except KeyboardInterrupt:
            pass
        return
    fd = os.open(a.device, os.O_RDWR | os.O_CLOEXEC)
    try:
        serve(fd, backend)
    except KeyboardInterrupt:
        pass
    finally:
        os.close(fd)

if __name__ == "__main__":
    main()
