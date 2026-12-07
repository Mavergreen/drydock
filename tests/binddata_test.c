/* binddata_test.c -- src/binddata.c against hand-built streams and against
 * tests/fixture.macho (argv[1]). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mach-o/loader.h>

#include "binddata.h"
#include "weakdef.h"
#include "image.h"
#include "rewrite.h"
#include "linkedit_fixture.h"

static int fails;

#define CHECK(cond, msg, ...) do { if (!(cond)) { \
    printf("FAIL: " msg "\n", ##__VA_ARGS__); fails++; } } while (0)

static const uint8_t announcements[] = {
    0x48, '_','_','Z','d','l','P','v',0, 0x48, '_','_','Z','n','w','m',0, 0x00 };

static void check_bytes(const char *what, const uint8_t *got, uint32_t got_len,
                        const uint8_t *want, uint32_t want_len) {
    CHECK(got_len == want_len, "%s: length %u, wanted %u", what, got_len, want_len);
    if (got_len != want_len) return;
    for (uint32_t i = 0; i < want_len; i++)
        if (got[i] != want[i]) {
            CHECK(0, "%s: byte %u is 0x%02x, wanted 0x%02x", what, i, got[i], want[i]);
            return;
        }
}

static void test_decode_announcements(void) {
    mbd_list l = {0};
    CHECK(mbd_decode(announcements, sizeof announcements, MBD_WEAK, &l) == 0, "decode failed");
    CHECK(l.n == 2, "decoded %zu entries, wanted 2", l.n);
    if (l.n == 2) {
        CHECK(strcmp(l.v[0].symbol, "__ZdlPv") == 0 && strcmp(l.v[1].symbol, "__Znwm") == 0,
              "symbols %s, %s", l.v[0].symbol, l.v[1].symbol);
        for (int i = 0; i < 2; i++) {
            CHECK(l.v[i].seg == MBD_NO_ADDRESS, "entry %d seg %d, wanted MBD_NO_ADDRESS", i, l.v[i].seg);
            CHECK(l.v[i].flags == 0x8, "entry %d flags 0x%x, wanted 0x8", i, l.v[i].flags);
            CHECK(l.v[i].ordinal == 0, "entry %d ordinal %d: the weak stream names no library", i, l.v[i].ordinal);
        }
    }
    mbd_free(&l);
}

static void test_encode_announcements_golden(void) {
    mbd_list l = {0};
    uint8_t *out = NULL;
    uint32_t len = 0;
    uint8_t want[24] = {0};
    memcpy(want, announcements, sizeof announcements);
    CHECK(mbd_decode(announcements, sizeof announcements, MBD_WEAK, &l) == 0, "decode failed");
    CHECK(mbd_encode(&l, MBD_WEAK, &out, &len) == 0, "encode failed");
    if (out) check_bytes("announcements", out, len, want, sizeof want);
    free(out);
    mbd_free(&l);
}

static void test_encode_bind_golden(void) {
    mbd_entry e[2];
    memset(e, 0, sizeof e);
    e[0].symbol = "_a"; e[0].ordinal = 2; e[0].type = 1; e[0].seg = 2; e[0].offset = 0x10;
    e[1].symbol = "_b"; e[1].ordinal = 2; e[1].type = 1; e[1].seg = 2; e[1].offset = 0x18;
    mbd_list l = { e, 2, 2 };
    const uint8_t want[24] = { 0x12, 0x40, '_','a',0, 0x51, 0x72, 0x10, 0x90,
                               0x40, '_','b',0, 0x72, 0x18, 0x90, 0x00 };
    uint8_t *out = NULL;
    uint32_t len = 0;
    CHECK(mbd_encode(&l, MBD_BIND, &out, &len) == 0, "encode failed");
    if (out) check_bytes("bind", out, len, want, sizeof want);
    free(out);
}

static void test_encode_specials_and_uleb_ordinal(void) {
    mbd_entry e[4];
    memset(e, 0, sizeof e);
    const char *names[4] = { "_s", "_f", "_x", "_u" };
    const int ords[4] = { -1 /* MO_ORD_SELF */, -3 /* MO_ORD_FLAT */, -2 /* MO_ORD_EXE */, 20 };
    for (int i = 0; i < 4; i++) {
        e[i].symbol = names[i]; e[i].ordinal = ords[i]; e[i].type = 1; e[i].seg = 2; e[i].offset = 8 * (uint64_t)i;
    }
    mbd_list l = { e, 4, 4 }, back = {0};
    uint8_t *out = NULL;
    uint32_t len = 0;
    CHECK(mbd_encode(&l, MBD_BIND, &out, &len) == 0, "encode failed");
    if (!out) return;
    CHECK(out[0] == 0x30, "self encodes as SET_DYLIB_SPECIAL_IMM 0 (got 0x%02x)", out[0]);
    CHECK(len % 8 == 0, "length %u not a multiple of 8", len);
    CHECK(mbd_decode(out, len, MBD_BIND, &back) == 0, "decode of encoded specials failed");
    size_t d = 0;
    CHECK(mbd_same(&l, &back, &d) == 1, "specials do not round-trip; first difference at %zu", d);
    mbd_free(&back);
    free(out);
}

