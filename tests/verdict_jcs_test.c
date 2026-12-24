/*
 * tests/verdict_jcs_test.c -- src/verdict/jcs.c, RFC 8785 canonical JSON: escapes, key order, integers,
 * bytes that are not UTF-8, and no trailing newline.
 */
#include "verdict/jcs.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;

static void expect(const char *name, jcs *v, const char *want, size_t wantn) {
    uint8_t *out = NULL;
    size_t n = 0;
    if (!v) { printf("FAIL %s: no value\n", name); fails++; return; }
    if (jcs_write(v, &out, &n) != 0) { printf("FAIL %s: jcs_write failed\n", name); fails++; jcs_free(v); return; }
    if (n != wantn || memcmp(out, want, n) != 0) {
        printf("FAIL %s: got [%.*s] (%zu bytes), wanted [%.*s] (%zu bytes)\n", name, (int)n, (const char *)out, n,
               (int)wantn, want, wantn);
        fails++;
    } else
        printf("PASS %s: %.*s\n", name, (int)n, (const char *)out);
    free(out);
    jcs_free(v);
}
#define EXPECT(name, v, lit) expect(name, v, lit, sizeof lit - 1)

int main(void) {
    /* RFC 8785 3.2.2.2's sample string, as the bytes JSON.parse gives for it. */
    static const char rfc[] = "\xe2\x82\xac$\x0f\nA'B\"\\\\\"/";
    EXPECT("rfc8785_3.2.2.2", jcs_str(rfc, sizeof rfc - 1), "\"\xe2\x82\xac$\\u000f\\nA'B\\\"\\\\\\\\\\\"/\"");

    jcs *o = jcs_obj(), *a = jcs_arr();
    jcs_push(a, jcs_bool(1));
    jcs_push(a, jcs_null());
    jcs_push(a, jcs_str("x", 1));
    jcs_set(o, "b", jcs_int(1));
    jcs_set(o, "a", a);
    EXPECT("keys_sorted", o, "{\"a\":[true,null,\"x\"],\"b\":1}");

    EXPECT("int64_min", jcs_int(INT64_MIN), "-9223372036854775808");
    EXPECT("zero", jcs_int(0), "0");
    EXPECT("int64_max", jcs_int(INT64_MAX), "9223372036854775807");

    EXPECT("not_utf8_byte_is_fffd", jcs_str("a\xff" "b", 3), "\"a\xef\xbf\xbd" "b\"");
    EXPECT("overlong_each_byte_fffd", jcs_str("\xc0\xaf", 2), "\"\xef\xbf\xbd\xef\xbf\xbd\"");
    EXPECT("surrogate_each_byte_fffd", jcs_str("\xed\xa0\x80", 3), "\"\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\"");
    EXPECT("truncated_sequence", jcs_str("\xe2\x82", 2), "\"\xef\xbf\xbd\xef\xbf\xbd\"");
    EXPECT("four_byte_kept", jcs_str("\xf0\x9f\x98\x80", 4), "\"\xf0\x9f\x98\x80\"");
    EXPECT("past_10ffff", jcs_str("\xf4\x90\x80\x80", 4), "\"\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\"");
    EXPECT("controls", jcs_str("\b\f\t\r\x01\x1f\x7f", 7), "\"\\b\\f\\t\\r\\u0001\\u001f\x7f\"");
    EXPECT("nul_byte", jcs_str("a\0b", 3), "\"a\\u0000b\"");
    EXPECT("empty_object", jcs_obj(), "{}");
    EXPECT("empty_array", jcs_arr(), "[]");

    jcs *nest = jcs_obj(), *inner = jcs_obj();
    jcs_set(inner, "z", jcs_bool(0));
    jcs_set(inner, "Z", jcs_str("", 0));
    jcs_set(nest, "inner", inner);
    jcs_set(nest, "a_b", jcs_null());
    jcs_set(nest, "a", jcs_int(-1));
    EXPECT("nested_bytewise", nest, "{\"a\":-1,\"a_b\":null,\"inner\":{\"Z\":\"\",\"z\":false}}");

    jcs *bad = jcs_obj(), *v = jcs_int(1);
    if (jcs_set(bad, "\xc3\xa9", v) == -1) printf("PASS non_ascii_key_refused\n");
    else { printf("FAIL non_ascii_key_refused: accepted\n"); fails++; }
    if (jcs_set(bad, "k", jcs_int(1)) == 0 && jcs_set(bad, "k", jcs_int(2)) == -1) printf("PASS duplicate_key_refused\n");
    else { printf("FAIL duplicate_key_refused\n"); fails++; }
    EXPECT("refused_keys_left_out", bad, "{\"k\":1}");

    if (fails) { printf("verdict_jcs_test: %d failure(s)\n", fails); return 1; }
    printf("PASS verdict_jcs_test\n");
    return 0;
}
