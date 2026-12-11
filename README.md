# Roots IntelligenceFS — experimental v0.1

A Linux/WSL2 intelligence device, model-backed read-only filesystem, and C++20 pointer library. The intelligence service delegates inference to an existing local llama-server; the GPU runtime remains in userspace. No vendor GPU dependency in the kernel module.

## Native runtime (no llama-server)

See [native worker setup and pluggable backends](docs/native-runtime.md). The new optional binary worker owns libllama directly, supports streaming and structured text/tool requests, and can build against the pinned Windows NVMe storage adapter. Fixed-port and HTTP host modes remain compatible.

## Design direction

See [intelligence addresses and storage-aware residency](docs/intelligence-addresses-and-residency.md) for the Axon/Astro integration roadmap and the minimal, dependency-free sector address planner. The portable sector planner and socket capability API are implemented; the full Roots Axon/Astro adapter remains planned.

## Architecture

```
C++ roots::llm_ptr
  |-- /dev/llm-1 --> roots_llm.ko --> /dev/llm-broker --|
  |-- Unix socket (no module required, WSL2) ------------|--> roots-llmd --> localhost llama-server

C++ roots::mapped_weights / ordinary mmap
  --> FUSE /models/default/weights.gguf or tensor-extents/*
  --> backing GGUF (Linux filesystem or WSL Windows drive)
```

The kernel transport has one client, one broker, one in-flight request; the Unix socket transport services one request at a time. The C++ callable proxy is not a raw function pointer. The mapped weight pointer is a real, read-only CPU virtual address. It is not a GPU virtual address and mapping it does not trigger inference. There is no physical peer DMA or kernel GPU memory mapping. Socket streaming is supported; the optional model host provides basic local residency management, not full Astro integration or persistent session state. Inference model selection is determined by the configured llama-server instance. The broker does not load a model from FUSE automatically.

## Build on Linux or Ubuntu WSL2

```sh
sudo apt update
sudo apt install build-essential cmake pkg-config libfuse3-dev fuse3 python3
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Use `-DROOTS_BUILD_FUSE=OFF` if you only need the C++ API and inference broker. For WSL2, `./scripts/setup-wsl.sh` checks dependencies, builds and tests. The socket requires no privileged operations. Keep sources and socket in the Linux filesystem (`~/...`), rather than `/mnt/c` or `/mnt/u`.

## Windows + WSL2: reuse your native CUDA or Vulkan llama-server

On Windows 11, use WSL2 (check `wsl -l -v` from PowerShell). In `%USERPROFILE%\.wslconfig`, merge the following into any existing `[wsl2]` section, rather than replacing unrelated settings:

```ini
[wsl2]
networkingMode=mirrored
```

Save and run `wsl --shutdown` (stops all running WSL distributions). Restart WSL. Mirrored networking permits WSL2 to reach a Windows loopback server; verify with `curl http://127.0.0.1:18081/health`. On NAT-only WSL or if mirrored networking fails, run llama-server inside WSL instead; do not expose an unauthenticated server to the LAN. See https://learn.microsoft.com/windows/wsl/networking.

On Windows, from your existing native CUDA engine directory:

```powershell
.\llama-server.exe -m 'U:\six-stars-solution-2\models\llm\gemma-4-E4B-it-Q6_K.gguf' --device CUDA0 -ngl 999 --ctx-size 2048 --parallel 1 --host 127.0.0.1 --port 18081
```

For a Vulkan engine, select `Vulkan0` instead (confirm via `--list-devices`). Keep the server running. This project does not change its loading implementation or turn the experimental Windows Vulkan BAR probe into a Linux driver.

For manual operation instead of the managed service below, inside WSL (terminal 1):

```sh
mkdir -m 700 -p "$HOME/.roots-intelligence"
python3 src/roots-llmd.py --socket "$HOME/.roots-intelligence/llm.sock" --port 18081
```

Inside WSL (terminal 2):

```sh
export ROOTS_LLM_SOCKET="$HOME/.roots-intelligence/llm.sock"
./build/roots-think 'Explain the importance of memory locality.'
```

For an independent transport test, start the broker with `--echo` instead of `--port 18081`. The output should begin with `echo: `; this is not an inference test. Stop the broker with Ctrl+C. If abruptly killed, remove the stale socket only after confirming the broker is stopped.