static void test_encode_refuses_unknown_special(void) {
    mbd_entry e;
    memset(&e, 0, sizeof e);
    e.symbol = "_w"; e.ordinal = -100; e.type = 1; e.seg = 2;
    mbd_list l = { &e, 1, 1 };
    uint8_t *out = NULL;
    uint32_t len = 0;
    CHECK(mbd_encode(&l, MBD_BIND, &out, &len) == MR_REFUSED,
          "an undecoded special (MO_ORD_UNKNOWN) must refuse, not encode a guess");
    free(out);
}

static void test_weak_lookup_roundtrips(void) {
    /* ord 1 _a; SET_DYLIB_SPECIAL_IMM -3 (weak lookup) _w; both pointers in seg 2 */
    const uint8_t s[] = { 0x11, 0x40, '_','a',0, 0x51, 0x72, 0x00, 0x90,
                          0x3D, 0x40, '_','w',0, 0x72, 0x08, 0x90, 0x00 };
    mbd_list first = {0}, second = {0};
    uint8_t *out = NULL;
    uint32_t len = 0;
    size_t d = 0;
    CHECK(mbd_decode(s, sizeof s, MBD_BIND, &first) == 0, "weak-lookup: decode failed");
    CHECK(mbd_encode(&first, MBD_BIND, &out, &len) == 0,
          "weak-lookup: encode refused a special -3 it decoded");
    if (out) {
        int seen = 0;
        for (uint32_t i = 0; i < len; i++) seen |= out[i] == 0x3D;
        CHECK(seen, "weak-lookup: encoded stream lacks 0x3d (SET_DYLIB_SPECIAL_IMM | 0xD)");
        CHECK(mbd_decode(out, len, MBD_BIND, &second) == 0, "weak-lookup: second decode failed");
        CHECK(mbd_same(&first, &second, &d) == 1, "weak-lookup: round trip differs at entry %zu", d);
    }
    free(out);
    mbd_free(&first);
    mbd_free(&second);
}

static void test_decode_expands_uleb_times(void) {
    /* ord 1, _t, pointer, seg 2 off 0, ULEB_TIMES 3 skipping 8 */
    const uint8_t s[] = { 0x11, 0x40, '_','t',0, 0x51, 0x72, 0x00, 0xC0, 0x03, 0x08, 0x00 };
    mbd_list l = {0};
    CHECK(mbd_decode(s, sizeof s, MBD_BIND, &l) == 0, "decode failed");
    CHECK(l.n == 3, "decoded %zu entries, wanted 3", l.n);
    if (l.n == 3)
        CHECK(l.v[0].offset == 0 && l.v[1].offset == 16 && l.v[2].offset == 32,
              "offsets 0x%llx 0x%llx 0x%llx", (unsigned long long)l.v[0].offset,
              (unsigned long long)l.v[1].offset, (unsigned long long)l.v[2].offset);
    mbd_free(&l);
}

static void test_lazy_program_offsets(void) {
    const uint8_t s[] = { 0x72, 0x10, 0x11, 0x40, '_','p',0, 0x90, 0x00,
                          0x72, 0x18, 0x11, 0x40, '_','q',0, 0x90, 0x00 };
    mbd_list l = {0};
    CHECK(mbd_decode(s, sizeof s, MBD_LAZY, &l) == 0, "decode failed");
    CHECK(l.n == 2, "decoded %zu entries, wanted 2", l.n);
    if (l.n == 2)
        CHECK(l.v[0].program == 0 && l.v[1].program == 9, "programs at %u, %u; wanted 0, 9",
              l.v[0].program, l.v[1].program);
    uint8_t *out = NULL;
    uint32_t len = 0;
    CHECK(mbd_encode(&l, MBD_LAZY, &out, &len) == MR_REFUSED, "the lazy stream is never re-encoded");
    free(out);
    mbd_free(&l);
}

