# SPDX-License-Identifier: MIT
import http.server
import json
import os
import pathlib
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

broker, client = sys.argv[1:]
requests = []
class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append((self.path, payload))
        if payload["prompt"] == "reset":
            self.connection.shutdown(socket.SHUT_RDWR)
            self.connection.close()
            return
        data = json.dumps({"content": "answer: " + payload["prompt"]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        with tempfile.TemporaryDirectory(prefix="roots-backend-") as directory:
            sock = pathlib.Path(directory) / "llm.sock"
            env = dict(os.environ, ROOTS_LLM_SOCKET=str(sock))
            proc = subprocess.Popen([sys.executable, broker, "--socket", str(sock),
                                     "--port", str(server.server_port), "--timeout", "3",
                                     "--n-predict", "32"])
            try:
                for _ in range(100):
                    if sock.exists():
                        break
                    if proc.poll() is not None:
                        raise RuntimeError("broker exited")
                    time.sleep(.02)
                else:
                    raise RuntimeError("broker not ready")
                def call(prompt):
                    return subprocess.run([client, '--buffered', prompt], env=env, capture_output=True, timeout=10)
                first = call("こんにちは")
                assert first.returncode == 0 and first.stdout.decode() == "answer: こんにちは\n"
                failed = call("reset")
                assert failed.returncode != 0 and b"Connection reset by peer" in failed.stderr, failed.stderr
                assert proc.poll() is None
                assert call("recovery").stdout == b"answer: recovery\n"
                assert len(requests) == 3, "one POST per request; no automatic replay"
                for route, body in requests:
                    assert route == "/completion"
                    assert body == {"prompt": body["prompt"], "n_predict": 32,
                                    "stream": False, "cache_prompt": False, "temperature": 0}
            finally:
                if proc.poll() is None:
                    proc.send_signal(signal.SIGINT)
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
    finally:
        server.shutdown()
        worker.join(timeout=5)
print("HTTP backend request, failure and recovery tests passed")
