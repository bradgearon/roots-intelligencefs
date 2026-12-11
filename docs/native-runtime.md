# Native intelligence runtime

Implemented first slice: native binary worker, pluggable C++ backend, optional Windows NVMe build, private Unix socket broker, capability mapping and streaming, structured text instructions/messages/tools, optional authenticated loopback HTTP gateway. The existing llama-server modes remain optional and unchanged for ordinary prompts. No llama-server is started in native mode.

## Build a clean Windows worker

From the repository in native Windows PowerShell, using Visual Studio C++/CMake and a Vulkan SDK:

```powershell
cd U:\root-fs
.\scripts\Build-NativeWorker.ps1 -Backend Vulkan -Nvme
```

The script checks out upstream llama.cpp b11960 (`8642541b255bfb5dc39cd351a178be09013a55d6`) into an independent source tree. It obtains Roots `feature/windows-native-gds` at `d8657352b7253aefe53e48ee20995755a198830d` and applies only `Apply-LlamaVulkanBar.ps1`. This preserves the v5 sector batching, request tuning and explicit allocation pool API, without the Quest/KV/append/CUDA DirectStorage patches. Roots repository access may require your existing Git credentials; `-RootsSource` accepts a clean checkout at the exact pin. The build uses libllama and GGML, not llama-common, llama-server or HTTP. Do not mix DLLs from older builds.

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