static void test_same_and_insert(void) {
    mbd_list a = {0}, b = {0};
    CHECK(mbd_decode(announcements, sizeof announcements, MBD_WEAK, &a) == 0, "decode a");
    CHECK(mbd_decode(announcements, sizeof announcements, MBD_WEAK, &b) == 0, "decode b");
    size_t d = 99;
    CHECK(mbd_same(&a, &b, &d) == 1, "identical decodes differ at %zu", d);
    mbd_entry e;
    memset(&e, 0, sizeof e);
    e.symbol = "__ZdaPv"; e.flags = 0x8; e.seg = MBD_NO_ADDRESS;
    CHECK(mbd_insert(&b, 1, &e) == 0, "insert failed");
    CHECK(b.n == 3 && strcmp(b.v[1].symbol, "__ZdaPv") == 0 && strcmp(b.v[2].symbol, "__Znwm") == 0,
          "insert at 1 did not shift the tail");
    CHECK(mbd_same(&a, &b, &d) == 0 && d == 1, "difference reported at %zu, wanted 1", d);
    CHECK(mbd_insert(&b, 9, &e) == MR_FAIL, "insert past the end must fail");
    mbd_free(&a);
    mbd_free(&b);
}

static void roundtrip(const char *what, const uint8_t *s, uint32_t size, int which) {
    mbd_list first = {0}, second = {0};
    uint8_t *out = NULL;
    uint32_t len = 0;
    size_t d = 0;
    CHECK(mbd_decode(s, size, which, &first) == 0, "%s: first decode failed", what);
    CHECK(mbd_encode(&first, which, &out, &len) == 0, "%s: encode failed", what);
    CHECK(out && mbd_decode(out, len, which, &second) == 0, "%s: second decode failed", what);
    CHECK(mbd_same(&first, &second, &d) == 1, "%s: decode-encode-decode differs at entry %zu", what, d);
    if (which == MBD_BIND)
        CHECK(first.n > 0, "%s: fixture has no binds, so the round trip proves nothing", what);
    free(out);
    mbd_free(&first);
    mbd_free(&second);
}

static void test_roundtrip_fixture(const char *path) {
    mi_image im;
    CHECK(mi_open(path, &im) == 0, "cannot open %s", path);
    if (fails) return;
    const struct load_command *lc = (const void *)(im.buf + sizeof(struct mach_header_64));
    const struct dyld_info_command *di = NULL;
    for (uint32_t i = 0; i < im.hdr->ncmds; i++) {
        if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY) di = (const void *)lc;
        lc = (const void *)((const uint8_t *)lc + lc->cmdsize);
    }
    CHECK(di != NULL, "%s has no LC_DYLD_INFO", path);
    if (di) {
        roundtrip("bind", im.buf + di->bind_off, di->bind_size, MBD_BIND);
        roundtrip("weak", im.buf + di->weak_bind_off, di->weak_bind_size, MBD_WEAK);
    }
    mi_close(&im);
}

/* A 16-byte stream, 9 live bytes (ord 1, _y, pointer, seg 1 +8, DO_BIND) and its DONE. */
static const uint8_t placed16[16] = { 0x11, 0x40, '_','y',0, 0x51, 0x71, 0x08, 0x90, 0x00 };

static uint8_t *place_image(const char *layout, unsigned opts, size_t *size) {
    uint8_t *b = malloc(LKF_CAP);
    if (!b) return NULL;
    *size = lkf_build(b, layout, opts);
    CHECK(*size != 0, "layout '%s' did not build", layout);
    return b;
}

