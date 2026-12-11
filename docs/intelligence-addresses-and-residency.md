# Intelligence addresses and storage-aware residency

Status: the dependency-free sector planner, socket capability operations, streaming and optional standalone local model host are implemented; full Roots integration remains proposed. The existing working socket broker and stock llama-server remain the baseline. Nothing in this plan requires patching llama.cpp to resolve an intelligence desire.

## 1. Goal and non-goals

An intelligence pointer is a stable capability handle, not a process address. Creating one should be cheap and work even if the model is not resident. A call expresses an Axon desire; the Windows Roots host resolves, admits, loads, reuses or replaces the model and executes the operation. The logical address survives residency changes. Model weights can be shared; mutable session state must be isolated.

Non-goals: a second engine runtime, mandatory Vulkan/CUDA libraries in IntelligenceFS, raw NVMe access from WSL, persistent virtual addresses, or assuming a mapped pointer establishes physical PCIe peer DMA.

## 2. Proposed public API

```cpp
auto mind = roots::intelligence::resolve("intelligence.chat");
mind.prefetch();                    // currently synchronous readiness/load
auto answer = mind->think("What is intelligence?");
auto state = mind.residency_status();
```

Implemented socket operations: resolve, think, stream, prefetch and residency_status. Retain/release, location, model_identity and storage_extents remain proposals. A preferred model, local/remote permission and deadline are policy constraints, not raw paths or IP addresses. Exact identity/session requirements must fail rather than silently substitute an incompatible model.

## 3. Integration with Roots (Windows host owns execution)

```text
C++ handle -> Linux socket / optional kernel device
          -> broker -> authenticated Roots host adapter
          -> AxonDesire -> IntelligenceMappings -> Astro admission
          -> residency lease -> selected engine -> result
```

