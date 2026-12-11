# SPDX-License-Identifier: MIT
import json, os, pathlib, signal, subprocess, sys, tempfile, time
broker,client,worker=sys.argv[1:]
with tempfile.TemporaryDirectory() as d:
    root=pathlib.Path(d); sock=root/"llm.sock"
    config=root/"native.json"
    config.write_text(json.dumps({"idle_seconds":0,
        "providers":{"mock":{"command":[worker]}},
        "models":{"a":{"provider":"mock","weights":"A"},"b":{"provider":"mock","weights":"B","format":"onnx","loader":"ort","options":{"provider":"qnn"}}},
        "needs":{"intelligence.chat":"a","intelligence.cognitive":"a","intelligence.other":"b"}}))
    env=dict(os.environ,ROOTS_LLM_SOCKET=str(sock),ROOTS_LLM_HOST_PORT="0",ROOTS_LLM_NATIVE_CONFIG=str(config))
    p=subprocess.Popen([sys.executable,broker,"--socket",str(sock),"--timeout","5"],env=env)
    try:
        for _ in range(200):
            if sock.exists():break
            if p.poll() is not None:raise RuntimeError("broker exited")
            time.sleep(.01)
        else:raise RuntimeError("broker not ready")
        def call(*args):return subprocess.run([client,*args],env=env,capture_output=True,timeout=10,check=True).stdout
        def status(need="intelligence.chat"):return json.loads(call("--capability",need,"--status"))
        assert status()["state"]=="cold"
        assert call("hello")==b"A: hello\n"
        first=status()
        assert first["state"]=="ready" and first["generation"]==1
        assert call("--capability","intelligence.cognitive","hi")==b"A: hi\n"
        assert status()["pid"]==first["pid"]
        q=root/"request.json"
        q.write_text(json.dumps({"instructions":"Be concise","messages":[{"role":"user","content":"hello"}],"tools":[{"type":"function","function":{"name":"lookup","parameters":{"type":"object"}}}],"tool_choice":"auto","max_tokens":64}))
        result=call("--request",str(q))
        assert b"system=Be concise;user=hello;" in result and b'"name":"lookup"' in result,result
        assert call("--capability","intelligence.other","hi")==b"B: hi\n"
        second=status("intelligence.other")
        assert second["pid"]==first["pid"] and second["generation"]==2
        assert call("--capability","intelligence.other","describe-model")==b'onnx:ort:{"provider":"qnn"}\n'
        assert status()["state"]=="cold"
        assert call("--buffered","hello")==b"A: hello\n"
        os.kill(status()["pid"],signal.SIGTERM)
        for _ in range(100):
            if status()["state"]=="cold":break
            time.sleep(.02)
        else:raise RuntimeError("worker exit not detected")
        assert call("recover")==b"A: recover\n"
        assert status()["generation"]==4
    finally:
        if p.poll() is None:p.send_signal(signal.SIGTERM);p.wait(timeout=15)
print("Native worker: streaming, structured tools, capability reuse, same-process replacement, recovery passed")
