# Optional local model host

The default mode still connects straight to the working stock llama-server on port 18081. No new daemon is required to use streaming.

To test logical intelligence addresses and on-demand residency independently of the Roots desktop service, use this small Python standard-library host on Windows. It is a standalone prototype, not the actual Axon transport or Astro scheduler. It does not require a patched engine, Vulkan, CUDA SDK, or raw disk access.

## Windows setup

From the repository in PowerShell, copy and edit the example. Set the absolute path to the **unmodified** llama-server executable; the provided path is a placeholder. Use the model you already tested.

```powershell
Copy-Item config/model-host.example.json model-host.local.json
notepad model-host.local.json
$tokenPath = "$env:USERPROFILE\.roots-intelligence-token"
# Only create once; retain the token across restarts.
if (!(Test-Path $tokenPath)) {
    python -c "import secrets; print(secrets.token_hex(32))" | Set-Content -Encoding ascii $tokenPath
}
python src/roots-model-host.py --config model-host.local.json --token-file $tokenPath --port 18082
```

Keep this host running. The host starts no engine until a think or prefetch request. It uses port 18083 for its own child engine; do not run another server on that port. Stop your manual 18081 engine if you need to reclaim GPU memory. The host will never terminate that unrelated process. The child uses a random API key and alias; the host checks health and model identity before using it.

## WSL setup

Copy the token into your private Linux configuration directory, not into the repository. Restrict access to both token copies. Windows path below is an example; substitute your Windows profile folder.

```bash
install -m 600 /mnt/c/Users/bradg/.roots-intelligence-token ~/.config/roots-intelligence/host.token
nano ~/.config/roots-intelligence/llmd.env
```

Add these settings while keeping your existing port/token count configuration (replace the home path for other users):

```ini
ROOTS_LLM_HOST_PORT=18082
ROOTS_LLM_HOST_TOKEN_FILE=/home/bradgearon/.config/roots-intelligence/host.token
ROOTS_LLM_TIMEOUT=180
```

Run the updated installer to replace the broker copy and restart the service:

```bash
bash scripts/install-roots-llmd-service.sh
unset ROOTS_LLM_SOCKET
./build/roots-think --capability intelligence.chat --status
./build/roots-think --capability intelligence.chat "What is intelligence?"
./build/roots-think --capability intelligence.chat --status
./build/roots-think --capability intelligence.cognitive "Give me five words."
```

The first status reports cold, the first inference loads the configured engine, and subsequent compatible needs reuse the same PID/generation. Add another approved model to the host configuration to test replacement. Change the mapping by editing the local config and restarting the host; it is not dynamically reloaded. Prefetch blocks until the engine is ready:

```bash
./build/roots-think --capability intelligence.chat --prefetch
```

To return to fixed-port mode, remove ROOTS_LLM_HOST_PORT and ROOTS_LLM_HOST_TOKEN_FILE from llmd.env and restart the broker. Do not publish tokens or model-host.local.json.

## Limitations

- Authenticated loopback only, one model resident and one request at a time; replacement happens after the prior request completes. The lease is the active request, with configurable idle retention. Zero idle_seconds disables idle eviction.
- Model aliases and file stat identity are checked, not cryptographic weight digests. No remote Axon routing, Astro GPU pressure/admission, native KV session state, background prefetch, or NVMe-to-GPU transfer yet. Model selection is an allowlisted configuration, not arbitrary client paths.
- The host owns only the subprocess it creates. Ctrl+C shuts down the owned engine; an externally killed host may leave its engine running. In that case, identify that child before stopping it; the next host refuses an occupied port.
- Streaming uses the native SSE API and closes upstream on downstream failure, without replay. Network inactivity timeouts are not hard total generation deadlines. No Windows service registration is performed by this prototype.
- Windows native validation is required; the mock integration test exercises the portable process lifecycle and protocol on Linux.
