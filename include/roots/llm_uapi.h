/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef ROOTS_LLM_UAPI_H
#define ROOTS_LLM_UAPI_H
#include <linux/types.h>
#define ROOTS_LLM_ABI 1U
#define ROOTS_LLM_MAX_PAYLOAD 65536U
/* One native-endian frame per broker read/write. No pointers in the ABI. */
struct roots_llm_frame {
    __u64 id;
    __u32 size;
    __s32 status; /* 0 or negative Linux errno; requests always 0 */
};
#endif
