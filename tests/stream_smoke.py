# SPDX-License-Identifier: MIT
import http.server, json, os, pathlib, select, signal, socket, subprocess, sys, tempfile, threading, time
broker, client = sys.argv[1:]
gate = threading.Event()
requests = []
class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append(body)
        assert self.path == "/completion" and body["stream"] is True
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        def event(content, stop=False):
            self.wfile.write(("data: " + json.dumps({"content":content,"stop":stop},ensure_ascii=False) + "\n\n").encode())
            self.wfile.flush()
        event("first ")
        if body["prompt"] == "gate":
            if not gate.wait(5): return
        if body["prompt"] == "broken":
            return # truncated SSE without terminal event
        event("こんにちは")
        event("", True)
with http.server.ThreadingHTTPServer(("127.0.0.1",0),Handler) as server, tempfile.TemporaryDirectory() as directory:
    threading.Thread(target=server.serve_forever,daemon=True).start()
    sock=pathlib.Path(directory)/"llm.sock"
    env=dict(os.environ,ROOTS_LLM_SOCKET=str(sock),ROOTS_LLM_HOST_PORT="0")
    proc=subprocess.Popen([sys.executable,broker,"--socket",str(sock),"--port",str(server.server_port),"--timeout","10"],env=env)
    running=None
    try:
        for _ in range(200):
            if sock.exists(): break
            if proc.poll() is not None: raise RuntimeError("broker exited")
            time.sleep(.01)
        else: raise RuntimeError("broker not ready")
        running=subprocess.Popen([client,"gate"],env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        assert select.select([running.stdout],[],[],3)[0], "first chunk not delivered before backend completes"
        assert os.read(running.stdout.fileno(),6)==b"first "
        assert running.poll() is None
        gate.set()
        out,err=running.communicate(timeout=10)
        assert running.returncode==0 and out=="こんにちは\n".encode(),(out,err)
        broken=subprocess.run([client,"broken"],env=env,capture_output=True,timeout=10)
        assert broken.returncode!=0 and broken.stdout==b"first " and b"Connection reset by peer" in broken.stderr,broken
        later=subprocess.run([client,"--capability","intelligence.chat","recover"],env=env,capture_output=True,timeout=10)
        assert later.returncode==0 and later.stdout=="first こんにちは\n".encode(),later
        assert len(requests)==3
    finally:
        gate.set()
        if running and running.poll() is None: running.kill(); running.wait()
        if proc.poll() is None: proc.send_signal(signal.SIGINT); proc.wait(timeout=5)
        server.shutdown()
print("SSE streaming: early delivery, Unicode, terminal error, recovery and capability passed")
