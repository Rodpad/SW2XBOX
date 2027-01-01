#pragma once
/* SW2XBOX: Android system properties (debug switches): none on Horizon. */
#define PROP_VALUE_MAX 92
#include <stdlib.h>
#include <string.h>
/* SW2XBOX: Android's debug properties come from the environment, dots as
 * underscores (debug.hakux.apuspin: debug_hakux_apuspin; the agent's "env"). */
static inline int __system_property_get(const char *name, char *value)
{
    char key[96];
    size_t n = strlen(name);
    if (n >= sizeof(key)) {
        value[0] = 0;
        return 0;
    }
    for (size_t i = 0; i <= n; i++) {
        key[i] = name[i] == '.' ? '_' : name[i];
    }
    const char *e = getenv(key);
    if (!e) {
        value[0] = 0;
        return 0;
    }
    strncpy(value, e, 91);
    value[91] = 0;
    return (int)strlen(value);
}
