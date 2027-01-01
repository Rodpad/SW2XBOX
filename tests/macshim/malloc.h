/* macOS has no memalign: the Horizon code's one use of it */
#pragma once
#include <stdlib.h>
static inline void *memalign(size_t a, size_t n)
{
    void *p = NULL;
    return posix_memalign(&p, a, n) ? NULL : p;
}
