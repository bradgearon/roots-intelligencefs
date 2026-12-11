# SPDX-License-Identifier: MIT
"""Process-backed host integration using a tiny stock-server-shaped executable."""
import http.server, json, os, pathlib, signal, socket, subprocess, sys, tempfile, time

host, broker, client = sys.argv[1:]
def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1",0))
        return s.getsockname()[1]

fake=r'''#!/usr/bin/env python3
import argparse,http.server,json
p=argparse.ArgumentParser()
for name in ("--host","--port","--api-key","--alias","--ctx-size","--parallel","-ngl","-m"):
    p.add_argument(name)
a=p.parse_args()
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.headers.get("Authorization")!="Bearer "+a.api_key:
            self.send_error(401);return
        obj={"status":"ok"} if self.path=="/health" else {"data":[{"id":a.alias}]}
        self.send_response(200);self.send_header("Content-Type","application/json");self.end_headers()
        self.wfile.write(json.dumps(obj).encode())
    def do_POST(self):
        if self.headers.get("Authorization")!="Bearer "+a.api_key:
            self.send_error(401);return
        body=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.send_response(200)
        self.send_header("Content-Type","text/event-stream" if body["stream"] else "application/json")
        self.end_headers()
        if body["stream"]:
            for obj in ({"content":a.alias+": ","stop":False},{"content":body["prompt"],"stop":False},{"content":"","stop":True}):
                self.wfile.write(("data: "+json.dumps(obj)+"\n\n").encode());self.wfile.flush()
        else:self.wfile.write(json.dumps({"content":a.alias+": "+body["prompt"]}).encode())
http.server.HTTPServer((a.host,int(a.port)),H).serve_forever()
'''
with tempfile.TemporaryDirectory() as d:
    root=pathlib.Path(d); engine=root/"engine"; engine.write_text(fake);engine.chmod(0o700)
    w1=root/"a.gguf";w2=root/"b.gguf";w1.write_text("a");w2.write_text("b")
    token=root/"token";token.write_text("a"*64)
    hp,ep=free_port(),free_port()
    while hp==ep:ep=free_port()
    cfg=root/"config.json";cfg.write_text(json.dumps({"engine_port":ep,"idle_seconds":0,
         "models":{"a":{"engine":str(engine),"weights":str(w1)},"b":{"engine":str(engine),"weights":str(w2)}},
         "needs":{"intelligence.chat":"a","intelligence.cognitive":"a","intelligence.other":"b"}}))
    sock=root/"llm.sock"
    env=dict(os.environ,ROOTS_LLM_SOCKET=str(sock),ROOTS_LLM_HOST_PORT=str(hp),ROOTS_LLM_HOST_TOKEN_FILE=str(token))
    p=subprocess.Popen([sys.executable,host,"--config",str(cfg),"--token-file",str(token),"--port",str(hp)])
    b=None
    try:
        for _ in range(200):
            try:
                with socket.create_connection(("127.0.0.1",hp),.1):break
            except OSError:
                if p.poll() is not None:raise RuntimeError("host exited")
                time.sleep(.02)
        else:raise RuntimeError("host unavailable")
        b=subprocess.Popen([sys.executable,broker,"--socket",str(sock),"--timeout","30"],env=env)
        for _ in range(200):
            if sock.exists():break
            if b.poll() is not None:raise RuntimeError("broker exited")
            time.sleep(.02)
        else:raise RuntimeError("broker unavailable")
        def call(need,arg):
            return subprocess.run([client,"--capability",need,arg],env=env,capture_output=True,timeout=35)
        def state(need,arg="--status"):
            r=call(need,arg);assert r.returncode==0,r.stderr
            return json.loads(r.stdout)
        assert state("intelligence.chat")["state"]=="cold"
        a=state("intelligence.chat","--prefetch")
        assert a["state"]=="ready" and a["pid"] and a["generation"]==1
        assert call("intelligence.chat","hello").stdout==b"a: hello\n"
        assert call("intelligence.cognitive","hello").stdout==b"a: hello\n"
        assert state("intelligence.chat")["pid"]==a["pid"]
        assert call("intelligence.unknown","hello").returncode!=0
        assert call("intelligence.other","hi").stdout==b"b: hi\n"
        other=state("intelligence.other")
        assert other["generation"]==2 and other["resident_model"]=="b"
        assert state("intelligence.chat")["state"]=="cold"
        # Stop an owned mock engine, then verify a later request recreates it.
        os.kill(other["pid"],signal.SIGTERM)
        for _ in range(100):
            if state("intelligence.other")["state"]=="cold":break
            time.sleep(.02)
        else:raise RuntimeError("engine exit not observed")
        assert call("intelligence.other","recovered").stdout==b"b: recovered\n"
        assert state("intelligence.other")["generation"]==3
    finally:
        if b and b.poll() is None:b.send_signal(signal.SIGINT);b.wait(timeout=10)
        if p.poll() is None:p.send_signal(signal.SIGINT);p.wait(timeout=15)
print("Managed host: cold load, streaming, reuse, replacement, exit recovery passed")
