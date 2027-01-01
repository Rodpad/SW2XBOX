#pragma once
/* SW2XBOX: no prctl on Horizon; the calls hakuX makes are hints. */
#define PR_SET_TIMERSLACK 29
#define PR_SET_NAME 15
static inline int prctl(int op, ...) { (void)op; return 0; }
