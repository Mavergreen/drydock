/* Checks 2-5 on each staged image: floor, chained-fixups, format (what 10.9's dyld cannot read), code-signature. */
#include "checks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image.h"
#include "lc_10_9.h"
#include "objc_meth.h"
#include "script.h"

#define LC_VERSION_MIN_MACOSX_ 0x24u
#define LC_BUILD_VERSION_ 0x32u
#define LC_CODE_SIGNATURE_ 0x1du
#define LC_DYLD_INFO_ 0x22u
#define LC_DYLD_EXPORTS_TRIE_ 0x80000033u
#define PLATFORM_MACOS_ 1u
#define MAX_UNKNOWN 16

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

int vd_codesig_recognised(const vd_cd_shape *s) {
    static const vd_cd_shape known[] = {
        { 0x20100, 1, 12, 1, 0, 0 }, { 0x20200, 1, 12, 1, 0, 0 }, { 0x20100, 1, 12, 2, 2, 12 } };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (s->version == known[i].version && s->hash_type == known[i].hash_type &&
            s->page_log2 == known[i].page_log2 && s->ncd == known[i].ncd &&
            s->alt_hash_type == known[i].alt_hash_type && s->alt_page_log2 == known[i].alt_page_log2)
            return 1;
    return 0;
}

int vd_codesig_shape(const uint8_t *b, size_t n, vd_cd_shape *s) {
    memset(s, 0, sizeof *s);
    if (n < 12 || be32(b) != 0xfade0cc0u) return -1;
    uint32_t count = be32(b + 8);
    if (count > (n - 12) / 8) return -1;
    int primary = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t type = be32(b + 12 + 8 * i), off = be32(b + 16 + 8 * i);
        if (type != 0 && (type < 0x1000 || type >= 0x1005)) continue;
        if (off > n || n - off < 40 || be32(b + off) != 0xfade0c02u || be32(b + off + 4) < 40 ||
            be32(b + off + 4) > n - off) {
            memset(s, 0, sizeof *s);
            return -1;
        }
        s->ncd++;
        if (type != 0 && !s->alt_hash_type) {
            s->alt_hash_type = b[off + 37];
            s->alt_page_log2 = b[off + 39];
        }
        if (primary || (s->ncd > 1 && type != 0)) continue;
        primary = type == 0;
        s->version = be32(b + off + 8);
        s->hash_type = b[off + 37];
        s->page_log2 = b[off + 39];
    }
    if (!s->ncd) return -1;
    return 0;
}

typedef struct {
    uint32_t minos; const char *minos_lc; int mac;   /* the highest macOS minos and the command that said it */
    uint32_t other_platform, other_minos; int other;  /* a non-macOS LC_BUILD_VERSION, when no macOS one is there */
    uint32_t sig_off, sig_size; int sig;
    int trie, info_exports;
    uint32_t unknown[MAX_UNKNOWN]; size_t nunknown;
} facts;

static int known_10_9(uint32_t cmd) {
    for (size_t i = 0; i < sizeof VD_LC_10_9 / sizeof *VD_LC_10_9; i++)
        if (VD_LC_10_9[i] == cmd) return 1;
    return 0;
}

static void mac_minos(facts *f, uint32_t v, const char *lc) {
    if (!f->mac || v > f->minos) { f->minos = v; f->minos_lc = lc; }
    f->mac = 1;
}

static int collect(const struct load_command *lc, void *ctx) {
    facts *f = ctx;
    const uint8_t *p = (const uint8_t *)lc;
    uint32_t cmd = le32(p), size = le32(p + 4);
    if (cmd == LC_VERSION_MIN_MACOSX_ && size >= 16) mac_minos(f, le32(p + 8), "LC_VERSION_MIN_MACOSX");
    else if (cmd == LC_BUILD_VERSION_ && size >= 24) {
        if (le32(p + 8) == PLATFORM_MACOS_) mac_minos(f, le32(p + 12), "LC_BUILD_VERSION");
        else if (!f->other) { f->other = 1; f->other_platform = le32(p + 8); f->other_minos = le32(p + 12); }
    } else if (cmd == LC_CODE_SIGNATURE_ && size >= 16) {
        f->sig = 1; f->sig_off = le32(p + 8); f->sig_size = le32(p + 12);
    } else if ((cmd & ~VD_LC_REQ_DYLD) == LC_DYLD_INFO_ && size >= 48 && le32(p + 44)) {
        f->info_exports = 1;
    } else if (cmd == LC_DYLD_EXPORTS_TRIE_) f->trie = 1;
    if ((cmd & VD_LC_REQ_DYLD) && !known_10_9(cmd) && f->nunknown < MAX_UNKNOWN) {
        size_t k = 0;
        while (k < f->nunknown && f->unknown[k] != cmd) k++;
        if (k == f->nunknown) f->unknown[f->nunknown++] = cmd;
    }
    return 0;
}