static void test_place_in_place(void) {
    size_t size = 0;
    uint8_t *b = place_image("rebase bind:24 weak lazy export fstarts dic drs symtab indirect strtab @16 sig",
                             0, &size);
    if (!b || !size) { free(b); return; }
    const uint32_t off = lkf_di(b)->bind_off;
    const size_t was = size;
    memset(b + off, 0xAA, 24);
    mbd_placed rep;
    memset(&rep, 0xFF, sizeof rep);
    CHECK(mbd_place("test", &b, &size, MBD_BIND, placed16, sizeof placed16, 9, &rep) == 0,
          "in place: refused");
    CHECK(size == was, "in place: image size %zu, wanted %zu", size, was);
    CHECK(lkf_di(b)->bind_off == off && lkf_di(b)->bind_size == 24,
          "in place: bind at %u+%u, wanted %u+24", lkf_di(b)->bind_off, lkf_di(b)->bind_size, off);
    CHECK(memcmp(b + off, placed16, sizeof placed16) == 0, "in place: stream bytes differ");
    for (int i = 16; i < 24; i++)
        CHECK(b[off + i] == 0, "in place: byte %d past the stream is 0x%02x, wanted 0", i, b[off + i]);
    CHECK(rep.off_before == off && rep.off_after == off && rep.size_before == 24 &&
          rep.size_after == 24 && rep.linkedit_before == rep.linkedit_after,
          "in place: report %u+%u -> %u+%u", rep.off_before, rep.size_before, rep.off_after,
          rep.size_after);
    free(b);
}

/* Too long for the slot, but its live bytes and a DONE fit: redirect's live + 1 rule. */
static void test_place_trims_to_live(void) {
    size_t size = 0;
    uint8_t *b = place_image(LKF_CANON, 0, &size);
    if (!b || !size) { free(b); return; }
    const uint32_t off = lkf_di(b)->bind_off;
    uint8_t s[24];
    memset(s, 0, sizeof s);
    memcpy(s, placed16, 9);
    s[9] = 0x00;
    memset(s + 10, 0x77, sizeof s - 10);   /* bytes past live that must not be written */
    CHECK(mbd_place("test", &b, &size, MBD_BIND, s, sizeof s, 9, NULL) == 0, "trim: refused");
    CHECK(lkf_di(b)->bind_off == off && lkf_di(b)->bind_size == 16, "trim: the stream moved");
    CHECK(memcmp(b + off, placed16, 16) == 0, "trim: wanted the live bytes, a DONE, then zeros");
    free(b);
}

static void test_place_appends(void) {
    size_t size = 0;
    uint8_t *b = place_image("rebase bind weak lazy export fstarts dic drs symtab indirect strtab +3",
                             LKF_NOSIG, &size);
    if (!b || !size) { free(b); return; }
    struct dyld_info_command *di = lkf_di(b);
    struct segment_command_64 *le = (struct segment_command_64 *)lkf_lc(b, LKF_LC_LINKEDIT);
    const uint32_t old_off = di->bind_off;
    const uint64_t fs = le->filesize;
    const size_t was = size, new_off = (was + 7) & ~(size_t)7;
    CHECK(was % 8 != 0, "fixture size %zu is already 8-aligned, so rounding goes untested", was);
    uint8_t s[40];
    memset(s, 0x5A, sizeof s);
    s[32] = 0x00;
    mbd_placed rep;
    memset(&rep, 0xFF, sizeof rep);
    CHECK(mbd_place("test", &b, &size, MBD_BIND, s, sizeof s, 32, &rep) == 0, "append: refused");
    di = lkf_di(b);
    le = (struct segment_command_64 *)lkf_lc(b, LKF_LC_LINKEDIT);
    CHECK(di->bind_off == new_off, "append: bind at %u, wanted %zu", di->bind_off, new_off);
    CHECK(di->bind_size == 40, "append: bind size %u, wanted 33 padded to 40", di->bind_size);
    CHECK(size == new_off + 40, "append: image size %zu, wanted %zu", size, new_off + 40);
    CHECK(le->filesize == fs + (new_off - was) + 40,
          "append: __LINKEDIT filesize %llu, wanted %llu", (unsigned long long)le->filesize,
          (unsigned long long)(fs + (new_off - was) + 40));
    CHECK(le->vmsize >= ((le->filesize + 0xFFF) & ~0xFFFull), "append: vmsize below filesize");
    CHECK(memcmp(b + new_off, s, 32) == 0 && b[new_off + 32] == 0x00, "append: stream bytes differ");
    for (size_t i = 33; i < 40; i++)
        CHECK(b[new_off + i] == 0, "append: padding byte %zu is 0x%02x", i, b[new_off + i]);
    for (size_t i = was; i < new_off; i++)
        CHECK(b[i] == 0, "append: alignment byte %zu is 0x%02x", i, b[i]);
    for (uint32_t i = 0; i < 16; i++)
        CHECK(b[old_off + i] == 0, "append: old slot byte %u not zeroed", i);
    CHECK(rep.off_before == old_off && rep.off_after == new_off && rep.size_before == 16 &&
          rep.size_after == 40 && rep.linkedit_before == fs && rep.linkedit_after == le->filesize,
          "append: report %u+%u -> %u+%u, linkedit %llu -> %llu", rep.off_before, rep.size_before,
          rep.off_after, rep.size_after, (unsigned long long)rep.linkedit_before,
          (unsigned long long)rep.linkedit_after);
    free(b);
}

