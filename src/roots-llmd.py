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
import re
from contextlib import closing
from roots_native import NativeBackend

HEADER = struct.Struct("=QIi")
LIMIT = 65536
# Socket-only extensions. The kernel ABI still accepts status=0 only.
STREAM, CAP_STREAM, CAP_BUFFER, PREFETCH, STATUS, CHAT_STREAM, CHAT_BUFFER = 1, 2, 3, 4, 5, 6, 7
CHUNK = 1
NEED = re.compile(r"[A-Za-z0-9_.-]{1,96}\Z")
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


class Backend:
    def __init__(self, port, timeout, n_predict, echo=False, host_port=0, host_token_file=None):
        self.port, self.timeout, self.n_predict, self.echo = port, timeout, n_predict, echo
        self.host_port = host_port
        self.token = None
        if host_port:
            if not host_token_file:
                raise ValueError("managed host requires ROOTS_LLM_HOST_TOKEN_FILE")
            self.token = Path(host_token_file).read_text(encoding="ascii").strip()
            if not re.fullmatch(r"[0-9a-f]{64}", self.token):
                raise ValueError("host token must be 64 lowercase hex characters")

    def request(self, prompt, need, stream, operation="think"):
        if self.host_port:
            payload = {"version": 2, "need": need, "operation": operation,
                       "prompt": prompt.decode("utf-8"), "n_predict": self.n_predict,
                       "stream": stream}
            url = f"http://127.0.0.1:{self.host_port}/v1/intelligence"
            headers = {"Authorization": "Bearer " + self.token}
        else:
            if need != "intelligence.chat":
                raise OSError(errno.ENOENT, "capability requires a configured model host")
            if operation != "think":
                return urllib.request.Request(f"http://127.0.0.1:{self.port}/health")
            payload = {"prompt": prompt.decode("utf-8"), "n_predict": self.n_predict,
                       "stream": stream, "cache_prompt": False, "temperature": 0}
            url = f"http://127.0.0.1:{self.port}/completion"
            headers = {}
        headers.update({"Content-Type": "application/json", "Connection": "close"})
        if stream:
            headers["Accept"] = "text/event-stream"
        return urllib.request.Request(url, data=json.dumps(payload).encode(),
                                      headers=headers, method="POST")

    def buffered(self, prompt, need="intelligence.chat", operation="think", structured=False):
        if structured: raise OSError(errno.ENOTSUP, "structured chat requires native provider")
        if self.echo:
            return b"echo: " + prompt if operation == "think" else b'{"state":"echo"}'
        with OPENER.open(self.request(prompt, need, False, operation), timeout=self.timeout) as response:
            raw = response.read(4 * LIMIT + 1)
            if len(raw) > 4 * LIMIT:
                raise ValueError("HTTP response exceeds limit")
        obj = json.loads(raw)
        if operation != "think":
            if not self.host_port:
                obj = {"state": "ready" if obj.get("status") == "ok" else "unavailable",
                       "need": need, "provider": "fixed-port", "port": self.port}
            return json.dumps(obj, ensure_ascii=False).encode()
        content = obj["content"]
        if not isinstance(content, str):
            raise ValueError("completion is not a string")
        return content.encode("utf-8")

    def stream(self, prompt, need="intelligence.chat", structured=False):
        if structured: raise OSError(errno.ENOTSUP, "structured chat requires native provider")
        if self.echo:
            if len(prompt) + 6 > LIMIT:
                raise OSError(errno.EMSGSIZE, "echo exceeds frame limit")
            yield b"echo: "
            yield prompt
            return
        # urllib's readline consumes an SSE event as it arrives, not the full body.
        with OPENER.open(self.request(prompt, need, True), timeout=self.timeout) as response:
            if response.headers.get_content_type() != "text/event-stream":
                raise ValueError("expected SSE completion response")
            fields = []
            size = 0
            while True:
                line = response.readline(4 * LIMIT + 1)
                if not line:
                    raise http.client.RemoteDisconnected("stream ended before completion")
                if len(line) > 4 * LIMIT:
                    raise ValueError("SSE line exceeds limit")
                line = line.rstrip(b"\r\n")
                if line.startswith(b"data:"):
                    part = line[5:].lstrip(b" ")
                    size += len(part) + 1
                    if size > 4 * LIMIT:
                        raise ValueError("SSE event exceeds limit")
                    fields.append(part)
                elif not line and fields:
                    event = b"\n".join(fields)
                    fields.clear()
                    size = 0
                    if event == b"[DONE]":
                        return
                    obj = json.loads(event)
                    if not isinstance(obj, dict) or "error" in obj:
                        raise ValueError("backend stream error")
                    content = obj.get("content", "")
                    if not isinstance(content, str):
                        raise ValueError("invalid stream content")
                    data = content.encode("utf-8")
                    for i in range(0, len(data), LIMIT):
                        yield data[i:i+LIMIT]
                    if obj.get("stop") is True:
                        return

