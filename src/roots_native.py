# SPDX-License-Identifier: MIT
"""Local, single-owner native provider. No HTTP or model-specific dependency."""
import errno
import json
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import time
from contextlib import closing

LIMIT = 65536
FRAME = struct.Struct("<II")
NAME = re.compile(r"[A-Za-z0-9_.-]{1,96}\Z")
def integer(x, low, high):
    if type(x) is not int or not low <= x <= high:
        raise ValueError("invalid integer")
    return x
def string(s):
    if not isinstance(s, str) or "\0" in s:
        raise ValueError("invalid string")
    b=s.encode("utf-8")
    if len(b)>LIMIT:
        raise ValueError("string too long")
    return struct.pack("<I",len(b))+b
def compact(obj):
    return json.dumps(obj,ensure_ascii=False,separators=(",",":"),allow_nan=False)
def chat_payload(raw, default_tokens):
    try:
        q=json.loads(raw)
        if not isinstance(q,dict) or set(q)-{"messages","tools","tool_choice","max_tokens","instructions"}:
            raise ValueError("unsupported request fields")
        messages=q["messages"]
        if not isinstance(messages,list) or not 1<=len(messages)<=256:
            raise ValueError("invalid messages")
        packed=[]
        if "instructions" in q:
            if not isinstance(q["instructions"],str):
                raise ValueError("instructions must be text")
            packed.append(("system",q["instructions"]))
        for m in messages:
            if not isinstance(m,dict) or set(m)-{"role","content","name","tool_call_id","tool_calls"}:
                raise ValueError("invalid message")
            role=m["role"]
            if role not in ("system","developer","user","assistant","tool"):
                raise ValueError("unsupported role")
            content=m.get("content")
            if content is None and role=="assistant" and "tool_calls" in m:
                content=""
            if not isinstance(content,str):
                raise ValueError("only text message content is supported")
            metadata={k:v for k,v in m.items() if k not in ("role","content")}
            if metadata:
                content+="\n"+compact(metadata)
            packed.append((role,content))
        if len(packed)>256:
            raise ValueError("too many messages")
        tools=q.get("tools",[])
        if not isinstance(tools,list) or len(tools)>128:
            raise ValueError("invalid tools")
        for t in tools:
            if not isinstance(t,dict) or t.get("type")!="function" or not isinstance(t.get("function"),dict) or not isinstance(t["function"].get("name"),str):
                raise ValueError("only function tool definitions supported")
        n=integer(q.get("max_tokens",default_tokens),1,262144)
        choice=q.get("tool_choice","auto")
        if isinstance(choice,str):
            if choice not in ("auto","none","required"):raise ValueError("invalid tool choice")
        elif not isinstance(choice,dict) or choice.get("type")!="function" or not isinstance(choice.get("function"),dict) or not isinstance(choice["function"].get("name"),str):
            raise ValueError("invalid tool choice")
        out=struct.pack("<II",n,len(packed))
        for role,content in packed:
            out+=string(role)+string(content)
        out+=string(compact(tools))+string(compact(choice))
        if len(out)>LIMIT:
            raise ValueError("structured request exceeds frame")
        return out
    except (KeyError,TypeError,ValueError,UnicodeError) as e:
        raise OSError(errno.EINVAL,"invalid structured request") from e

