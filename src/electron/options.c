#include "electron/options.h"
#include <string.h>

eo_slot eo_lookup(const eo_key *keys, size_t n, int truncated, const char *name)
{
    eo_slot result = {EO_MISSING, 0, 0};
    if (truncated || (!keys && n) || !name)
        return (eo_slot){EO_UNRESOLVED, 0, 1};

    const size_t len = strlen(name);
    for (size_t i = 0; i < n; ++i) {
        if (!keys[i].bytes) {
            result = (eo_slot){EO_UNRESOLVED, 0, 1};
        } else if (keys[i].length == len && !memcmp(keys[i].bytes, name, len)) {
            result.state = EO_WRITTEN;
            result.index = i;
        }
    }
    return result;
}

size_t eo_writes(const eo_choice *choices, size_t n, int truncated, const char *name,
                 eo_write *out, size_t capacity)
{
    if (truncated || (!choices && n) || !name || !out || !capacity) return 0;
    size_t total = 1;
    for (size_t i = 0; i < n; i++) {
        const eo_choice *c = &choices[i];
        if (!c->branches || !c->count || c->count > EO_MAX_COMBINATIONS / total) return 0;
        total *= c->count;
        if (total > capacity) return 0;
        for (size_t b = 0; b < c->count; b++)
            if (c->branches[b].count && !c->branches[b].keys) return 0;
    }

    for (size_t r = 0; r < total; r++)
        out[r] = (eo_write){EO_MISSING, 0, 0, 0, 0};

    size_t stride = total;
    for (size_t i = 0; i < n; i++) {
        const eo_choice *c = &choices[i];
        stride /= c->count;
        for (size_t b = 0; b < c->count; b++) {
            const eo_branch *branch = &c->branches[b];
            eo_slot s = eo_lookup(branch->keys, branch->count, 0, name);
            if (s.state == EO_MISSING) continue;
            for (size_t base = b * stride; base < total; base += c->count * stride) {
                for (size_t r = base; r < base + stride; r++) {
                    int unknown = out[r].unknown_keys || s.unknown_keys;
                    out[r] = (eo_write){s.state, unknown, i, b, s.index};
                }
            }
        }
    }
    return total;
}