def error_status(exc):
    reason = exc.reason if isinstance(exc, urllib.error.URLError) else exc
    if isinstance(exc, urllib.error.HTTPError):
        detail = f"HTTP {exc.code}"
    elif isinstance(reason, OSError):
        detail = f"{type(reason).__name__}: {reason}"
    else:
        detail = type(reason).__name__
    print(f"backend error: {detail}", file=sys.stderr, flush=True)
    if isinstance(exc, urllib.error.HTTPError):
        return -{400: errno.EINVAL, 401: errno.EACCES, 403: errno.EACCES,
                 404: errno.ENOENT, 409: errno.EBUSY, 429: errno.EBUSY,
                 503: errno.ENOTCONN, 504: errno.ETIMEDOUT}.get(exc.code, errno.EIO)
    if isinstance(reason, TimeoutError):
        return -errno.ETIMEDOUT
    if isinstance(reason, (ConnectionResetError, http.client.RemoteDisconnected)):
        return -errno.ECONNRESET
    if isinstance(reason, OSError) and reason.errno in (errno.ECONNREFUSED, errno.EMSGSIZE, errno.ENOENT, errno.EINVAL, errno.ENOTSUP):
        return -reason.errno
    return -errno.EIO


def invoke(backend, prompt):
    try:
        result = backend(prompt)
        if len(result) > LIMIT:
            return -errno.EMSGSIZE, b""
        return 0, result
    except Exception as exc:
        return error_status(exc), b""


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


def serve_stream(conn, ident, backend, prompt, need, structured=False):
    # Send each chunk immediately; a zero-length status=0 frame is EOF.
    # Errors after partial output are terminal negative-errno frames.
    try:
        with closing(backend.stream(prompt, need, structured)) as chunks:
            for data in chunks:
                try:
                    conn.sendall(HEADER.pack(ident, len(data), CHUNK) + data)
                except OSError:
                    # Client disconnected; close upstream, never replay.
                    return
    except Exception as exc:
        status = error_status(exc)
        conn.sendall(HEADER.pack(ident, 0, status))
        return
    conn.sendall(HEADER.pack(ident, 0, 0))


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
            server.settimeout(1)
            print(f"Roots socket listening: {path}", flush=True)
            while True:
                try:
                    conn, _ = server.accept()
                except TimeoutError:
                    if isinstance(backend, NativeBackend):
                        try: backend.reap()
                        except Exception as exc:
                            error_status(exc)
                            backend.close()
                    continue
                with conn:
                    conn.settimeout(10)
                    try:
                        ident, size, status = HEADER.unpack(recv_exact(conn, HEADER.size))
                        if not ident or status not in (0, STREAM, CAP_STREAM, CAP_BUFFER, PREFETCH, STATUS, CHAT_STREAM, CHAT_BUFFER) or not 0 < size <= LIMIT:
                            raise ValueError("invalid request")
                        prompt = recv_exact(conn, size)
                        need = "intelligence.chat"
                        if status >= CAP_STREAM:
                            name, sep, prompt = prompt.partition(b"\n")
                            try:
                                need = name.decode("ascii")
                            except UnicodeError:
                                need = ""
                            if not sep or not NEED.fullmatch(need) or (status in (CAP_STREAM, CAP_BUFFER, CHAT_STREAM, CHAT_BUFFER) and not prompt) or (status in (PREFETCH, STATUS) and prompt):
                                conn.sendall(HEADER.pack(ident, 0, -errno.EINVAL))
                                continue
                        if status in (STREAM, CAP_STREAM, CHAT_STREAM):
                            serve_stream(conn, ident, backend, prompt, need, status == CHAT_STREAM)
                        else:
                            op = "prefetch" if status == PREFETCH else "status" if status == STATUS else "think"
                            status, result = invoke(lambda p: backend.buffered(p, need, op, status == CHAT_BUFFER), prompt)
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
    p.add_argument("--host-port", type=int, default=int(os.environ.get("ROOTS_LLM_HOST_PORT", "0")),
                   help="Optional local capability host port; zero retains fixed-port mode")
    p.add_argument("--host-token-file", default=os.environ.get("ROOTS_LLM_HOST_TOKEN_FILE"))
    p.add_argument("--native-config", default=os.environ.get("ROOTS_LLM_NATIVE_CONFIG"), help="Use native worker catalog, no HTTP backend")
    p.add_argument("--echo", action="store_true", help="Transport smoke test; no AI inference")
    a = p.parse_args()
    if not 1 <= a.port <= 65535 or not 0 <= a.host_port <= 65535 or not 0 < a.timeout <= 3600 or not 1 <= a.n_predict <= 4096:
        p.error("invalid port/timeout/token limit")
    if a.native_config and (a.host_port or a.echo):
        p.error("native config cannot be combined with host port or echo")
    backend = NativeBackend(a.native_config, a.timeout, a.n_predict) if a.native_config else Backend(a.port, a.timeout, a.n_predict, a.echo, a.host_port, a.host_token_file)
    if a.native_config:
        import signal
        def stop(_sig, _frame): raise KeyboardInterrupt()
        signal.signal(signal.SIGTERM, stop)
        print("Backend: native worker, no HTTP", flush=True)
    elif not a.echo:
        endpoint = f"{a.host_port}/v1/intelligence" if a.host_port else f"{a.port}/completion"
        print(f"Backend: http://127.0.0.1:{endpoint}; timeout={a.timeout}s; n_predict={a.n_predict}", flush=True)
    if a.socket:
        try:
            serve_socket(a.socket, backend)
        except KeyboardInterrupt:
            pass
        finally:
            if isinstance(backend, NativeBackend): backend.close()
        return
    fd = os.open(a.device, os.O_RDWR | os.O_CLOEXEC)
    try:
        serve(fd, backend.buffered)
    except KeyboardInterrupt:
        pass
    finally:
        os.close(fd)
        if isinstance(backend, NativeBackend): backend.close()

if __name__ == "__main__":
    main()
