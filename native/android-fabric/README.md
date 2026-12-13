# Roots Android Native Fabric — phase 1
Copyright (c) 2026 We Develop Software LLC. All rights reserved.

An independent NDK C ABI and Vulkan compute execution slice, designed to be
merged with the newer memory-fabric-native tree after it is published.
No change to Roots' Android PLaMo/JNI path yet. No model download or root
permission required.

## Implemented
* Explicit CPU reference or Vulkan 1.1 compute backend; no silent fallback.
* Context-local persistent F32 tensor objects, bounded instruction chains,
  retained program references, logical map/unmap leases, status codes.
* Vulkan storage memory is mapped once and selected for CPU/GPU accessibility;
  prefers device-local memory, handles noncoherent cache management.
* One fused elementwise dispatch (ADD/MUL/RELU) per execution, reusable
  recorded command buffer, descriptor sets and instruction storage.
  This is a GPU instruction interpreter, not specialized SPIR-V JIT.
* Blocking fence, host/compute barriers, numerical and lifecycle check.
* Actual small AHardwareBuffer BLOB allocation probe and independent Vulkan
  external-buffer import capability probe. These do NOT establish import
  correctness or zero-copy interoperability.
* Counters distinguish logical operations and actual dispatches; zero runtime
  explicit payload copies is not a physical DMA or DRAM bandwidth measurement.

## Build
Host reference:
```sh
cmake -S native/android-fabric -B build/ranf-host -DCMAKE_BUILD_TYPE=Release
cmake --build build/ranf-host --config Release
ctest --test-dir build/ranf-host -C Release --output-on-failure
```

Android ARM64 (PowerShell; set NDK to your installed version, glslc to host SDK):
```powershell
$ndk = "G:\sdk\ndk\<installed-version>"
$glslc = "$env:VULKAN_SDK\Bin\glslc.exe"
cmake -S native/android-fabric -B build/ranf-android -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ndk\build\cmake\android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DRANF_GLSLC="$glslc" -DCMAKE_BUILD_TYPE=Release
cmake --build build/ranf-android
adb shell mkdir -p /data/local/tmp/ranf
adb push build/ranf-android/libroots_android_fabric.so /data/local/tmp/ranf/
adb push build/ranf-android/ranf-check /data/local/tmp/ranf/
adb shell chmod 755 /data/local/tmp/ranf/ranf-check
adb shell "cd /data/local/tmp/ranf && LD_LIBRARY_PATH=. ./ranf-check cpu"
adb shell "cd /data/local/tmp/ranf && LD_LIBRARY_PATH=. ./ranf-check vulkan"
```

API calls on a context are serialized by the caller. No map can overlap
execution of that buffer; initialize a new allocation via map/unmap before
execution. The same context owns all handles; never use a handle from another
context. Run on a worker thread, not the Android UI thread.
On device loss/submit failure, destroy the context after closing mappings.
The first test iteration is warm-up; elapsed time is wall time, not GPU timestamp.
The small test is not a PLaMo inference benchmark.

## Next integration gates
1. Import/export AHardwareBuffer BLOB and image resources with explicit foreign
   queue ownership, acquire/release fences and mapped/cache visibility tests.
   DMA-BUF direct heap access is not a requirement for ordinary apps.
2. Port the published Roots assembly IR and subgraph compiler; specialize
   shader chains, add asynchronous fences, pooled storage and memory budgets.
3. Add Q4_0 quantized GEMV/GEMM, RMSNorm, RoPE, attention/KV cache and remaining
   model-specific operations; verify against ggml before offloading a model.
4. Attach to llama.cpp b11960 as a backend rather than replacing GGUF parsing,
   PLaMo PFML3 tokenizer/template, sampling or model graph initially. Do not
   route unsupported ops through hidden copies.
5. Add JNI, Android app packaging and adaptive CPU/GPU scheduling with
   thermal and energy measurements. Compare same verified 0.8B Q4_0 model,
   same prompts/outputs/context/thread counts; include CPU KleidiAI and Vulkan
   baselines, TTFT, prefill and decode throughput, latency p50/p95, peak PSS,
   energy and sustained performance. No throughput improvement established yet.

## Scope and validation
Source prototype; Android NDK build and hardware execution must be qualified
before enabling the backend in Roots. It is not a complete portable assembly
runtime, DMA driver, NPU backend, or PLaMo inference engine.
