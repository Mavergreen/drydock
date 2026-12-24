/* jcs.h -- RFC 8785: object keys (ASCII only, asserted) sorted bytewise, strings escaped per §3.2.2.2, integers
 * only, no whitespace, no trailing newline. */
#ifndef DRYDOCK_VERDICT_JCS_H
#define DRYDOCK_VERDICT_JCS_H

#include <stddef.h>
#include <stdint.h>

typedef struct jcs jcs;
jcs *jcs_obj(void), *jcs_arr(void), *jcs_str(const char *s, size_t n), *jcs_int(int64_t v), *jcs_bool(int b), *jcs_null(void);
int  jcs_set(jcs *obj, const char *key, jcs *v);   /* takes v; 0, or -1 (out of memory, a key not ASCII, or set twice) */
int  jcs_push(jcs *arr, jcs *v);                   /* takes v; 0 or -1 */
int  jcs_write(const jcs *v, uint8_t **out, size_t *n);
void jcs_free(jcs *v);
/* jcs_str of bytes that are not UTF-8 writes each bad byte as U+FFFD. */
int  jcs_utf8_valid(const char *s, size_t n);     /* 1 when s[0..n) is UTF-8 throughout */

#endif