Reuse the existing [AxonDesire](https://github.com/bradgearon/roots/blob/59dcd07f58b92d826781a38f411ebf9c1a2faff1/src/Wds.Roots.Api/Lotus/AxonDesire.cs), [IntelligenceMappings](https://github.com/bradgearon/roots/blob/59dcd07f58b92d826781a38f411ebf9c1a2faff1/src/Wds.Roots.Api/Lotus/IntelligenceMappings.cs), [Astro residency settings](https://github.com/bradgearon/roots/blob/59dcd07f58b92d826781a38f411ebf9c1a2faff1/src/Wds.Roots.Api/Lotus/AstroResidencyPolicy.cs), and cache compatibility policy. The current mapping defaults chat to Six Stars resident; do not assume all needs select the native KV backend.

Resolve capability name and target identity through the trusted host: AxonDesire.Target requires a nonempty digest, not the string `intelligence.chat`. Use a versioned local request envelope carrying need, operation, request ID, deadline, session ID and model constraints. Host resolves the actual digest and authorizes the operation; never allow untrusted callers to supply executable/model paths, arbitrary endpoints or eviction commands. Preserve the v1 text-only transport; negotiate a new protocol version for structured operations rather than ambiguously reinterpreting existing prompt bytes. Initially use the private Unix socket and an authenticated loopback bridge; existing kernel ABI remains unchanged until required. Remote routing is opt-in through authenticated Axons, not a new public port.

### Residency state machine

| State | Action |
|---|---|
| unresolved | Resolve need and model identity |
| cold / NVMe | Admit resources; launch stock server if necessary |
| loading | Join a single flight per exact model/backend/device identity |
| ready | Acquire a bounded lease and execute |
| CPU-resident | Select supported CPU execution or transfer to GPU |
| incompatible resident model | Wait for active leases; replace only by policy |
| insufficient VRAM | Respect Astro gaming/headroom policy; queue, evict idle or route if permitted |
| remote available | Resolve trusted mesh provider if allowed |
| failed / process exited | Invalidate generation, surface error, allow a later request to recover |

Model residency identity includes weight digest, engine/backend build, device identity and allocation generation. State compatibility additionally includes cache format, architecture, context configuration and session. Keep Gemma 4's mixed sliding/global attention and shared KV layers on exact-slot-compatible paths; do not infer sparse page compatibility. Never reuse addresses or contexts after a crash or incompatible replacement. No automatic replay of ambiguous inference failures.

## 4. Address layers

| Layer | Meaning | Lifetime |
|---|---|---|
| capability address | Logical need and authorized target | Stable across placement |
| storage identity | Verified immutable file/shard and content digest, device identity as available | Revalidate on reopen |
| tensor extent | File offset, length, type, alignment | Valid for matching file/index |
| transfer slot | Sector-rounded file range, valid bytes, allocation-relative offset | Per load plan |
| allocation handle | Backend-owned opaque ID plus generation, bounds | Until owner releases allocation |
| CPU/GPU pointer | Process-local mapped address or device virtual address | Only within live owner process |

Existing GGUF index provides stored extents, which include possible padding. Use exact GGML tensor sizes from a trusted engine adapter before binding actual weights; do not treat stored extent length as exact tensor bytes. A persistent index can contain digest, shard ID, size, offsets and type/shape, but never a pointer. Validate file identity and size against the same open handle before use; invalidate changed files and sector geometry. Resolve storage device and sector information on Windows for U:; WSL DrvFs does not expose that Windows physical NVMe as a native Linux device. Do not use physical LBAs to bypass the mounted filesystem.

## 5. Minimal extraction from the Vulkan experiment

Source reviewed at Roots commit `59dcd07f58b92d826781a38f411ebf9c1a2faff1`:

- [wds-sector-layout.h](https://github.com/bradgearon/roots/blob/59dcd07f58b92d826781a38f411ebf9c1a2faff1/native/llama-vulkan-bar/wds-sector-layout.h): pure power-of-two, checked addition, alignment, sector slot planning and optional adjacent packing. The first slice implements checked single-slot arithmetic independently in the MIT IntelligenceFS header; no GGML or Vulkan dependency. Adjacent packing is deferred until common owner/shard and identical file-to-destination mapping can be verified.
- [wds-vulkan-bar-loader.cpp](https://github.com/bradgearon/roots/blob/59dcd07f58b92d826781a38f411ebf9c1a2faff1/native/llama-vulkan-bar/wds-vulkan-bar-loader.cpp): optional native Windows geometry discovery. Reopen the original file with no-buffering/overlapped flags, compare identity, query FileStorageInfo and FileAlignmentInfo, and reject unsupported alignment. Volume/disk IOCTLs qualify single-disk NVMe; they are not the data transfer itself. Extract only the necessary read-only geometry and identity helper if needed.
- [wds-vulkan-bar-backend.inc](https://github.com/bradgearon/roots/blob/59dcd07f58b92d826781a38f411ebf9c1a2faff1/native/llama-vulkan-bar/wds-vulkan-bar-backend.inc): private GGML Vulkan hook exposes an actual owned host-visible, coherent, device-local mapping with size and bounds checks. This is not a general Vulkan API address resolver. Keep inside an optional engine adapter; never use synthetic GGML tensor addresses or transport a raw address over a socket.
- [wds-overlapped-read.h](https://github.com/bradgearon/roots/blob/59dcd07f58b92d826781a38f411ebf9c1a2faff1/native/windows-nvme-bar/wds-overlapped-read.h): optional Windows-only bounded queue for transferring into caller-owned destinations, without mandatory application staging. Do not duplicate it in the core. Cancel and drain all I/O before releasing or publishing memory.

Core stays header-only for address arithmetic, with constant-time operations, no heap allocation, no threads, no GPU initialization, and no new runtime dependency. Stock inference remains ordinary file loading. Windows-specific helpers can be compiled into a small optional native module; do not link the complete Vulkan loader or CUDA runtime into the broker or client. Any later adapter reuse must preserve ownership/licensing of source.

### First lightweight code slice

`roots::storage::plan` takes file extent, actual file size, sector size, backend alignment, allocation cursor and capacity. It returns checked file start, prefix, reserved bytes, valid bytes, destination offset, tensor offset and end, or rejects the plan. No I/O, pointer dereference, allocation or engine modification. It handles alignment incompatibility, EOF and integer overflow. A partial final sector needs a verified safe tail/fallback, not an unqualified overread. The actual mapped base must satisfy the declared alignment and capacity.

```cpp
#include <roots/storage_address.hpp>
roots::storage::sector_slot slot{};
bool compatible = roots::storage::plan({4224, 8000}, 16384, 4096,
                                        128, 0, 16384, slot);
// A plan only; no model is loaded and no GPU address is returned.
```

## 6. Implementation sequence and acceptance

1. **Address primitives (first slice):** portable checked sector planner, compile-time and runtime tests. No changes to live inference.
2. **Capability pointer and broker contract:** implemented Unix-socket operation codes for resolve/prefetch/think/status and streaming with v1 preserved. Unique request/session IDs, explicit deadline and full Roots authorization remain future work.
3. **Roots host adapter:** standalone authenticated loopback prototype now starts/reuses/replaces stock models with a per-request lease and idle retention. Actual Roots mappings/desires and Astro admission integration remain future work; never kill unrelated processes. Validate repeated requests, concurrent load coalescing, model replacement, failure recovery and explicit remote policy.
4. **Persistent GGUF index:** content identity and exact/extent size distinction, atomic rebuild, validated reopen; measure overhead versus ordinary GGUF parse.
5. **Optional Windows geometry/transfer module:** normal file handles, aligned sector plans, bounded queues and fallback. Use the existing working stock CUDA/Vulkan backend unless adapter qualification passes.
6. **Optional GPU allocation adapter:** actual engine-owned mapping, per-generation opaque handles, exclusive load scope, byte readback and synchronization. Benchmark ordinary mmap vs buffered mapped reads vs unbuffered mapped reads with cold/warm cache clearly distinguished.
7. **Predictive residency:** explicit prefetch plus Astro policy, bounded idle retention, gaming pressure, no speculative model load for merely constructing a handle by default.

Acceptance: stock engine inference still works; existing tests unchanged; no mandatory Vulkan/CUDA dependency; no changes to the Linux kernel driver for first phases; failed backend request does not kill broker; no raw pointers or unverified storage paths cross process boundaries. Measure end-to-end cold time-to-ready and first-token latency, not just I/O throughput. Prior 2.59 GB/s probe and GPU readback are experimental evidence, not proof of physical direct NVMe-to-GPU DMA. Do not enable the modified engine by default while its request-triggered exit remains unresolved.
