#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Optional single-resident, loopback-only stock llama-server model host."""
import argparse
import hmac
import http.server
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import time
import urllib.error
import urllib.request

OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))
LIMIT = 65536
NAME = re.compile(r"[A-Za-z0-9_.-]{1,96}\Z")


class Failure(Exception):
    def __init__(self, code, message):
        self.code, self.message = code, message


def number(value, low, high):
    if type(value) is not int or not low <= value <= high:
        raise ValueError("invalid numeric host configuration")
    return value


class Residency:
    def __init__(self, config):
        self.port = number(config.get("engine_port", 18083), 1, 65535)
        self.idle = number(config.get("idle_seconds", 300), 0, 86400)
        self.load_timeout = number(config.get("load_timeout", 90), 1, 600)
        self.request_timeout = number(config.get("request_timeout", 120), 1, 600)
        self.models = config["models"]
        self.needs = config["needs"]
        if not isinstance(self.models, dict) or not isinstance(self.needs, dict) or not self.models or not self.needs:
            raise ValueError("models and needs must be nonempty maps")
        for name, model in self.models.items():
            if not NAME.fullmatch(name) or not isinstance(model, dict):
                raise ValueError("invalid model identity")
            for field in ("engine", "weights"):
                if not Path(model[field]).is_absolute() or not Path(model[field]).is_file():
                    raise ValueError(f"model {name} requires existing absolute {field} path")
            number(model.get("gpu_layers", 999), 0, 999)
            number(model.get("context", 4096), 512, 262144)
            if "device" in model and (not isinstance(model["device"], str) or not NAME.fullmatch(model["device"])):
                raise ValueError("invalid device")
        for need, name in self.needs.items():
            if not NAME.fullmatch(need) or name not in self.models:
                raise ValueError("invalid need mapping")
        self.process = None
        self.model = None
        self.key = None
        self.identity = None
        self.generation = 0
        self.last_use = time.monotonic()
        self.active = False

    def resolve(self, need):
        if need not in self.needs:
            raise Failure(404, "unknown intelligence capability")
        return self.needs[need]

    def fingerprint(self, name):
        model = self.models[name]
        # Cheap change detector, not a cryptographic content digest.
        try:
            return tuple((s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns)
                         for s in (Path(model[k]).stat() for k in ("engine", "weights")))
        except OSError:
            raise Failure(503, "model files unavailable")

    def stop(self):
        proc = self.process
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=10)
        self.process = self.model = self.key = self.identity = None

    def reap(self):
        if self.process is not None and self.process.poll() is not None:
            print(f"Owned engine exited: {self.process.returncode}", flush=True)
            self.stop()
        if self.process is not None and not self.active and self.idle and time.monotonic()-self.last_use >= self.idle:
            self.stop()

    def engine_request(self, route, payload=None, timeout=None):
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}{route}",
                 data=None if payload is None else json.dumps(payload).encode(),
                 headers={"Authorization": "Bearer " + self.key, "Content-Type": "application/json",
                          "Connection": "close"})
        return OPENER.open(req, timeout=self.request_timeout if timeout is None else timeout)

    def ready(self):
        with self.engine_request("/health", timeout=1) as response:
            if json.loads(response.read(LIMIT)).get("status") != "ok":
                return False
        with self.engine_request("/v1/models", timeout=1) as response:
            catalog = json.loads(response.read(LIMIT))
            return any(item.get("id") == self.model or self.model in item.get("aliases", [])
                       for item in catalog.get("data", []))

    def ensure(self, name):
        self.reap()
        fingerprint = self.fingerprint(name)
        if self.process is not None and self.model == name and self.identity == fingerprint:
            try:
                if self.ready():
                    self.last_use = time.monotonic()
                    return
            except (OSError, ValueError):
                pass
            self.stop()
        elif self.process is not None:
            self.stop()
        # Never attach to or kill an externally managed listener.
        try:
            with socket.create_connection(("127.0.0.1", self.port), timeout=.5):
                raise Failure(409, "managed engine port is occupied")
        except ConnectionRefusedError:
            pass
        except OSError:
            raise Failure(409, "cannot verify managed engine port is free")
        model = self.models[name]
        self.key = secrets.token_hex(32)
        self.model, self.identity = name, fingerprint
        args = [model["engine"], "-m", model["weights"], "--host", "127.0.0.1",
                "--port", str(self.port), "--api-key", self.key, "--alias", name,
                "-ngl", str(model.get("gpu_layers", 999)), "--ctx-size", str(model.get("context", 4096)),
                "--parallel", "1"]
        if model.get("device"):
            args += ["--device", model["device"]]
        # Launch stock engine with clean experiment flags; never invoke a shell.
        env = {k:v for k,v in os.environ.items() if not k.upper().startswith(
            ("ROOTS_KV_", "ROOTS_QUEST_", "WDS_LLAMA_", "WDS_NVME_", "LLAMA_ARG_"))}
        try:
            self.process = subprocess.Popen(args, cwd=str(Path(model["engine"]).parent), env=env)
            deadline = time.monotonic() + self.load_timeout
            while time.monotonic() < deadline:
                if self.process.poll() is not None:
                    raise Failure(503, "owned engine exited during load")
                try:
                    if self.ready():
                        if self.fingerprint(name) != fingerprint:
                            raise Failure(503, "model files changed during load")
                        self.generation += 1
                        self.last_use = time.monotonic()
                        print(f"Resident model={name} generation={self.generation}", flush=True)
                        return
                except (OSError, ValueError):
                    pass
                time.sleep(.15)
            raise Failure(504, "engine load timed out")
        except BaseException:
            self.stop()
            raise

    def status(self, need):
        name = self.resolve(need)
        self.reap()
        return {"need": need, "model": name,
                "state": "ready" if self.model == name and self.process else "cold",
                "resident_model": self.model,
                "generation": self.generation,
                "pid": self.process.pid if self.process else None}