static void version_text(uint32_t v, char out[24]) {
    if (v & 0xff) snprintf(out, 24, "%u.%u.%u", v >> 16, (v >> 8) & 0xff, v & 0xff);
    else snprintf(out, 24, "%u.%u", v >> 16, (v >> 8) & 0xff);
}

static int retarget(vd_finding *f) {
    return vd_remedy(f, VD_R_RETARGET, "retarget the image to 10.9", 0) || vd_remedy_line(f, "target 10.9");
}

static int floor_check(vd_ctx *c, const char *addr, const facts *f) {
    uint32_t ten9, mask;
    char v[24], plat[16];
    if (ms_parse_version("10.9", &ten9, &mask) != 0) return 4;
    if (f->mac) {
        if ((f->minos & mask) <= ten9) return 0;
        version_text(f->minos, v);
        vd_finding *fd = vd_add(c->fs, addr, "floor", v, VD_BLOCKER);
        return !fd || vd_ev_str(fd, "load_command", f->minos_lc) || vd_ev_str(fd, "minos", v) || retarget(fd) ? 4 : 0;
    }
    if (!f->other) return 0;
    version_text(f->other_minos, v);
    snprintf(plat, sizeof plat, "%u", f->other_platform);
    char subject[32];
    snprintf(subject, sizeof subject, "platform %u", f->other_platform);
    vd_finding *fd = vd_add(c->fs, addr, "floor", subject, VD_BLOCKER);
    return !fd || vd_ev_str(fd, "load_command", "LC_BUILD_VERSION") || vd_ev_str(fd, "minos", v) ||
           vd_ev_str(fd, "platform", plat) || vd_remedy(fd, VD_R_NONE_KNOWN, "built for another platform than macOS", 0)
               ? 4 : 0;
}

static int format_check(vd_ctx *c, const char *addr, const vd_image *img, const facts *f, const mi_image *im) {
    if (img->exports_trie_only) {
        static const char subject[] = "LC_DYLD_EXPORTS_TRIE without a dyld-info export trie";
        static const char none[] = "no lowering leaves an export trie 10.9 reads";
        vd_finding *fd = vd_add(c->fs, addr, "format", subject, VD_BLOCKER);
        if (!fd || vd_ev_str(fd, "load_command", "LC_DYLD_EXPORTS_TRIE")) return 4;
        if (!f->trie && f->info_exports ? retarget(fd) : vd_remedy(fd, VD_R_NONE_KNOWN, none, 0)) return 4;
    }
    for (size_t k = 0; k < f->nunknown; k++) {
        if (f->unknown[k] == LC_DYLD_EXPORTS_TRIE_ && img->exports_trie_only) continue;
        char subject[32], cmd[16];
        snprintf(cmd, sizeof cmd, "0x%08x", f->unknown[k]);
        snprintf(subject, sizeof subject, "load command %s", cmd);
        vd_finding *fd = vd_add(c->fs, addr, "format", subject, VD_BLOCKER);
        if (!fd || vd_ev_str(fd, "cmd", cmd) ||
            vd_remedy(fd, VD_R_NONE_KNOWN, "10.9's dyld refuses a required load command it does not know", 0))
            return 4;
    }
    mml_walk w;
    memset(&w, 0, sizeof w);
    int rc = mml_walk_image(im, &w);
    uint32_t relative = w.relative;
    char why[sizeof w.why];
    memcpy(why, w.why, sizeof why);
    why[sizeof why - 1] = '\0';
    mml_walk_free(&w);
    if (rc == MML_NOMEM) return 4;
    if (rc != MML_OK) return vd_not_examined(c, addr, "format", why);
    if (!relative) return 0;
    char n[16];
    snprintf(n, sizeof n, "%u", relative);
    vd_finding *fd = vd_add(c->fs, addr, "format", "relative-method-lists", VD_BLOCKER);
    return !fd || vd_ev_str(fd, "lists", n) || retarget(fd) ? 4 : 0;
}

