# Native intelligence runtime

Implemented first slice: native binary worker, pluggable C++ backend, optional Windows NVMe build, private Unix socket broker, capability mapping and streaming, structured text instructions/messages/tools, optional authenticated loopback HTTP gateway. The existing llama-server modes remain optional and unchanged for ordinary prompts. No llama-server is started in native mode.

## Build a clean Windows worker

From the repository in native Windows PowerShell, using Visual Studio C++/CMake and a Vulkan SDK:

```powershell
cd U:\root-fs
.\scripts\Build-NativeWorker.ps1 -Backend Vulkan -Nvme
```

The script checks out upstream llama.cpp b11960 (`8642541b255bfb5dc39cd351a178be09013a55d6`) into an independent source tree. It obtains Roots `feature/windows-native-gds` at `8952f0063018c0e3b491a99db6fa0a61f2b810cc` and applies only `Apply-LlamaVulkanBar.ps1`. This preserves the v5 sector batching, request tuning and explicit allocation pool API, without the Quest/KV/append/CUDA DirectStorage patches. Roots repository access may require your existing Git credentials; `-RootsSource` accepts a clean checkout at the exact pin. The build uses libllama and GGML, not llama-common, llama-server or HTTP. Do not mix DLLs from older builds.

Build a stock alternative with `.\scripts\Build-NativeWorker.ps1 -Backend Vulkan` (or `-Backend Cuda` / `-Backend Cpu`). Separate source/build directories are used. Keep the binary and its matching DLLs together. The script prints the executable location; the WSL config must match it.

## Use the worker from WSL

Update, build and install the Linux broker:

```bash
cd /mnt/u/root-fs
bash scripts/setup-wsl.sh
bash scripts/install-roots-llmd-service.sh
unset ROOTS_LLM_SOCKET
install -m 600 config/native-worker.example.json ~/.config/roots-intelligence/native-worker.json
nano ~/.config/roots-intelligence/native-worker.json
```

Edit `providers.*.command[0]` to the actual Linux-visible absolute path to the Windows worker executable; weights are native Windows paths such as `U:\\...` in JSON. `device` must name the physical backend selected by the engine. For stock use the stock executable, change `loader` to `mmap`, remove the WDS environment block, and pass `0` as the idle pool argument. Only trusted local configuration can supply paths, commands and loader flags. Model files must remain immutable while resident.

First test directly from an interactive WSL shell to validate Windows executable interop and loader behavior before changing your service:

```bash
mkdir -m 700 -p ~/.roots-intelligence
python3 src/roots-llmd.py --socket ~/.roots-intelligence/native.sock --native-config ~/.config/roots-intelligence/native-worker.json --timeout 120 --n-predict 2048
```

In another WSL shell:

```bash
ROOTS_LLM_SOCKET=$HOME/.roots-intelligence/native.sock ./build/roots-think --capability intelligence.chat --status
ROOTS_LLM_SOCKET=$HOME/.roots-intelligence/native.sock ./build/roots-think 'What is intelligence?'
ROOTS_LLM_SOCKET=$HOME/.roots-intelligence/native.sock ./build/roots-think --capability intelligence.chat --status
```

Stop the manual broker with Ctrl+C. Stop the old standalone llama-server if needed to free GPU memory. To use the permanent service, add `ROOTS_LLM_NATIVE_CONFIG=/home/bradgearon/.config/roots-intelligence/native-worker.json` to `~/.config/roots-intelligence/llmd.env` (use your actual home), remove any `ROOTS_LLM_HOST_PORT` setting, and restart:

```bash
sudo systemctl restart roots-llmd-$(id -u)
unset ROOTS_LLM_SOCKET
./build/roots-think 'What is intelligence?'
sudo journalctl -u roots-llmd-$(id -u) -f
```

Native worker interop from a systemd service is not yet qualified: if WSL's Win32 interop socket is unavailable to the service, use the interactive broker until the WSL session bridge is configured. Do not claim a socket path exists if it is stale. To restore working HTTP mode, remove ROOTS_LLM_NATIVE_CONFIG and restart the service.