static void test_place_appends_when_none(void) {
    size_t size = 0;
    uint8_t *b = place_image("rebase bind weak lazy export fstarts dic drs symtab indirect strtab",
                             LKF_NOSIG, &size);
    if (!b || !size) { free(b); return; }
    lkf_di(b)->bind_size = 0;
    const size_t was = size;
    CHECK(mbd_place("test", &b, &size, MBD_BIND, placed16, sizeof placed16, 9, NULL) == 0,
          "none yet: refused");
    CHECK(lkf_di(b)->bind_off == ((was + 7) & ~(size_t)7) && lkf_di(b)->bind_size == 16,
          "none yet: a stream of size 0 must be appended, got %u+%u", lkf_di(b)->bind_off,
          lkf_di(b)->bind_size);
    free(b);
}

static void test_place_refuses_linkedit_not_last(void) {
    size_t size = 0;
    uint8_t *b = place_image(LKF_CANON, 0, &size);
    if (!b || !size) { free(b); return; }
    size += 8;   /* a trailing byte range __LINKEDIT does not cover */
    uint8_t *copy = malloc(size);
    if (!copy) { free(b); return; }
    memcpy(copy, b, size);
    uint8_t *keep = b;
    uint8_t s[40] = { 0x11, 0x40, '_','y',0, 0x51, 0x71, 0x08, 0x90, 0x00 };
    const size_t was = size;
    CHECK(mbd_place("test", &b, &size, MBD_BIND, s, sizeof s, sizeof s, NULL) == MR_REFUSED,
          "growth with __LINKEDIT not last must refuse");
    CHECK(b == keep && size == was && memcmp(b, copy, size) == 0,
          "a refused place must leave the image untouched");
    CHECK(mbd_place("test", &b, &size, MBD_LAZY, s, sizeof s, 9, NULL) == MR_REFUSED,
          "the lazy stream is never placed: stub helpers address each program by offset");
    CHECK(b == keep && size == was && memcmp(b, copy, size) == 0,
          "a refused lazy place must leave the image untouched");
    free(copy);
    free(b);
}

static void test_refuses_unknown_opcode(void) {
    const uint8_t s[] = { 0xE0, 0x00 };
    mbd_list l = {0};
    CHECK(mbd_decode(s, sizeof s, MBD_BIND, &l) == MR_REFUSED, "opcode 0xE0 must refuse");
    mbd_free(&l);
}

/* A weak-bind name that no DO_BIND follows, and is no announcement: dropping
 * it on re-encode would hide it from the verify, yet dyld still reads it. */
static void test_refuses_weak_name_without_bind(void) {
    const uint8_t last[] = { 0x48, '_','a',0, 0x40, '_','w',0, 0x00 };
    const uint8_t mid[] = { 0x40, '_','w',0, 0x40, '_','x',0, 0x51, 0x72, 0x00, 0x90, 0x00 };
    const uint8_t bound[] = { 0x40, '_','w',0, 0x51, 0x72, 0x00, 0x90, 0x00 };
    mbd_list l = {0};
    CHECK(mbd_decode(last, sizeof last, MBD_WEAK, &l) == MR_REFUSED,
          "a flags-0 weak-bind name ending the stream with no DO_BIND must refuse");
    mbd_free(&l);
    CHECK(mbd_decode(mid, sizeof mid, MBD_WEAK, &l) == MR_REFUSED,
          "a flags-0 weak-bind name followed by another name with no DO_BIND must refuse");
    mbd_free(&l);
    CHECK(mbd_decode(bound, sizeof bound, MBD_WEAK, &l) == 0 && l.n == 1,
          "a flags-0 weak-bind name with its DO_BIND decodes (%zu entries)", l.n);
    mbd_free(&l);
}