static int codesig_check(vd_ctx *c, const char *addr, const facts *f, const mi_image *im) {
    if (!f->sig) return 0;
    vd_cd_shape s;
    int bad = f->sig_off > im->size || im->size - f->sig_off < f->sig_size ||
              vd_codesig_shape(im->buf + f->sig_off, f->sig_size, &s) != 0;
    if (!bad && vd_codesig_recognised(&s)) return 0;
    char subject[64], ver[16], ht[16], pl[16], ncd[16];
    if (bad) snprintf(subject, sizeof subject, "malformed code signature");
    else snprintf(subject, sizeof subject, "CodeDirectory version 0x%x, hash type %u", s.version, s.hash_type);
    vd_finding *fd = vd_add(c->fs, addr, "code-signature", subject, VD_SPECULATIVE);
    if (!fd) return 4;
    if (!bad) {
        snprintf(ver, sizeof ver, "0x%x", s.version);
        snprintf(ht, sizeof ht, "%u", s.hash_type);
        snprintf(pl, sizeof pl, "%u", s.page_log2);
        snprintf(ncd, sizeof ncd, "%u", s.ncd);
        if (vd_ev_str(fd, "version", ver) || vd_ev_str(fd, "hash_type", ht) || vd_ev_str(fd, "page_log2", pl) ||
            vd_ev_str(fd, "code_directories", ncd))
            return 4;
    }
    return vd_remedy(fd, VD_R_RECIPE, "delete the code signature", 0) ||
           vd_remedy_line(fd, "load-command delete codesig") ? 4 : 0;
}

/* The floor's facts from a lowered image's load commands as found, which staging kept and mi_malformed_64 had
 * accepted: the vendor's own version commands, not the one the lowering keeps. */
static void found_floor(const vd_image *img, facts *f) {
    const uint8_t *p = img->found_lcs;
    facts g;
    memset(&g, 0, sizeof g);
    size_t off = 32;
    for (uint32_t i = 0, n = le32(p + 16); i < n && off + 8 <= img->nfound_lcs; i++) {
        uint32_t size = le32(p + off + 4);
        if (size < 8 || size > img->nfound_lcs - off) break;
        collect((const struct load_command *)(const void *)(p + off), &g);
        off += size;
    }
    f->mac = g.mac; f->minos = g.minos; f->minos_lc = g.minos_lc;
    f->other = g.other; f->other_platform = g.other_platform; f->other_minos = g.other_minos;
}

static int judge(vd_ctx *c, const char *addr, const char *path, const vd_image *img) {
    mi_image im;
    int rc = mi_open(path, &im);
    if (rc == MI_IO_ERROR) {
        fprintf(stderr, "drydock-verdict: cannot read the stage\n");
        return 4;
    }
    if (rc != 0) return vd_not_examined(c, addr, "format", "malformed load commands");
    facts f;
    memset(&f, 0, sizeof f);
    mi_each_lc(&im, collect, &f);
    if (img->found_lcs) found_floor(img, &f);
    rc = floor_check(c, addr, &f);
    if (!rc && img->lowered) {
        vd_finding *fd = vd_add(c->fs, addr, "chained-fixups", "LC_DYLD_CHAINED_FIXUPS", VD_BLOCKER);
        rc = !fd || vd_ev_str(fd, "load_command", "LC_DYLD_CHAINED_FIXUPS") || retarget(fd) ? 4 : 0;
    }
    if (!rc) rc = format_check(c, addr, img, &f, &im);
    if (!rc) rc = codesig_check(c, addr, &f, &im);
    mi_close(&im);
    return rc;
}

int vd_check_image(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    for (size_t i = 0; i < inv->n; i++) {
        const vd_member *m = &inv->m[i];
        if (m->problem || !vd_is_image(m)) continue;
        for (int h = 0; h < 2; h++) {
            const vd_image *img = &m->img[h];
            const char *path = h ? m->staged_h : m->staged;
            if (!img->unread_check && !path) continue;
            size_t need = strlen(m->address) + sizeof "!x86_64h";
            char *addr = malloc(need);
            int rc = addr && vd_image_address(inv, i, h, addr, need) ? 0 : 4;
            if (!rc) rc = img->unread_check ? vd_not_examined(c, addr, img->unread_check, img->unread_why)
                                            : judge(c, addr, path, img);
            free(addr);
            if (rc) return rc;
        }
    }
    return 0;
}

int vd_mark_lowered(vd_ctx *c) {
    const vd_inventory *inv = c->inv;
    for (size_t i = 0; i < inv->n; i++)
        for (int h = 0; h < 2; h++) {
            if (!inv->m[i].img[h].lowered) continue;
            size_t need = strlen(inv->m[i].address) + sizeof "!x86_64h";
            char *addr = malloc(need);
            if (!addr || !vd_image_address(inv, i, h, addr, need)) { free(addr); return 4; }
            vd_lowered_at(c->fs, addr);
            free(addr);
        }
    return 0;
}