## Loader and residency

Native mode starts one worker per active provider, lazily on think/prefetch. Same model/capability uses existing weights. A model switch on the same provider unloads the old model and loads new weights in the same process. A different provider closes the old worker. Each inference creates and synchronizes a fresh context, so no persistent conversation or hidden KV state is assumed. Explicit conversation messages carry history.

The example enables WDS_LLAMA_VULKAN_BAR and full readback verification. Verify numerical/token parity and actual unbuffered coverage on the machine before disabling verification for performance. No raw block-device access or unverified physical peer DMA claim. The existing sector planner is independent of libllama. A nonzero worker argument enables the patched idle allocation pool budget in MiB; start at 0. The pool retains allocation capacity, not loaded weights/KV, and is same-process/thread only. Idle model unload can leave bounded pool memory allocated until worker exit. Do not activate a pool on a stock build. Worker load-time statistics and storage adapter logs go to stderr/journal, not binary protocol stdout. Actual GPU buffer reuse is not yet measured in IntelligenceFS.

## Complex instructions and tools

```bash
./build/roots-think --capability intelligence.chat --request config/tool-request.example.json
```

```cpp
auto mind = roots::intelligence::resolve("intelligence.chat");
mind->stream_chat_json(R"({"instructions":"Be concise","messages":[{"role":"user","content":"Hello"}],"tools":[]})",
    [](std::string_view bytes) { std::cout << bytes << std::flush; });
```

The structured socket envelope accepts instructions, role/content messages, tool definitions (function JSON schema), tool_choice and max_tokens; assistant tool_calls and tool_call_id are retained as text metadata. Unknown fields and multimodal content are rejected, not silently discarded. The native llama adapter renders text messages with the model's built-in chat template and supplies function definitions/choice as a prompt-level tool contract. It returns streamed text, including proposed JSON tool calls; it does not execute tools, validate generated arguments, constrain tool choice, or implement the full Jinja/OpenAI tool-call parser yet. A client must validate proposed calls and append authorized results. The current fixed-port backend supports the original prompt API; structured requests require native mode. Unsupported chat templates fail explicitly.

## Optional HTTP exposure (no duplicate weights)

Native mode has no HTTP listener by default. Start the optional gateway in WSL if desired. It forwards to the same private broker and resident worker, not a second engine:

```bash
(umask 077; python3 -c 'import secrets; print(secrets.token_hex(32))' > ~/.config/roots-intelligence/http.token)
python3 src/roots-http-gateway.py --token-file ~/.config/roots-intelligence/http.token --port 18084
```

In another terminal:

```bash
curl -N http://127.0.0.1:18084/v1/intelligence \
  -H "Authorization: Bearer $(cat ~/.config/roots-intelligence/http.token)" \
  -H 'Content-Type: application/json' \
  -d '{"need":"intelligence.chat","prompt":"Hello","stream":true}'
```

Use `request` instead of `prompt` for the structured envelope. This is a small Roots-specific HTTP interface, not a full OpenAI-compatible server. It is loopback only, bearer-authenticated and single-flight. The old llama-server mode remains available if its complete HTTP API is required, but don't start a second model server merely to expose the native worker.

## Backend substitution and Android

`include/roots/model_backend.hpp` is an OS- and model-format-independent C++ contract: model spec, messages, tool definitions, streaming output and load/unload/generate. The binary worker protocol is little-endian: `<u32 opcode,u32 payload_size>` plus bounded payload. Operation 0 negotiates `roots.native.v1`; operation 1 loads context, GPU layers and length-prefixed device, weights, format, loader and backend options JSON strings; 2 unloads; 3 generates with token budget and raw prompt; 4 generates with budget, count, role/content pairs and tool JSON strings. Reply types: 0 done, 1 chunk, 2 error. Strings are UTF-8 and length-prefixed. No pointer crosses process boundaries. The portable factory is selected at build time via `ROOTS_BACKEND_SOURCE`; the catalog can also select different worker executables at runtime. Model descriptors select `format`, `loader` and provider-specific `options` independently of the pointer. The llama adapter currently accepts GGUF and `mmap`, `buffered`, `direct-io`, or the optional `nvme-vulkan` loader; it rejects unknown options. An alternate ONNX adapter may use e.g. format `onnx`, loader `ort`, and provider-specific options without changing the device protocol.