/* dyld stops at the first DONE of the bind and weak-bind streams; the lazy
 * stream has one after every program. */
static void test_refuses_bytes_after_done(void) {
    const uint8_t bind[] = { 0x11, 0x40, '_','t',0, 0x51, 0x72, 0x00, 0x90, 0x00,
                             0x40, '_','u',0, 0x90, 0x00 };
    const uint8_t setter[] = { 0x00, 0x51, 0x00, 0x00 };
    const uint8_t padded[] = { 0x11, 0x40, '_','t',0, 0x51, 0x72, 0x00, 0x90, 0x00, 0x00, 0x00 };
    const uint8_t weak[] = { 0x48, '_','a',0, 0x00, 0x48, '_','b',0, 0x00 };
    mbd_list l = {0};
    CHECK(mbd_decode(bind, sizeof bind, MBD_BIND, &l) == MR_REFUSED,
          "a bind after the bind stream's first DONE must refuse");
    mbd_free(&l);
    CHECK(mbd_decode(setter, sizeof setter, MBD_BIND, &l) == MR_REFUSED,
          "any non-zero byte after the first DONE must refuse");
    mbd_free(&l);
    CHECK(mbd_decode(weak, sizeof weak, MBD_WEAK, &l) == MR_REFUSED,
          "an announcement after the weak-bind stream's first DONE must refuse");
    mbd_free(&l);
    CHECK(mbd_decode(padded, sizeof padded, MBD_BIND, &l) == 0 && l.n == 1,
          "zero padding after the DONE decodes (%zu entries)", l.n);
    mbd_free(&l);
    CHECK(mbd_decode(bind, sizeof bind, MBD_LAZY, &l) == 0 && l.n == 2,
          "the lazy stream reads past each DONE (%zu entries)", l.n);
    mbd_free(&l);
}

static const char *const new_delete[2] = { "__Znwm", "__ZdlPv" };

static void merged_bytes(const char *what, const uint8_t *s, uint32_t size,
                         const uint8_t *want, uint32_t want_len, int want_added) {
    mbd_list l = {0};
    uint8_t *out = NULL;
    uint32_t len = 0;
    int added = -1;
    CHECK(mbd_decode(s, size, MBD_WEAK, &l) == 0, "%s: decode failed", what);
    CHECK(mwd_merge(&l, new_delete, 2, &added, NULL) == 0, "%s: merge failed", what);
    CHECK(added == want_added, "%s: added %d, wanted %d", what, added, want_added);
    CHECK(mbd_encode(&l, MBD_WEAK, &out, &len) == 0, "%s: encode failed", what);
    if (out) check_bytes(what, out, len, want, want_len);
    free(out);
    mbd_free(&l);
}

static void test_merge_into_empty(void) {
    uint8_t want[24] = {0};
    memcpy(want, announcements, sizeof announcements);
    merged_bytes("merge_into_empty", (const uint8_t *)"", 0, want, sizeof want, 2);
}

#define COUT '_','_','Z','N','S','t','3','_','_','1','4','c','o','u','t','E'

static void test_merge_with_binds(void) {
    const uint8_t s[] = { 0x51, 0x40, COUT, 0, 0x72, 0x10, 0x90, 0x00 };
    const uint8_t want[40] = { 0x40, COUT, 0, 0x51, 0x72, 0x10, 0x90,
                               0x48, '_','_','Z','d','l','P','v',0,
                               0x48, '_','_','Z','n','w','m',0, 0x00 };
    merged_bytes("merge_with_binds", s, sizeof s, want, sizeof want, 2);
}

/* A name with a real weak bind and no announcement: the announcement goes
 * before the bind, which re-emits its own SET_SYMBOL with no flags. */
static void test_merge_same_name(void) {
    const uint8_t s[] = { 0x51, 0x40, '_','_','Z','n','w','m',0, 0x72, 0x10, 0x90, 0x00 };
    const uint8_t want[32] = { 0x48, '_','_','Z','d','l','P','v',0,
                               0x48, '_','_','Z','n','w','m',0,
                               0x40, '_','_','Z','n','w','m',0, 0x51, 0x72, 0x10, 0x90, 0x00 };
    merged_bytes("merge-same-name", s, sizeof s, want, sizeof want, 2);
}

