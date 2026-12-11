# SPDX-License-Identifier: MIT
import os, pathlib, subprocess, sys, tempfile, time, signal

broker, client = sys.argv[1:]
with tempfile.TemporaryDirectory(prefix='roots-socket-') as directory:
    sock = pathlib.Path(directory) / 'llm.sock'
    env = dict(os.environ, ROOTS_LLM_SOCKET=str(sock))
    proc = subprocess.Popen([sys.executable, broker, '--socket', str(sock), '--echo'])
    try:
        for _ in range(100):
            if sock.exists(): break
            if proc.poll() is not None: raise RuntimeError('broker exited')
            time.sleep(.02)
        else: raise RuntimeError('broker not ready')
        for text in ['hello', 'こんにちは', 'x'*65530]:
            result = subprocess.run([client, '--buffered', text], env=env, capture_output=True, timeout=10, check=True)
            assert result.stdout == ('echo: '+text+'\n').encode()
        result = subprocess.run([client, '--buffered', 'x'*65531], env=env, capture_output=True, timeout=10)
        assert result.returncode != 0, 'oversize response accepted'
    finally:
        if proc.poll() is None:
            proc.send_signal(signal.SIGINT)
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill(); proc.wait()
    assert not sock.exists(), 'socket not removed'
print('Socket inference transport smoke test passed')
