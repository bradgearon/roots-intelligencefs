// Copyright (c) 2026 We Develop Software LLC. All rights reserved.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct ranf_context ranf_context;
typedef uint64_t ranf_handle;
enum { RANF_OK=0, RANF_INVALID=1, RANF_UNSUPPORTED=2, RANF_NO_MEMORY=3,
       RANF_BUSY=4, RANF_DEVICE_ERROR=5 };
enum { RANF_CPU=1, RANF_VULKAN=2 };
enum { RANF_ADD=1, RANF_MUL=2, RANF_RELU=3 };
typedef struct ranf_op { uint32_t opcode; float value; } ranf_op;
typedef struct ranf_caps {
    uint32_t backend;
    uint32_t ahb_blob_allocatable; // Probe only; does not assert successful Vulkan import.
    uint32_t ahb_import_advertised;
    uint32_t reserved;
    uint64_t max_buffer_bytes;
    char device[256];
} ranf_caps;
typedef struct ranf_stats {
    uint64_t elements;
    uint64_t logical_ops;
    uint64_t dispatches;
    uint64_t explicit_payload_copy_bytes; // Runtime-issued copies during execute only.
    double execute_ms; // Wall time, including queue submit and fence wait.
} ranf_stats;
// ABI v1. All calls on a context must be externally serialized.
// Context-local handles; zero is invalid. Destroy only after all mappings are closed.
uint32_t ranf_abi_version(void);
int ranf_create(uint32_t backend, ranf_context** out);
int ranf_destroy(ranf_context* ctx);
int ranf_get_caps(ranf_context* ctx, ranf_caps* out);
int ranf_alloc(ranf_context* ctx, uint32_t elements, ranf_handle* out);
int ranf_release(ranf_context* ctx, ranf_handle buffer);
int ranf_map(ranf_context* ctx, ranf_handle buffer, float** out);
int ranf_unmap(ranf_context* ctx, ranf_handle buffer);
// Compiles a bounded in-place F32 elementwise chain. Program retains the buffer.
int ranf_compile(ranf_context* ctx, ranf_handle buffer, const ranf_op* ops,
                 uint32_t op_count, ranf_handle* out);
int ranf_execute(ranf_context* ctx, ranf_handle program, ranf_stats* out);
int ranf_release_program(ranf_context* ctx, ranf_handle program);
#ifdef __cplusplus
}
#endif