Next backend: ONNX Runtime / ONNX Runtime GenAI adapter with model-specific tokenizer, input/output/KV contract and provider selection (e.g. DirectML, CUDA, NNAPI/QNN as supported). Not every ONNX graph is generative, so future embedding, vision, speech and tensor-result operations need typed capability contracts rather than pretending every model uses chat. No ONNX dependency is added yet.

Android target: build `roots-model-backend` as a PIC library with NDK CMake and supported GGML backend (or ONNX adapter); expose a small JNI service with native handles, request cancellation and callbacks, app-private files and a Java/Kotlin lifecycle owner. Do not rely on WSL, Win32 NVMe, root, FUSE or subprocesses on Android. Keep capability protocol and storage descriptor portable; use Android/NNAPI or Vulkan device support only where qualified. JNI/AAR, Android GPU tests, ONNX adapter, full Axon/Astro admission and persistent index are planned, not implemented.

## Validation

The top-level Linux test suite includes a dependency-free native mock worker to exercise streaming, structured messages/tools, capability reuse, same-process replacement and recovery. It does not verify numerical inference, hardware storage performance or Windows/Android interop. The native engine build requires its own pinned-source compile and hardware test.

## Troubleshooting build language level

The pinned upstream b11960 llama.cpp sources require C++17 semantics for `u8` literals. IntelligenceFS now configures the upstream subdirectory with C++17 and restores C++20 for its own worker/backend targets. If upgrading from the initial native worker build, pull master and rerun the same Build-NativeWorker.ps1 command. Keep the existing source and build directories: CMake regenerates the project and recompiles affected objects; previously generated Vulkan shaders should be reusable. Do not edit upstream chat source or remove the NVMe adapter to fix C2664/C2280 char8_t errors.

## Tuned NVMe upgrade (8952f00)

The new build uses revision-specific source and binary directories (`nv-8952f00`) so the previously working NVMe executable is retained. It pulls the latest pinned adapter, including v7 allocation retirement, 8 MiB/QD8 packed-stream defaults and the guarded exact-prefix GGUF metadata/tokenizer cache. The metadata cache requires an explicit pool session and supports only the audited tokenizer types and eligible model files. These changes do not bypass disk reads or reuse old model weights. Pool size is an idle allocation budget, not the total GPU memory limit.

On Windows:

```powershell
.\scripts\Build-NativeWorker.ps1 -Backend Vulkan -Nvme
```

In WSL, preserve the current catalog and switch only the provider to the new executable and settings:

```bash
python3 scripts/update-native-nvme.py --pool-mib 4096
sudo systemctl restart roots-llmd-$(id -u)
./build/roots-think --capability intelligence.chat --prefetch
./build/roots-think 'Select ten nouns.'
```

This profile keeps GPU readback verification enabled. Once coverage and correct output have been verified on the actual GPU/model, explicitly choose the fast profile:

```bash
python3 scripts/update-native-nvme.py --pool-mib 4096 --fast
sudo systemctl restart roots-llmd-$(id -u)
./build/roots-think --capability intelligence.chat --prefetch
```

Use `--pool-mib 0` to avoid retaining idle GPU capacity; this also disables session metadata caching. Use `--chunk-kib 4096 --depth 16` for the nearly tied R: configuration. The default 8192 KiB/QD8 and all overrides are limited to 64 MiB in flight. Fast mode disables optional full GPU readback, not IO completion/bounds checks or fallback. It does not establish a physical peer DMA path. Do not claim a particular measured throughput until the new worker has been tested.

For same-process verified-first fast-reload qualification without any llama-server, build the optional upstream test executable:

```powershell
.\scripts\Build-NativeWorker.ps1 -Backend Vulkan -Nvme -ResidencyCheck
$root = Join-Path $env:LOCALAPPDATA 'Roots/intelligencefs'
python "$root/roots-nvme-8952f00/tests/vulkan-residency-check.py" --engine "$root/nv-8952f00/bin/Release/roots-vulkan-residency-check.exe" --model 'R:\models\llm\gemma-4-E4B-it-Q6_K.gguf' --device Vulkan0 --pool-mib 4096 --pool-only --fast-reloads
```

Use your actual path. Stop the IntelligenceFS broker before this independent benchmark to release VRAM. The upstream test checks unbuffered candidate coverage and repeat token parity; its result is not an IntelligenceFS end-to-end benchmark. To observe the worker itself, check `journalctl -u roots-llmd-$(id -u)` for `WDS Vulkan storage v2`, `WDS Vulkan NVMe timing`, `WDS Vulkan NVMe queue`, `WDS Vulkan metadata cache`, and `Roots native load_ms`. Calculate useful unbuffered GB/s as unbuffered_bytes / (unbuffered_ms * 1e6); distinguish this from full load time and readback time. A 4.064 GB eligible weight transfer at 4.6 GB/s is approximately 884 ms, not total time to first token. The catalog updater creates a private backup; restore it and restart the broker to revert to the old binary/profile. The worker ABI and kernel/socket interface are unchanged.

### MSBuild FileTracker FTK1011

If the nested `vulkan-shaders-gen` CMake compiler test fails with `FTK1011` on `link-cvtres.*.tlog`, use the shorter default NVMe build directory `nv-8952f00`. The prior revision-specific build directory made a reported tracking path 261 characters long on Windows. Pull and rerun the same build command; existing pinned source checkouts are reused. Leave the earlier successful worker and failed long-path build alone. For unusually long profile paths use `-Build C:\rif\nv-8952f00` (a writable directory), then pass its Linux-visible executable path to `update-native-nvme.py --worker`. No system-wide registry changes or SDK reinstall are required for this workaround. The shorter path addresses the observed likely path-length problem, not all possible FileTracker errors.

## Experimental large requests (separate worker)

`Build-NativeWorker.ps1 -Backend Vulkan -Nvme -LargeIo` builds `li2-8952f00`, leaving `nv-8952f00` and the earlier `li-8952f00` intact. A checked overlay on the pinned queue header raises only the experimental worker's packed request cap to 64 MiB and permits a selected 64/128/256 MiB in-flight bound; ordinary/private-sector defaults remain unchanged. The build runs an ordinary-file queue correctness test; physical GPU and NVMe qualification still require hardware. No other upstream revision is changed.

Use the WSL catalog updater with `--large-io --chunk-kib 32768 --depth 4 --inflight-mib 128 --pool-mib 4096` for verified-first testing. After checking all eligible bytes are unbuffered and verified, and comparing model output, add `--fast`. Restart the service after each configuration change and wait until its socket is available. Test 16 MiB/QD4/64 MiB, 32 MiB/QD2/64 MiB, 64 MiB/QD1/64 MiB, 32 MiB/QD4/128 MiB and 64 MiB/QD2/128 MiB on the same experimental binary. Log configured/effective chunk, depth, in-flight bytes, coverage, failures and native load times. Repeat each configuration in shuffled order. Restore the baseline with `python3 scripts/update-native-nvme.py --chunk-kib 16384 --depth 4 --pool-mib 4096 --fast` and restart. Larger requests may be rejected by the storage stack or perform worse; do not select a winner from an unverified or fallback run.


### Fixed 16 MiB request, expanded queue-depth sweep

The WSL broker starts a Windows native worker; systemd is not itself
the NVMe/GPU transfer implementation. In the earlier fast log the
worker actually loaded 4,064,368,808 unbuffered candidate bytes in
1034.430 ms at 16 MiB/QD4, with 245 requests, 64 MiB in flight, zero
fallback bytes and 1376.241 ms native load. Restarting the daemon
destroys the worker and its process-local allocation/metadata caches.
The 5–8 ms resident prefetches do not transfer weights.