## Persistent Linux / WSL2 broker (recommended)

Use the managed service instead of starting Python manually. In WSL, merge `[boot]` and `systemd=true` into `/etc/wsl.conf` if systemd is not already enabled; run `wsl --shutdown` from Windows and reopen WSL once. On Linux, systemd must be PID 1.

```sh
bash scripts/setup-wsl.sh
bash scripts/install-roots-llmd-service.sh
unset ROOTS_LLM_SOCKET
./build/roots-think 'What is intelligence?'
```

The installer runs as your normal Linux user, uses sudo only for service registration, and copies the broker to your Linux home directory (so startup does not depend on a mounted Windows source drive). It preserves existing configuration on reinstall. The new client automatically discovers `/run/roots-intelligence-<UID>/llm.sock`; an explicitly set `ROOTS_LLM_SOCKET` still takes precedence. Remove old manual socket exports from your shell startup files. Stop any old manually launched broker separately.

```sh
systemctl status roots-llmd-$(id -u)
sudo journalctl -u roots-llmd-$(id -u) -f
nano ~/.config/roots-intelligence/llmd.env
sudo systemctl restart roots-llmd-$(id -u)
```

Default service settings: `ROOTS_LLM_PORT=18081`, `ROOTS_LLM_N_PREDICT=32`, `ROOTS_LLM_TIMEOUT=45`. Change the port if your intended Windows backend listens on another port. Re-run the installer after updating broker source. The service starts with the Linux distribution; it does not launch WSL at Windows login.

In fixed-port mode each inference invokes one ordinary HTTP POST to `/completion`; the broker does not start, stop or unload llama-server, and does not automatically replay failed inference requests. Backend errors are reported separately (including refusal, reset and timeout); the broker remains available for subsequent calls. If Windows llama-server exits, reproduce the request directly in Windows to diagnose it. The service does not fix a native engine crash.

To remove the service: `sudo systemctl disable --now roots-llmd-$(id -u)`, remove `/etc/systemd/system/roots-llmd-<UID>.service`, and run `sudo systemctl daemon-reload`. The user configuration and installed broker copy are retained.

## Streaming and logical intelligence handles

`roots-think` streams by default over the Unix socket, using llama-server SSE and flushing every received chunk. `--buffered` preserves the old behavior. The kernel device continues to use buffered ABI v1; its `stream()` callback receives the final result once.

```sh
./build/roots-think 'What is intelligence?'
./build/roots-think --buffered 'What is intelligence?'
./build/roots-think --capability intelligence.chat 'Hello'
./build/roots-think --capability intelligence.chat --status
./build/roots-think --capability intelligence.chat --prefetch
```

```cpp
auto mind = roots::intelligence::resolve("intelligence.chat");
mind->stream("Hello", [](std::string_view chunk) {
    std::cout << chunk << std::flush;
});
auto reply = mind->think("Hello again");
```

The callback receives transient UTF-8 byte chunks, not necessarily individual tokens or complete code points; copy if retaining them. A partial response can be followed by an exception. The broker never replays a failed request. Rebuild and re-run the service installer to update its installed copy. Old clients keep their v1 request format.

Fixed-port mode resolves only `intelligence.chat` and prefetch checks readiness without launching a process. See [optional model host](docs/model-host.md) for capability mapping, on-demand loading, reuse and replacement of stock engines.

## Mount a Windows or Linux GGUF as an intelligence filesystem

Windows fixed drives are normally exposed as `/mnt/<drive>`. If U: is not already mounted, and is accessible through DrvFs:

```sh
sudo mkdir -p /mnt/u
sudo mount -t drvfs U: /mnt/u
```

The file remains on the Windows volume. No import or full-file copy is performed. Network and removable drives may require different WSL configuration. Check `/dev/fuse` first; if missing, use a kernel with FUSE enabled.

```sh
mkdir -p "$HOME/intelligence"
./build/roots-fs /mnt/u/six-stars-solution-2/models/llm/gemma-4-E4B-it-Q6_K.gguf "$HOME/intelligence" -f
```

From another terminal:

```sh
ls "$HOME/intelligence/models/default/"
head "$HOME/intelligence/models/default/manifest.tsv"
ls "$HOME/intelligence/models/default/tensor-extents/" | head
./build/roots-think 'Hello' "$HOME/intelligence/models/default/weights.gguf"
fusermount3 -u "$HOME/intelligence"
```

