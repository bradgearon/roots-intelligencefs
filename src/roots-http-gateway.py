#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Opt-in loopback HTTP gateway to the same private IntelligenceFS socket."""
import argparse
import codecs
import hmac
import http.server
import json
import os
from pathlib import Path
import re
import socket
import struct

LIMIT=65536
FRAME=struct.Struct("=QIi")
NEED=re.compile(r"[A-Za-z0-9_.-]{1,96}\Z")
class BadRequest(Exception):pass
def exact(s,n):
    result=bytearray()
    while len(result)<n:
        b=s.recv(n-len(result))
        if not b:raise ConnectionError("broker closed")
        result.extend(b)
    return bytes(result)

class Handler(http.server.BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.connection.settimeout(15)
    def log_message(self,*args):pass
    def json_reply(self,status,obj):
        data=json.dumps(obj,ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type","application/json")
        self.send_header("Content-Length",str(len(data)))
        self.end_headers()
        self.wfile.write(data)
        self.wfile.flush()
    def event(self,obj):
        self.wfile.write(("data: "+json.dumps(obj,ensure_ascii=False)+"\n\n").encode("utf-8"))
        self.wfile.flush()
    def do_POST(self):
        started=False
        try:
            if self.path!="/v1/intelligence":
                self.json_reply(404,{"error":"unknown route"});return
            if not hmac.compare_digest(self.headers.get("Authorization","").encode(),("Bearer "+self.server.token).encode()):
                self.json_reply(401,{"error":"unauthorized"});return
            try:
                n=int(self.headers.get("Content-Length","0"))
                if not 0<n<=LIMIT:raise ValueError()
                q=json.loads(self.rfile.read(n))
                if not isinstance(q,dict) or set(q)-{"need","operation","prompt","request","stream"}:raise ValueError()
                need=q.get("need","intelligence.chat");op=q.get("operation","think")
                stream=q.get("stream",False)
                if not isinstance(need,str) or not NEED.fullmatch(need) or type(stream) is not bool:raise ValueError()
                if op in ("status","prefetch"):
                    if stream or "prompt" in q or "request" in q:raise ValueError()
                    code=4 if op=="prefetch" else 5;payload=b""
                elif op=="think":
                    if ("prompt" in q)==("request" in q):raise ValueError()
                    if "request" in q:
                        if not isinstance(q["request"],dict):raise ValueError()
                        payload=json.dumps(q["request"],ensure_ascii=False,allow_nan=False).encode()
                        code=6 if stream else 7
                    else:
                        if not isinstance(q["prompt"],str) or not q["prompt"]:raise ValueError()
                        payload=q["prompt"].encode()
                        code=2 if stream else 3
                else:raise ValueError()
                payload=need.encode()+b"\n"+payload
                if len(payload)>LIMIT:raise ValueError()
            except (ValueError,TypeError,KeyError,UnicodeError) as exc:raise BadRequest() from exc
            with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as s:
                s.settimeout(300)
                s.connect(self.server.endpoint)
                s.sendall(FRAME.pack(1,len(payload),code)+payload)
                decoder=codecs.getincrementaldecoder("utf-8")("replace")
                while True:
                    ident,size,status=FRAME.unpack(exact(s,FRAME.size))
                    if ident!=1 or size>LIMIT or status>1 or status < -4095 or (status<0 and size) or (status==1 and not size) or (not stream and status>0) or (stream and status==0 and size):
                        raise ConnectionError("invalid broker reply")
                    data=exact(s,size)
                    if status<0:
                        if started:self.event({"error":"inference failed","errno":-status})
                        else:self.json_reply(502,{"error":"inference failed","errno":-status})
                        return
                    if not stream:
                        obj=json.loads(data) if op in ("status","prefetch") else {"content":data.decode("utf-8","replace")}
                        self.json_reply(200,obj);return
                    if not started:
                        self.send_response(200)
                        self.send_header("Content-Type","text/event-stream")
                        self.send_header("Connection","close")
                        self.end_headers()
                        started=True
                    text=decoder.decode(data,final=status==0)
                    if text:self.event({"content":text,"stop":False})
                    if status==0:
                        self.event({"content":"","stop":True});return
        except BadRequest:
            self.json_reply(400,{"error":"invalid request"})
        except (BrokenPipeError,ConnectionResetError):
            return
        except (OSError,ValueError):
            try:
                if started:self.event({"error":"broker unavailable"})
                else:self.json_reply(502,{"error":"broker unavailable"})
            except OSError:pass

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--token-file",required=True)
    p.add_argument("--port",type=int,default=18084)
    p.add_argument("--socket",default=os.environ.get("ROOTS_LLM_SOCKET") or f"/run/roots-intelligence-{os.getuid()}/llm.sock")
    a=p.parse_args()
    token=Path(a.token_file).read_text(encoding="ascii").strip()
    if not re.fullmatch(r"[0-9a-f]{64}",token):p.error("token file must contain 64 lowercase hex characters")
    with http.server.HTTPServer(("127.0.0.1",a.port),Handler) as server:
        server.endpoint,server.token=a.socket,token
        print(f"IntelligenceFS HTTP: 127.0.0.1:{server.server_port}",flush=True)
        try:server.serve_forever()
        except KeyboardInterrupt:pass
if __name__=="__main__":main()