static void test_merge_idempotent(void) {
    const uint8_t s[] = { 0x51, 0x40, '_','_','Z','n','w','m',0, 0x72, 0x10, 0x90,
                          0x40, '_','_','Z','n','w','m',0, 0x72, 0x18, 0x90, 0x00 };
    mbd_list l = {0}, once = {0};
    int added = -1;
    size_t d = 0;
    CHECK(mbd_decode(s, sizeof s, MBD_WEAK, &l) == 0, "idempotent: decode failed");
    CHECK(mwd_merge(&l, new_delete, 2, &added, NULL) == 0 && added == 2, "idempotent: first merge added %d", added);
    CHECK(mbd_insert(&once, 0, &l.v[0]) == 0, "idempotent: copy");
    for (size_t i = 1; i < l.n; i++) mbd_insert(&once, i, &l.v[i]);
    CHECK(mwd_merge(&l, new_delete, 2, &added, NULL) == 0, "idempotent: second merge failed");
    CHECK(added == 0, "idempotent: second merge added %d, wanted 0", added);
    CHECK(mbd_same(&l, &once, &d) == 1, "idempotent: second merge changed entry %zu", d);
    mbd_free(&l);
    mbd_free(&once);
}

static void test_merge_refuses_unsorted(void) {
    const uint8_t s[] = { 0x51, 0x40, '_','b',0, 0x72, 0x10, 0x90,
                          0x40, '_','a',0, 0x72, 0x18, 0x90, 0x00 };
    mbd_list l = {0};
    int added = -1;
    CHECK(mbd_decode(s, sizeof s, MBD_WEAK, &l) == 0, "unsorted: decode failed");
    size_t n = l.n;
    CHECK(mwd_merge(&l, new_delete, 2, &added, NULL) == MR_REFUSED,
          "unsorted: a stream dyld would not merge as a sorted list must refuse");
    CHECK(l.n == n, "unsorted: a refused merge inserted entries");
    mbd_free(&l);
}

static void test_colliding_refuses_aloud_without_one_slice(void) {
    const uint8_t empty_fat[] = { 0xca, 0xfe, 0xba, 0xbe, 0, 0, 0, 0 };
    mwd_collisions c = {0};
    char said[256] = "";
    FILE *t = tmpfile();
    int saved = dup(2);
    CHECK(t && saved >= 0, "no slice: cannot capture stderr");
    if (!t || saved < 0) return;
    fflush(stderr);
    dup2(fileno(t), 2);
    int rc = mwd_colliding("empty-fat", empty_fat, sizeof empty_fat, NULL, 0, &c);
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    rewind(t);
    size_t got = fread(said, 1, sizeof said - 1, t);
    said[got] = 0;
    fclose(t);
    CHECK(rc == MR_REFUSED, "no slice: rc %d, wanted MR_REFUSED", rc);
    CHECK(strstr(said, "weak-def announce-colliding: empty-fat") != NULL,
          "no slice: the refusal says nothing on stderr: [%s]", said);
    mwd_collisions_free(&c);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: binddata_test FIXTURE\n");
        return 2;
    }
    test_decode_announcements();
    test_encode_announcements_golden();
    test_encode_bind_golden();
    test_encode_specials_and_uleb_ordinal();
    test_encode_refuses_unknown_special();
    test_weak_lookup_roundtrips();
    test_decode_expands_uleb_times();
    test_lazy_program_offsets();
    test_same_and_insert();
    test_refuses_unknown_opcode();
    test_refuses_weak_name_without_bind();
    test_refuses_bytes_after_done();
    test_place_in_place();
    test_place_trims_to_live();
    test_place_appends();
    test_place_appends_when_none();
    test_place_refuses_linkedit_not_last();
    test_merge_into_empty();
    test_merge_with_binds();
    test_merge_same_name();
    test_merge_idempotent();
    test_merge_refuses_unsorted();
    test_colliding_refuses_aloud_without_one_slice();
    test_roundtrip_fixture(argv[1]);
    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("binddata_test: 0 failure(s)\n");
    return 0;
}