The FUSE view is read-only and requires an immutable backing file for the life of the mount; do not overwrite, truncate, or replace the model while mapped. The GGUF index supports little-endian v2/v3, and the extent files include possible alignment padding (not exact quantized tensor byte sizes). Names are percent-encoded. The current FUSE path uses normal `pread` and caching, not FUSE passthrough or zero-copy GPU reads. FUSE, DrvFs and the WSL VM may introduce extra copies or overhead. For performance, the Windows server should load its original native GGUF directly.

## Real kernel device (optional, Linux and WSL2 with matching headers)

```sh
make -C /lib/modules/$(uname -r)/build M="$PWD/kernel" modules
sudo insmod kernel/roots_llm.ko
ls -l /dev/llm-1 /dev/llm-broker
```

Devices are root-only (0600) by default. To permit your current trusted account in a test VM only, explicitly assign ownership:

```sh
sudo chown "$(id -u):$(id -g)" /dev/llm-1 /dev/llm-broker
python3 src/roots-llmd.py --device /dev/llm-broker --port 18081
```

In another terminal, stop the managed socket service first if installed, then use `unset ROOTS_LLM_SOCKET; ./build/roots-think 'Hello'` to select the kernel device. After stopping both client and broker, `sudo rmmod roots_llm`.

WSL requires module headers/configuration matching the running Microsoft kernel (`uname -r`). Generic Ubuntu headers cannot be substituted. If headers or module loading are unavailable, use the userspace socket as above. For an actual custom WSL2 kernel/module VHD, follow Microsoft's https://github.com/microsoft/WSL2-Linux-Kernel and https://learn.microsoft.com/windows/wsl/wsl-config (`kernel`, `kernelModules`). Do not replace your WSL kernel merely to use this prototype. Secure Boot/module signing policies may also apply to native Linux. The module is experimental, not production hardened; test in a VM first.

## C++ API

```cpp
#include <roots/intelligence.hpp>
#include <iostream>
int main() {
    roots::llm_ptr mind; // explicit socket, managed socket, or /dev/llm-1
    std::cout << mind->think("What is an intelligence address?") << '\n';
    auto weights = mind->weights("/home/user/intelligence/models/default/weights.gguf");
    const std::byte* address = weights.data(); // valid only while weights lives
    std::cout << static_cast<const void*>(address) << '\n';
}
```

Compile `g++ -std=c++20 -pthread -Iinclude example.cpp -o example`. The socket can also be selected explicitly with `roots::llm_ptr("unix:/home/user/.roots-intelligence/llm.sock")`. All I/O failures throw exceptions. Explicit endpoints are never silently switched; with no explicit endpoint, the managed socket is preferred over the kernel device when present. Maximum request and buffered reply size is 64 KiB; broker inference defaults to 256 output tokens, adjustable with `--n-predict`. The socket client uses a 300-second per-operation timeout. Streaming has no aggregate 64 KiB reply cap; each frame is bounded to 64 KiB. The kernel path is blocking and relies on the broker to respond or close. These interfaces are local, single-flight and not a multi-tenant security boundary.

## Validation and roadmap

- Unit test: synthetic GGUF index, invalid header rejection, CPU mmap and ABI size.
- Socket integration: UTF-8, large payload and oversized response error.
- HTTP backend integration: successful completion, reset, subsequent recovery and one request per invocation.
- CI: userspace including FUSE compile, tests and kernel compilation; see GitHub Actions for actual status.
- Hardware work remaining: actual WSL2, FUSE mount, module insertion, inference against the Windows GPU, actual NVMe/GPU memory transfer and performance. The kernel module was compiled against Linux 6.12 headers, not a WSL-specific kernel. The local build environment lacked libfuse3 and /dev/fuse, so the FUSE executable was not built or mounted here.
- Next: multi-session device ABI, GGUF-aware aligned extent planning, asynchronous GPU-residency backend, persistent context handles and platform-specific storage transports. Keep GPU-visible proof separate from native peer-DMA proof.

Native Windows kernel drivers / WinFsp are not part of this release; WSL2 is the Windows client environment. The Windows native llama-server can remain the execution backend.

Userspace code is MIT; kernel module is GPL-2.0, and the UAPI uses GPL-2.0 WITH Linux-syscall-note. See LICENSE and kernel/COPYING.