class Handler(http.server.BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.connection.settimeout(10)

    def log_message(self, format, *args):
        # No prompts or authorization tokens in host logs.
        pass

    def send_json(self, obj, code=200):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
        self.wfile.flush()

    def do_POST(self):
        sent = False
        lease = False
        host = self.server.residency
        try:
            if self.path != "/v1/intelligence":
                raise Failure(404, "unknown route")
            auth = self.headers.get("Authorization", "")
            if not hmac.compare_digest(auth.encode(), ("Bearer " + self.server.token).encode()):
                raise Failure(401, "unauthorized")
            try:
                size = int(self.headers.get("Content-Length", "0"))
                if not 0 < size <= 8 * LIMIT:
                    raise ValueError()
                data = json.loads(self.rfile.read(size))
                if not isinstance(data, dict) or data.get("version") != 2:
                    raise ValueError()
                need, op = data["need"], data["operation"]
                if not isinstance(need, str) or not NAME.fullmatch(need) or op not in ("status", "prefetch", "think"):
                    raise ValueError()
                if op == "think":
                    prompt, stream = data["prompt"], data["stream"]
                    if not isinstance(prompt, str) or not 0 < len(prompt.encode()) <= LIMIT or type(stream) is not bool:
                        raise ValueError()
                    n_predict = number(data["n_predict"], 1, 4096)
            except (ValueError, KeyError, TypeError, UnicodeError):
                raise Failure(400, "invalid intelligence request")
            name = host.resolve(need)
            if op == "status":
                self.send_json(host.status(need))
                return
            # HTTPServer processes one request at a time, so replacements and
            # idle eviction never overlap an active inference.
            host.active = True
            lease = True
            host.ensure(name)
            if op == "prefetch":
                self.send_json(host.status(need))
                return
            payload = {"prompt": prompt, "n_predict": n_predict, "stream": stream,
                       "cache_prompt": False, "temperature": 0}
            with host.engine_request("/completion", payload) as response:
                if not stream:
                    raw = response.read(4 * LIMIT + 1)
                    if len(raw) > 4 * LIMIT:
                        raise Failure(502, "completion exceeds limit")
                    self.send_json(json.loads(raw))
                    return
                if response.headers.get_content_type() != "text/event-stream":
                    raise Failure(502, "engine did not provide SSE")
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Connection", "close")
                self.end_headers()
                sent = True
                # HTTP/1.0 close-delimited response. Flush each line, never
                # accumulate the whole generation. A premature EOF stays an error.
                while True:
                    line = response.readline(4 * LIMIT + 1)
                    if not line:
                        break
                    if len(line) > 4 * LIMIT:
                        raise Failure(502, "SSE line too large")
                    self.wfile.write(line)
                    self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            if not sent:
                try: self.send_json({"error": "connection interrupted"}, 502)
                except OSError: pass
        except Failure as exc:
            if not sent:
                self.send_json({"error": exc.message}, exc.code)
        except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as exc:
            print(f"Host error: {type(exc).__name__}", flush=True)
            if not sent:
                self.send_json({"error": "backend unavailable"}, 503)
        finally:
            if lease:
                host.active = False
                host.last_use = time.monotonic()
            host.reap()


class Server(http.server.HTTPServer):
    def service_actions(self):
        self.residency.reap()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", required=True)
    parser.add_argument("--token-file", required=True)
    parser.add_argument("--port", type=int, default=18082)
    args = parser.parse_args()
    token = Path(args.token_file).read_text(encoding="ascii").strip()
    if not re.fullmatch(r"[0-9a-f]{64}", token):
        parser.error("token file must contain 64 lowercase hex characters")
    config = json.loads(Path(args.config).read_text(encoding="utf-8-sig"))
    residency = Residency(config)
    if args.port == residency.port:
        parser.error("host and engine ports must differ")
    with Server(("127.0.0.1", args.port), Handler) as server:
        server.token, server.residency = token, residency
        print(f"Intelligence host: 127.0.0.1:{server.server_port}", flush=True)
        try:
            server.serve_forever(poll_interval=.5)
        except KeyboardInterrupt:
            pass
        finally:
            residency.stop()


if __name__ == "__main__":
    main()
