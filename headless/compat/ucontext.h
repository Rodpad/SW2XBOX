#pragma once
/* SW2XBOX: no signals on Horizon; these types only let the (unused) fault paths compile. */
#include <stdint.h>
#include <signal.h>
struct sigcontext { uint64_t fault_address; uint64_t regs[31]; uint64_t sp, pc, pstate; uint8_t __reserved[4096]; };
typedef struct { void *ss_sp; int ss_flags; size_t ss_size; } sw2_stack_t;
typedef struct sw2_ucontext { unsigned long uc_flags; struct sw2_ucontext *uc_link; sw2_stack_t uc_stack; sigset_t uc_sigmask; struct sigcontext uc_mcontext; } ucontext_t;
