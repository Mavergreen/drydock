/*
 * tests/objc/x86_rel_test.c -- every relative control transfer the decoder takes is one the tail walk follows.
 *
 * spec: src/objc/x86.c objc_x86_rel_transfer -- over every opcode of maps 0 and 1, with every ModRM byte after it and
 *       each prefix below, exactly Intel SDM vol. 2's relative transfers (call rel32, jmp rel8/rel32, jcc, jrcxz,
 *       loop/loope/loopne, xbegin) are classified, each with its target; macho-reader.c's prefix scan and refs use it.
 * spec: src/objc/tail-taint.c step -- each of them, taken out of the function with a lea'd address live, is let out
 *       there as a call or an exit.
 */
#include "tail-taint.h"
#include "x86.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* The SDM's kind for opcode op of map (0, or 1 for 0F) with ModRM byte m after it; *rel its offset's width. */
static int sdm(int map, int op, int m, int *rel) {
    *rel = 1;
    if (map == 0 && ((op >= 0x70 && op <= 0x7F) || (op >= 0xE0 && op <= 0xE3))) return OBJC_REL_COND;
    if (map == 0 && op == 0xEB) return OBJC_REL_JMP;
    *rel = 4;
    if (map == 0 && op == 0xE9) return OBJC_REL_JMP;
    if (map == 0 && op == 0xE8) return OBJC_REL_CALL;
    if (map == 1 && op >= 0x80 && op <= 0x8F) return OBJC_REL_COND;
    if (map == 0 && op == 0xC7 && m == 0xF8) return OBJC_REL_COND;   /* xbegin */
    return OBJC_REL_NONE;
}

int main(void) {
    static const uint8_t PFX[][2] = { { 0 }, { 1, 0x66 }, { 1, 0x48 }, { 1, 0x41 }, { 1, 0x67 }, { 1, 0xF2 }, { 1, 0xF3 } };
    static const char *const KIND[] = { "none", "call", "jmp", "cond" };
    int seen[4] = { 0 };
    size_t p;
    int map, op, m;
    for (p = 0; p < sizeof PFX / sizeof *PFX; p++)
        for (map = 0; map <= 1; map++)
            for (op = 0; op < 256; op++)
                for (m = 0; m < 256; m++) {
                    uint8_t c[16] = { 0 };
                    int n = 0, want, rel, got, body;
                    ObjcIns x;
                    uint64_t t = 0, ip = 0x10000, tw;
                    if (PFX[p][0]) c[n++] = PFX[p][1];
                    if (map) c[n++] = 0x0F;
                    if (!map && (op == 0x0F || op == 0x66 || op == 0x67 || (op >= 0x40 && op <= 0x4F) || op == 0xF2 ||
                                 op == 0xF3 || op == 0xF0 || op == 0x2E || op == 0x36 || op == 0x3E || op == 0x26 ||
                                 op == 0x64 || op == 0x65 || op == 0xC4 || op == 0xC5 || op == 0x62))
                        continue;   /* a prefix or an escape, not an opcode */
                    body = n;
                    c[n++] = (uint8_t)op; c[n++] = (uint8_t)m; c[n++] = 0x9A; c[n++] = 0xFF; c[n++] = 0xFF; c[n++] = 0xFF;
                    if (objc_x86_decode(c, sizeof c, ip, &x)) continue;
                    want = sdm(map, op, m, &rel);
                    got = objc_x86_rel_transfer(&x, &t);
                    CHECK(got == want, "%s%02x %02x after prefix %02x: %s, want %s", map ? "0F " : "", op, m, PFX[p][1],
                          KIND[got], KIND[want]);
                    if (!want || got != want) continue;
                    seen[want] = 1;
                    /* rel8 is the byte after the opcode; rel32 the four after it, or after xbegin's F8. */
                    if (rel == 1) tw = ip + (uint64_t)body + 2 + (uint64_t)(int64_t)(int8_t)m;
                    else {
                        int32_t d, w = op == 0xC7 ? 2 : 1;
                        memcpy(&d, c + body + w, 4);
                        tw = ip + (uint64_t)(body + w + 4) + (uint64_t)(int64_t)d;
                    }
                    CHECK(x.len == body + (rel == 1 ? 2 : op == 0xC7 ? 6 : 5), "%s%02x %02x after prefix %02x: length %d",
                          map ? "0F " : "", op, m, PFX[p][1], x.len);
                    CHECK(t == tw, "%s%02x %02x after prefix %02x: target 0x%llx, want 0x%llx", map ? "0F " : "", op, m,
                          PFX[p][1], (unsigned long long)t, (unsigned long long)tw);
                }
    CHECK(seen[OBJC_REL_CALL] && seen[OBJC_REL_JMP] && seen[OBJC_REL_COND], "no transfer of some kind was decoded");

    /* lea rax, [the tail]; the transfer, out of the function; ret; then the tail. */
    for (map = 0; map <= 1; map++)
        for (op = 0; op < 256; op++) {
            int rel, want = sdm(map, op, 0xF8, &rel), n = 7, rule;
            uint8_t c[64] = { 0x48, 0x8D, 0x05 };
            uint64_t fn = 0x10000, start, sink = 0;
            int32_t d;
            const char *name;
            if (!want) continue;
            if (map) c[n++] = 0x0F;
            c[n++] = (uint8_t)op;
            if (map == 0 && op == 0xC7) c[n++] = 0xF8;
            if (rel == 1) c[n++] = 0x80;
            else { d = -0x1000; memcpy(c + n, &d, 4); n += 4; }
            c[n++] = 0xC3;
            start = fn + (uint64_t)n;
            d = (int32_t)(n - 7); memcpy(c + 3, &d, 4);
            rule = objc_tail_taint(c, fn, start, start + 16, 0, &sink);
            name = objc_tail_taint_rule(rule);
            CHECK(name && !strcmp(name, want == OBJC_REL_CALL ? "call" : "exit") && sink == fn + 7,
                  "%s%02x: the walk lets the address out by '%s' at +0x%llx, want %s at +7", map ? "0F " : "", op,
                  name ? name : "(none)", (unsigned long long)(sink - fn), want == OBJC_REL_CALL ? "call" : "exit");
        }
    if (fails) return 1;
    printf("PASS: x86_rel_test\n");
    return 0;
}