class NativeBackend:
    def __init__(self, config, timeout, n_predict):
        cfg=json.loads(Path(config).read_text(encoding="utf-8-sig"))
        self.providers=cfg["providers"]
        self.models=cfg["models"]
        self.needs=cfg["needs"]
        self.timeout=timeout
        self.n_predict=n_predict
        self.idle=integer(cfg.get("idle_seconds",300),0,86400)
        if not all(isinstance(x,dict) and x for x in (self.providers,self.models,self.needs)):
            raise ValueError("empty native catalog")
        for name,p in self.providers.items():
            cmd=p["command"]
            if not NAME.fullmatch(name) or not isinstance(cmd,list) or not cmd or not all(isinstance(a,str) and "\0" not in a for a in cmd):
                raise ValueError("invalid provider command")
            if not Path(cmd[0]).is_absolute() or not Path(cmd[0]).is_file():
                raise ValueError("provider executable must be absolute and visible to Linux")
            env=p.get("environment",{})
            if not isinstance(env,dict) or any(not re.fullmatch(r"WDS_(?:LLAMA|NVME)_[A-Z0-9_]+",k) or not isinstance(v,str) or "\0" in v for k,v in env.items()):
                raise ValueError("only storage tuning environment keys permitted")
        for name,m in self.models.items():
            if not NAME.fullmatch(name) or m["provider"] not in self.providers or not isinstance(m["weights"],str) or not m["weights"]:
                raise ValueError("invalid model")
            string(m["weights"]);string(m.get("device",""))
            string(m.get("format","gguf"));string(m.get("loader","mmap"))
            if not isinstance(m.get("options",{}),dict):raise ValueError("invalid model options")
            string(compact(m.get("options",{})))
            integer(m.get("context",4096),512,262144)
            integer(m.get("gpu_layers",999),0,999)
        for need,name in self.needs.items():
            if not NAME.fullmatch(need) or name not in self.models:
                raise ValueError("invalid need")
        self.proc=None
        self.provider=None
        self.model=None
        self.generation=0
        self.last_use=time.monotonic()

    def resolve(self, need):
        if need not in self.needs:
            raise OSError(errno.ENOENT,"unknown intelligence need")
        return self.needs[need]

    def close(self):
        p=self.proc
        self.proc=self.provider=self.model=None
        if p is None:return
        try:
            if p.stdin:p.stdin.close()
            try:p.wait(timeout=3)
            except subprocess.TimeoutExpired:
                p.terminate()
                try:p.wait(timeout=3)
                except subprocess.TimeoutExpired:p.kill();p.wait(timeout=3)
        finally:
            if p.stdout:p.stdout.close()

    def start(self, name):
        self.close()
        provider=self.providers[name]
        env={k:v for k,v in os.environ.items() if not k.upper().startswith(("ROOTS_KV_","ROOTS_QUEST_","WDS_LLAMA_","WDS_NVME_","LLAMA_ARG_"))}
        options=provider.get("environment",{})
        env.update(options)
        # WSL exports only explicitly listed variables to a Win32 child.
        entries=[x for x in env.get("WSLENV","").split(":") if x and not x.startswith(("ROOTS_KV_","ROOTS_QUEST_","WDS_LLAMA_","WDS_NVME_","LLAMA_ARG_"))]
        entries.extend(k+"/w" for k in options)
        env["WSLENV"]=":".join(entries)
        cmd=provider["command"]
        self.proc=subprocess.Popen(cmd,stdin=subprocess.PIPE,stdout=subprocess.PIPE,
             stderr=None,bufsize=0,env=env,cwd=str(Path(cmd[0]).parent))
        self.provider=name
        os.set_blocking(self.proc.stdin.fileno(),False)
        os.set_blocking(self.proc.stdout.fileno(),False)
        if b"".join(self.exchange(0))!=b"roots.native.v1":
            self.close()
            raise OSError(errno.EIO,"worker protocol mismatch")

    def _read(self,n):
        fd=self.proc.stdout.fileno()
        out=bytearray()
        deadline=time.monotonic()+self.timeout
        while len(out)<n:
            remaining=deadline-time.monotonic()
            if remaining<=0 or not select.select([fd],[],[],remaining)[0]:
                raise TimeoutError("native worker read timeout")
            try:b=os.read(fd,n-len(out))
            except BlockingIOError:continue
            if not b:raise ConnectionResetError(errno.ECONNRESET,"native worker exited")
            out.extend(b)
        return bytes(out)

    def _write(self,data):
        fd=self.proc.stdin.fileno()
        data=memoryview(data)
        deadline=time.monotonic()+self.timeout
        while data:
            remaining=deadline-time.monotonic()
            if remaining<=0 or not select.select([],[fd],[],remaining)[1]:
                raise TimeoutError("native worker write timeout")
            try:n=os.write(fd,data)
            except BlockingIOError:continue
            if not n:raise ConnectionResetError(errno.ECONNRESET,"native worker write closed")
            data=data[n:]

    def exchange(self, op, body=b""):
        if len(body)>LIMIT:
            raise OSError(errno.EMSGSIZE,"native frame too large")
        complete=False
        try:
            self._write(FRAME.pack(op,len(body))+body)
            while True:
                kind,size=FRAME.unpack(self._read(FRAME.size))
                if size>LIMIT or kind not in (0,1,2) or (kind==0 and size) or (kind==1 and not size):
                    raise ValueError("invalid native response")
                data=self._read(size)
                if kind==0:
                    complete=True
                    return
                if kind==2:
                    complete=True
                    raise OSError(errno.EIO,"native backend operation failed; see worker log")
                yield data
        finally:
            # After incomplete output or cancellation no stale frames may
            # escape into the next request. Do not replay generation.
            if not complete:self.close()

    def reap(self):
        if self.proc and self.proc.poll() is not None:self.close()
        if self.proc and self.model and self.idle and time.monotonic()-self.last_use>=self.idle:
            try:
                for _ in self.exchange(2):pass
            finally:self.model=None

    def ensure(self, need):
        name=self.resolve(need)
        self.reap()
        m=self.models[name];provider=m["provider"]
        if self.proc is None or self.provider!=provider:self.start(provider)
        if self.model!=name:
            self.model=None
            body=(struct.pack("<II",m.get("context",4096),m.get("gpu_layers",999))
                  +string(m.get("device",""))+string(m["weights"])+string(m.get("format","gguf"))
                  +string(m.get("loader","mmap"))+string(compact(m.get("options",{}))))
            for _ in self.exchange(1,body):pass
            self.model=name
            self.generation+=1
        self.last_use=time.monotonic()

    def status(self, need):
        name=self.resolve(need)
        self.reap()
        return compact({"need":need,"model":name,"state":"ready" if self.model==name else "cold",
          "resident_model":self.model,"provider":self.models[name]["provider"],
          "generation":self.generation,"pid":self.proc.pid if self.proc else None}).encode()

    def stream(self,prompt,need="intelligence.chat",structured=False):
        body=chat_payload(prompt,self.n_predict) if structured else struct.pack("<I",self.n_predict)+string(prompt.decode("utf-8"))
        if len(body)>LIMIT:raise OSError(errno.EMSGSIZE,"native request too large")
        self.ensure(need)
        try:
            with closing(self.exchange(4 if structured else 3,body)) as chunks:
                yield from chunks
        finally:self.last_use=time.monotonic()

    def buffered(self,prompt,need="intelligence.chat",operation="think",structured=False):
        if operation=="status":return self.status(need)
        if operation=="prefetch":
            self.ensure(need)
            return self.status(need)
        out=bytearray()
        with closing(self.stream(prompt,need,structured)) as chunks:
            for data in chunks:
                if len(out)+len(data)>LIMIT:raise OSError(errno.EMSGSIZE,"buffered result too large")
                out.extend(data)
        return bytes(out)
