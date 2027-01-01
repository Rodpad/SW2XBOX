#pragma once
#include <ucontext.h>
struct _aarch64_ctx { uint32_t magic, size; };
struct fpsimd_context { struct _aarch64_ctx head; uint32_t fpsr, fpcr; __uint128_t vregs[32]; };
#define FPSIMD_MAGIC 0x46508001
#define ESR_MAGIC 0x45535201
struct esr_context { struct _aarch64_ctx head; uint64_t esr; };