Build the v2 experimental worker separately on Windows:

    .\scripts\Build-NativeWorker.ps1 -Backend Vulkan -Nvme -LargeIo

The catalog updater selects li2-8952f00 when --large-io is set. Supply
--worker for a custom build location. All model mappings are retained
and the previous config is backed up. In WSL compare these three
settings using the same new binary and unchanged model path:

    python3 scripts/update-native-nvme.py --large-io --chunk-kib 16384 --depth 4 --inflight-mib 64 --pool-mib 4096
    python3 scripts/update-native-nvme.py --large-io --chunk-kib 16384 --depth 8 --inflight-mib 128 --pool-mib 4096
    python3 scripts/update-native-nvme.py --large-io --chunk-kib 16384 --depth 16 --inflight-mib 256 --pool-mib 4096

Apply ONE configuration at a time, restart the service, and prefetch.
Run verified first and compare output; after hardware qualification,
repeat each with --fast, using several fresh-process runs in varied
order. The queue log must contain the requested chunk, configured and
effective depth, inflight_budget_bytes and inflight_limit_bytes; the
new peak_pending_bytes field measures the maximum actual pending
request bytes (not necessarily the upper bound). A configuration
with rejected or fallback reads is not a valid performance winner.
Use journalctl -u roots-llmd-$(id -u) -o cat -n 200 for the most
recent load. The build runs a 257 MiB ordinary-file byte equality,
depth/budget limit and failure/drain/reuse test. This is not physical
GPU qualification. No larger default or automatic tuning is imposed.
The pinned upstream residency benchmark is from the original adapter
and retains its 64 MiB qualification limit; use the updated main Roots
benchmark for expanded-budget full-engine comparisons.

## Current supported NVMe worker: 47b8a58

The ordinary `-Nvme` build now pins Roots `47b8a58d5c988e0aa2dde0a1eed989b1da9eb5ae` and produces `nv-47b8a58`, separate from all old binaries. It uses the upstream 64–256 MiB queue accounting, exact actual peak pending bytes, allocation/metadata cache and upstream ordinary-file queue acceptance. No llama-server is built. The independent `-LargeIo` build remains on its previous pinned overlay for unqualified 32/64 MiB requests; it is not required for a 256 MiB budget with 16 MiB requests.

The December 11 R: drive full-engine sweep (4,064,368,808 candidate bytes, three shuffled fast runs per verified configuration) measured 4.648 / 4.935 / 5.064 GB/s median for QD4/8/16 at 16 MiB, with server-ready medians 1797 / 1703 / 1672 ms. These are external engine measurements, not standalone worker qualification. All three profiles passed that report's checks; peak for QD16 was 5.135 GB/s. Keep portable engine defaults conservative; select a named profile explicitly. `baseline`, `balanced`, and `tuned` select 16 MiB with QD4/64, QD8/128, and QD16/256 MiB respectively. Named profiles default to a 4096 MiB idle pool; pass `--pool-mib 0` if memory pressure matters. Verified readback remains default; fast mode is explicit.

Windows: `./scripts/Build-NativeWorker.ps1 -Backend Vulkan -Nvme`. WSL: `python3 scripts/update-native-nvme.py --profile tuned`; restart the broker, wait for its socket, prefetch and compare output. After verifying full candidate coverage and actual effective depth/budget, repeat the updater with `--profile tuned --fast`. `--profile balanced --fast` is the lower-pressure alternative. The previous config backup can be copied back and the broker restarted to restore the exact old worker and settings. No broker reinstall or client rebuild is required for this queue update. Use `sudo journalctl -u roots-llmd-$(id -u) -b -o cat | python3 scripts/native-nvme-report.py` for concise per-load metrics. The report distinguishes full GPU readback from fast transfer, requires exact candidate coverage with no fallback/failures, and does not establish physical peer DMA.
