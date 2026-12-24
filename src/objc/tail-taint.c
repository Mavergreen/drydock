/* tail-taint.c -- the dataflow tail-taint.h declares, in which anything undecidable is a sink. */
#include "tail-taint.h"
#include "x86.h"
#include <stdlib.h>
#include <string.h>
#ifndef R1
#define R1 0
#endif
#ifndef R2
#define R2 0
#endif

enum { RSP = 4, SLO = 4096, SHI = 256, NB = (SLO + SHI) / 8, MAXBLK = 1 << 14, MAXINS = 1 << 18 };
enum { T_OK, T_OPAQUE, T_RSP_WRITE, T_RSP_ALIAS, T_STORE, T_SLOT_OFFSET, T_SLOT_RANGE, T_RET, T_EXIT, T_CALL, T_MERGE,
       T_UNDECIDABLE };
static const char *const RULE[] = { "", "opaque", "rsp-write", "rsp-alias", "store", "slot-offset", "slot-range", "ret",
                                    "exit", "call", "merge", "undecidable" };
const char *objc_tail_taint_rule(int rule) { return rule > 0 && rule <= T_UNDECIDABLE ? RULE[rule] : NULL; }

/* Tainted registers, the rsp delta from entry, and one bit per stack byte in [entry rsp - SLO, entry rsp + SHI). */
typedef struct { int64_t off, d; int pz; } Fs;
typedef struct { uint16_t r, fp, pz; uint8_t on; int64_t d; int64_t fd[16]; Fs fs[16]; int nfs; uint8_t s[NB]; } St;

/* The allowlist, by opcode map (4: VEX, with vexmap), opcode range and the modrm.reg values covered (a bit each). */
enum { F_ALU, F_CMP, F_GRP1, F_MOV_RM, F_MOV_REG, F_MOV_IMM, F_MOVI, F_EXT, F_LEA, F_UNARY, F_MUL, F_SHIFT, F_IMUL,
       F_BSWAP, F_CMOV, F_SETCC, F_XCHG, F_XCHG_AX, F_XADD, F_CMPXCHG, F_BT, F_PUSH, F_POP, F_PUSHI, F_POPF, F_PUSHM,
       F_POPM, F_NOP, F_ENDBR, F_ADX, F_MULX, F_JCC, F_JMP, F_CALL, F_RET };
typedef struct { uint8_t map, vexmap, lo, hi, regs, form; } Form;
#define ANY 0xFF
static const Form ALLOW[] = {
    { 0, 0, 0x00, 0x05, ANY, F_ALU }, { 0, 0, 0x08, 0x0D, ANY, F_ALU }, { 0, 0, 0x10, 0x15, ANY, F_ALU },
    { 0, 0, 0x18, 0x1D, ANY, F_ALU }, { 0, 0, 0x20, 0x25, ANY, F_ALU }, { 0, 0, 0x28, 0x2D, ANY, F_ALU },
    { 0, 0, 0x30, 0x35, ANY, F_ALU }, { 0, 0, 0x38, 0x3D, ANY, F_CMP }, { 0, 0, 0x84, 0x85, ANY, F_CMP },
    { 0, 0, 0xA8, 0xA9, ANY, F_CMP }, { 0, 0, 0x80, 0x81, 0x7F, F_GRP1 }, { 0, 0, 0x83, 0x83, 0x7F, F_GRP1 },
    { 0, 0, 0x80, 0x81, 0x80, F_CMP }, { 0, 0, 0x83, 0x83, 0x80, F_CMP }, { 0, 0, 0x88, 0x89, ANY, F_MOV_RM },
    { 0, 0, 0x8A, 0x8B, ANY, F_MOV_REG }, { 0, 0, 0xC6, 0xC7, 0x01, F_MOV_IMM }, { 0, 0, 0xB0, 0xBF, ANY, F_MOVI },
    { 0, 0, 0x63, 0x63, ANY, F_EXT }, { 0, 0, 0x8D, 0x8D, ANY, F_LEA }, { 0, 0, 0xF6, 0xF7, 0x03, F_CMP },
    { 0, 0, 0xF6, 0xF7, 0x0C, F_UNARY }, { 0, 0, 0xF6, 0xF7, 0x30, F_MUL }, { 0, 0, 0xFE, 0xFF, 0x03, F_UNARY },
    { 0, 0, 0xC0, 0xC1, 0xB3, F_SHIFT }, { 0, 0, 0xD0, 0xD3, 0xB3, F_SHIFT }, { 0, 0, 0x69, 0x69, ANY, F_IMUL },
    { 0, 0, 0x6B, 0x6B, ANY, F_IMUL }, { 0, 0, 0x86, 0x87, ANY, F_XCHG }, { 0, 0, 0x90, 0x97, ANY, F_XCHG_AX },
    { 0, 0, 0x50, 0x57, ANY, F_PUSH }, { 0, 0, 0x58, 0x5F, ANY, F_POP }, { 0, 0, 0x68, 0x68, ANY, F_PUSHI },
    { 0, 0, 0x6A, 0x6A, ANY, F_PUSHI }, { 0, 0, 0x9C, 0x9C, ANY, F_PUSHI }, { 0, 0, 0x9D, 0x9D, ANY, F_POPF },
    { 0, 0, 0xFF, 0xFF, 0x40, F_PUSHM }, { 0, 0, 0x8F, 0x8F, 0x01, F_POPM }, { 0, 0, 0x70, 0x7F, ANY, F_JCC },
    { 0, 0, 0xE3, 0xE3, ANY, F_JCC }, { 0, 0, 0xEB, 0xEB, ANY, F_JMP }, { 0, 0, 0xE9, 0xE9, ANY, F_JMP },
    { 0, 0, 0xE8, 0xE8, ANY, F_CALL }, { 0, 0, 0xC2, 0xC3, ANY, F_RET },
    { 1, 0, 0x80, 0x8F, ANY, F_JCC }, { 1, 0, 0x40, 0x4F, ANY, F_CMOV }, { 1, 0, 0x90, 0x9F, ANY, F_SETCC },
    { 1, 0, 0xA3, 0xA3, ANY, F_BT }, { 1, 0, 0xBA, 0xBA, 0x10, F_BT }, { 1, 0, 0xA4, 0xA5, ANY, F_SHIFT },
    { 1, 0, 0xAC, 0xAD, ANY, F_SHIFT }, { 1, 0, 0xAF, 0xAF, ANY, F_IMUL }, { 1, 0, 0xB0, 0xB1, ANY, F_CMPXCHG },
    { 1, 0, 0xB6, 0xB7, ANY, F_EXT }, { 1, 0, 0xBE, 0xBF, ANY, F_EXT }, { 1, 0, 0xC0, 0xC1, ANY, F_XADD },
    { 1, 0, 0xC8, 0xCF, ANY, F_BSWAP }, { 1, 0, 0x1F, 0x1F, 0x01, F_NOP }, { 1, 0, 0x1E, 0x1E, 0x80, F_ENDBR },
    { 2, 0, 0xF6, 0xF6, ANY, F_ADX }, { 4, 2, 0xF6, 0xF6, ANY, F_MULX },
};

static int form_of(const ObjcIns *x) {
    size_t i;
    for (i = 0; i < sizeof ALLOW / sizeof *ALLOW; i++) {
        const Form *f = &ALLOW[i];
        if (f->map != x->map || (f->map == 4 && f->vexmap != x->vexmap) || x->op < f->lo || x->op > f->hi) continue;
        if (f->regs != ANY && !(x->modrm && (f->regs >> (x->reg & 7) & 1))) continue;
        if (f->form == F_ENDBR && !(x->f3 && x->mod == 3 && x->rm >= 2 && x->rm <= 3)) continue;
        if (f->form == F_ADX && x->p66 == x->f3) continue;
        if (f->form == F_MULX && x->vexpp != 3) continue;
        return f->form;
    }
    return -1;
}

typedef struct {
    const uint8_t *code;
    uint64_t fn, start, end, andmax;
    ObjcIns *x;
    size_t n;
} Ctx;

static int osz(const ObjcIns *x) { return x->rex & 8 ? 8 : x->p66 ? 2 : 4; }
static int bit(const St *c, int64_t o) { return o >= -SLO && o < SHI && (c->s[(o + SLO) >> 3] >> ((o + SLO) & 7) & 1); }
static int sget(const St *c, int64_t o, int w) { int i; for (i = 0; i < w; i++) if (bit(c, o + i)) return 1; return 0; }
static int sany(const St *c, int64_t lo) { int64_t o; for (o = lo < -SLO ? -SLO : lo; o < SHI; o++) if (bit(c, o)) return 1; return 0; }
static int sset(St *c, int64_t o, int w, int t) {
    int i;
    for (i = 0; i < w; i++) {
        int64_t b = o + i;
        if (b < -SLO || b >= SHI) { if (t) return T_SLOT_RANGE; continue; }
        if (t) c->s[(b + SLO) >> 3] |= (uint8_t)(1u << ((b + SLO) & 7));
        else c->s[(b + SLO) >> 3] &= (uint8_t)~(1u << ((b + SLO) & 7));
    }
    return 0;
}
static int live(const St *c) { return c->r || c->fp || c->pz || c->nfs || sany(c, -SLO); }
static int fs_hit(const St *c, int64_t off, int w) { int i; for (i = 0; i < c->nfs; i++) if (c->fs[i].off < off + w && off < c->fs[i].off + 8) return i; return -1; }
static int fs_store(St *c, int64_t off, int w, int isfp, int64_t d) {
    int i;
    for (i = 0; i < c->nfs;) {
        if (c->fs[i].off < off + w && off < c->fs[i].off + 8) {
            if (c->fs[i].off == off && w == 8) { c->fs[i] = c->fs[--c->nfs]; continue; }
            c->fs[i].pz = 1;
        }
        i++;
    }
    if (!isfp) return 0;
    if (c->nfs == 16) return T_UNDECIDABLE;
    c->fs[c->nfs].off = off; c->fs[c->nfs].d = d; c->fs[c->nfs].pz = 0; c->nfs++;
    return 0;
}
static int setfp(St *c, int r, int64_t d) {
    if (r == RSP) return T_RSP_WRITE;
    c->r &= (uint16_t)~(1u << r); c->pz &= (uint16_t)~(1u << r); c->fp |= (uint16_t)(1u << r); c->fd[r] = d;
    return 0;
}

/* A memory operand: 0 none, 1 a slot at *off from the entry rsp, 2 rsp-based at no constant offset, 3 anywhere else. */
static int mem(const ObjcIns *x, const uint8_t *at, const St *c, int64_t *off) {
    int i, seg = 0, a32 = 0, base;
    if (!x->modrm || x->mod == 3) return 0;
    for (i = 0; i < x->len; i++) {
        if (at[i] == 0x64 || at[i] == 0x65) seg = 1;
        else if (at[i] == 0x67) a32 = 1;
        else if (!(at[i] == 0x66 || at[i] == 0xF2 || at[i] == 0xF3 || at[i] == 0xF0 || at[i] == 0x2E || at[i] == 0x36 ||
                   at[i] == 0x3E || at[i] == 0x26)) break;
    }
    base = x->sib ? x->sibbase : (x->mod == 0 && (x->rm & 7) == 5) ? -1 : x->rm;
    if (base >= 0 && (c->pz >> base & 1)) return 4;
    if (x->sib && x->sibindex >= 0 && ((c->pz | c->fp) >> x->sibindex & 1)) return 4;
    if (seg || x->riprel || base < 0 || (base != RSP && !(c->fp >> base & 1))) return 3;
    if ((x->sib && x->sibindex >= 0) || a32 || x->dispscaled || (x->map == 1 && x->op == 0xA3)) return 2;
    *off = (base == RSP ? c->d : c->fd[base]) + x->mdisp;
    return 1;
}
static int load(const St *c, int k, int64_t off, int w, int *t) {
    if (k == 4) return T_RSP_ALIAS;
    if (k == 1 && fs_hit(c, off, w) >= 0) return T_RSP_ALIAS;
    if (k == 1 && sget(c, off, w)) *t = 1;
    if (k == 2 && c->nfs) return T_RSP_ALIAS;
    if (R1 && k == 2) { if (sany(c, -SLO)) *t = 1; return 0; }
    return k == 2 && sany(c, -SLO) ? T_SLOT_OFFSET : 0;
}
static int store(St *c, int k, int64_t off, int w, int t) {
    if (k == 4) return T_RSP_ALIAS;
    if (k == 1) { fs_store(c, off, w, 0, 0); return sset(c, off, w, t); }
    if (k == 2) return T_SLOT_OFFSET;
    return k == 3 && t ? T_STORE : 0;
}
static int wr(St *c, int r, int w, int t) {
    if (r == RSP) return T_RSP_WRITE;
    if ((c->fp | c->pz) >> r & 1) {
        c->fp &= (uint16_t)~(1u << r);
        if (w < 4) c->pz |= (uint16_t)(1u << r); else c->pz &= (uint16_t)~(1u << r);
    }
    if (w < 4) t |= c->r >> r & 1;
    c->r = (uint16_t)(t ? c->r | 1u << r : c->r & ~(1u << r));
    return 0;
}

/* One instruction's effect on c; *fall and *to (an instruction index, or -1) name its successors in the prefix. */
static int step(const Ctx *k, St *c, size_t i, int *fall, long *to) {
    const ObjcIns *x0 = &k->x[i];
    ObjcIns y = objc_x86_byte_regs(x0);
    const ObjcIns *x = &y;
    uint64_t ip = x0->next - (uint64_t)x0->len;
    const uint8_t *at = k->code + (ip - k->fn);
    int f = form_of(x0), op = x->op, rg = x->reg & 7, w, t, e = 0, mk;
    int opreg = (op & 7) | (x->rex & 1 ? 8 : 0);
    uint16_t rd = objc_x86_gpr_reads(x0, 0);
    int64_t off = 0;
    *fall = 1; *to = -1;
    if ((x->map == 0 && (op == 0xF4 || op == 0xCA || op == 0xCB || op == 0xCF)) || (x->map == 1 && op == 0x0B) ||
        (x->map == 0 && op == 0xFF && x->modrm && rg >= 2 && rg <= 5)) {
        *fall = x->map == 0 && op == 0xFF && rg <= 3;
        return live(c) ? (*fall ? T_CALL : T_EXIT) : 0;
    }
    mk = mem(x, at, c, &off);
    if (f < 0) {
        if (mk == 4 || (objc_x86_gpr_reads(x0, 1) & (c->fp | c->pz) & ~(mk == 1 ? 0xFFFF : 0))) return T_RSP_ALIAS;
        if (mk == 1 && fs_hit(c, off, 64) >= 0) return T_RSP_ALIAS;
        if (objc_x86_gpr_reads(x0, 0) & (c->fp | c->pz)) return T_RSP_ALIAS;
        { uint16_t gw = objc_x86_gpr_writes(x0); if (gw != 0xFFFF) { c->pz |= (uint16_t)(gw & c->fp); c->fp &= (uint16_t)~gw; } }
        if (objc_x86_gpr_reads(x0, 1) & c->r) return T_OPAQUE;
        if (mk == 1 && sget(c, off, 64)) return T_OPAQUE;
        if (rd & 1u << RSP) return T_RSP_ALIAS;
        if (mk == 2 && (!objc_x86_reads_only(x0) || sany(c, -SLO))) return T_SLOT_OFFSET;
        return objc_x86_gpr_writes(x0) & 1u << RSP ? T_RSP_WRITE : 0;
    }
    if (f == F_GRP1 && op != 0x80 && x->mod == 3 && x->rm == RSP && (rg == 0 || rg == 5) && (x->rex & 8)) {
        c->d += rg == 0 ? x->imm : -x->imm;
        return 0;
    }
    if (f == F_NOP || f == F_ENDBR) return 0;
    if (R2 && (x->rex & 8) && !x->p66) {
        uint16_t src = (uint16_t)(c->fp | 1u << RSP);
        if (f == F_MOV_RM && x->mod == 3 && (src >> x->reg & 1)) return setfp(c, x->rm, x->reg == RSP ? c->d : c->fd[x->reg]);
        if (f == F_MOV_REG && x->mod == 3 && (src >> x->rm & 1)) return setfp(c, x->reg, x->rm == RSP ? c->d : c->fd[x->rm]);
        if (f == F_MOV_RM && mk && (c->fp >> x->reg & 1)) {
            if (mk != 1) return T_RSP_ALIAS;
            if ((e = sset(c, off, 8, 0))) return e;
            return fs_store(c, off, 8, 1, c->fd[x->reg]);
        }
        if (f == F_MOV_REG && mk == 1) {
            int h = fs_hit(c, off, 8);
            if (h >= 0 && c->fs[h].off == off && !c->fs[h].pz) return setfp(c, x->reg, c->fs[h].d);
        }
        if (f == F_LEA && mk == 1) return setfp(c, x->reg, off);
        if (f == F_GRP1 && op != 0x80 && x->mod == 3 && (c->fp >> x->rm & 1) && (rg == 0 || rg == 5)) {
            c->fd[x->rm] += rg == 0 ? x->imm : -x->imm;
            return 0;
        }
    }
    if (mk == 4 || (objc_x86_gpr_reads(x0, 0) & (c->fp | c->pz))) return T_RSP_ALIAS;
    if (f == F_LEA && mk == 2) return T_RSP_ALIAS;
    if (rd & 1u << RSP) return T_RSP_ALIAS;
    t = (rd & c->r) != 0;
    w = (op & 1) ? osz(x) : 1;
    switch (f) {
    case F_ALU:
        if ((op & 7) >= 4) {
            if (op == 0x25 && osz(x) >= 4 && (uint64_t)x->imm < k->andmax) t = 0;
            return wr(c, 0, (op & 7) == 4 ? 1 : osz(x), t);
        }
        if (mk && (e = load(c, mk, off, w, &t))) return e;
        if ((op & 7) >= 2) return wr(c, x->reg, w, t);
        return mk ? store(c, mk, off, w, t) : wr(c, x->rm, w, t);
    case F_GRP1:
        if (op != 0x80) w = osz(x);
        if (mk) return (e = load(c, mk, off, w, &t)) ? e : store(c, mk, off, w, t);
        if (rg == 4 && w >= 4 && (uint64_t)x->imm < k->andmax) t = 0;
        return wr(c, x->rm, w, t);
    case F_CMP: case F_BT:
        return mk ? load(c, mk, off, 8, &t) : 0;
    case F_MOV_RM: case F_MOV_IMM: case F_SETCC: case F_UNARY: case F_SHIFT:
        if (f == F_MOV_IMM) t = 0;
        if (f == F_SETCC) { t = 0; w = 1; }
        if (x->map == 1 && f == F_SHIFT) w = osz(x);
        if (mk && f != F_MOV_RM && f != F_MOV_IMM && f != F_SETCC && (e = load(c, mk, off, w, &t))) return e;
        return mk ? store(c, mk, off, w, t) : wr(c, x->rm, w, t);
    case F_MOV_REG: case F_EXT: case F_IMUL: case F_CMOV: case F_ADX: case F_MULX:
        if (f != F_MOV_REG) w = f == F_ADX || f == F_MULX ? (x->rex & 8 ? 8 : 4) : osz(x);
        if (mk && (e = load(c, mk, off, 8, &t))) return e;
        if (f == F_MULX) {
            int b = 0;
            while (b + 2 < x->len && at[b] != 0xC4) b++;
            if (b + 2 >= x->len) return T_UNDECIDABLE;
            if ((e = wr(c, (~at[b + 2] >> 3) & 15, w, t))) return e;
        }
        return wr(c, x->reg, w, t);
    case F_MOVI:
        if (op <= 0xB7) { w = 1; if (!x->rex && opreg >= 4) opreg -= 4; } else w = osz(x);
        return wr(c, opreg, w, 0);
    case F_LEA: {
        int base = x->sib ? x->sibbase : x->rm, idx = x->sib ? x->sibindex : -1;
        if (x->riprel) t = x->riptarget >= k->fn && x->riptarget < k->end;
        else if (base == RSP || (base >= 0 && ((c->fp | c->pz) >> base & 1))) return T_RSP_ALIAS;
        else t = (base >= 0 && (c->r >> base & 1)) || (idx >= 0 && (c->r >> idx & 1));
        return wr(c, x->reg, osz(x), t);
    }
    case F_MUL:
        if (mk && (e = load(c, mk, off, w, &t))) return e;
        if (op == 0xF6) return wr(c, 0, 2, t);
        return (e = wr(c, 0, osz(x), t)) ? e : wr(c, 2, osz(x), t);
    case F_BSWAP:
        return wr(c, opreg, osz(x), t);
    case F_XCHG: case F_XADD: case F_CMPXCHG:
        if (mk && (e = load(c, mk, off, w, &t))) return e;
        if (mk && (e = store(c, mk, off, w, t))) return e;
        if (!mk && (e = wr(c, x->rm, w, t))) return e;
        return wr(c, f == F_CMPXCHG ? 0 : x->reg, w, t);
    case F_XCHG_AX:
        if (op == 0x90 && !(x->rex & 1)) return 0;
        return (e = wr(c, 0, osz(x), t)) ? e : wr(c, opreg, osz(x), t);
    case F_PUSH: case F_PUSHI: case F_PUSHM:
        w = x->p66 ? 2 : 8;
        if (f == F_PUSHI) t = 0;
        if (mk && (e = load(c, mk, off, w, &t))) return e;
        c->d -= w;
        fs_store(c, c->d, w, 0, 0);
        return sset(c, c->d, w, t);
    case F_POP: case F_POPF: case F_POPM:
        w = x->p66 ? 2 : 8;
        if (fs_hit(c, c->d, w) >= 0) return T_RSP_ALIAS;
        t = sget(c, c->d, w);
        c->d += w;
        if (f == F_POPF) return 0;
        if (f == F_POP) return wr(c, opreg, w, t);
        mk = mem(x, at, c, &off);
        return mk ? store(c, mk, off, w, t) : wr(c, x->rm, w, t);
    case F_JCC: case F_JMP: case F_CALL: {
        uint64_t tg = (uint64_t)objc_x86_rel_target(at, x0, ip);
        size_t lo = 0, hi = k->n;
        *fall = f != F_JMP;
        if (f == F_CALL) return tg >= k->fn && tg < k->end ? T_CALL : live(c) ? T_CALL : 0;
        if (tg < k->fn || tg >= k->end) return live(c) ? T_EXIT : 0;
        while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (k->x[m].next <= tg) lo = m + 1; else hi = m; }
        if (lo >= k->n || k->x[lo].next - (uint64_t)k->x[lo].len != tg) return T_UNDECIDABLE;
        *to = (long)lo;
        return 0;
    }
    case F_RET:
        *fall = 0;
        { int q; for (q = 0; q < c->nfs; q++) if (c->fs[q].off + 8 > (c->d < 0 ? c->d : 0)) return T_RET; }
        return c->r || c->fp || c->pz || sany(c, c->d < 0 ? c->d : 0) ? T_RET : 0;
    }
    return T_UNDECIDABLE;
}

/* Whether a successor's state grew (1), stayed (0), or meets another rsp delta (T_MERGE, as a negative). */
static int join(St *to, const St *from) {
    int i, grew = 0;
    if (!to->on) { *to = *from; return 1; }
    if (to->d != from->d) return -T_MERGE;
    if ((to->r | from->r) != to->r) { to->r |= from->r; grew = 1; }
    {
        int r, a, b2;
        uint16_t pz = (uint16_t)(to->pz | from->pz);
        for (r = 0; r < 16; r++) {
            int ft = to->fp >> r & 1, ff = from->fp >> r & 1;
            if ((ft || ff) && !(ft && ff && to->fd[r] == from->fd[r])) { pz |= (uint16_t)(1u << r); }
        }
        if (pz != to->pz || (to->fp & ~pz) != to->fp) { to->fp &= (uint16_t)~pz; to->pz = pz; grew = 1; }
        for (a = 0; a < to->nfs; a++) {
            int same = 0;
            for (b2 = 0; b2 < from->nfs; b2++)
                if (from->fs[b2].off == to->fs[a].off && from->fs[b2].d == to->fs[a].d && from->fs[b2].pz == to->fs[a].pz) same = 1;
            if (!same && !to->fs[a].pz) { to->fs[a].pz = 1; grew = 1; }
        }
        for (b2 = 0; b2 < from->nfs; b2++) {
            int found = 0;
            for (a = 0; a < to->nfs; a++) if (to->fs[a].off == from->fs[b2].off) found = 1;
            if (!found) { if (to->nfs == 16) return -T_UNDECIDABLE; to->fs[to->nfs] = from->fs[b2]; to->fs[to->nfs++].pz = 1; grew = 1; }
        }
    }
    for (i = 0; i < NB; i++) if ((to->s[i] | from->s[i]) != to->s[i]) { to->s[i] |= from->s[i]; grew = 1; }
    return grew;
}

int objc_tail_taint(const uint8_t *code, uint64_t fn, uint64_t start, uint64_t end, uint64_t andmax, uint64_t *sink) {
    Ctx k;
    size_t cap = 0, i, nb = 0, *blk = NULL, *first = NULL, *work = NULL, nw = 0;
    uint8_t *lead = NULL, *queued = NULL;
    St *st = NULL, cur;
    uint64_t ip;
    int rule = T_UNDECIDABLE;
    memset(&k, 0, sizeof k);
    k.code = code; k.fn = fn; k.start = start; k.end = end; k.andmax = andmax;
    *sink = fn;
    for (ip = fn; code && ip < start; ip = k.x[k.n++].next) {
        if (k.n == cap) {
            ObjcIns *g = cap < MAXINS ? realloc(k.x, (cap = cap ? cap * 2 : 256) * sizeof *g) : NULL;
            if (!g) goto out;
            k.x = g;
        }
        if (objc_x86_decode(code + (ip - fn), (size_t)(start - ip), ip, &k.x[k.n])) { *sink = ip; goto out; }
    }
    if (!code || !k.n || ip != start) goto out;
    lead = calloc(k.n + 1, 1); blk = malloc(k.n * sizeof *blk);
    if (!lead || !blk) goto out;
    lead[0] = 1;
    for (i = 0; i < k.n; i++) {
        St z;
        int fall;
        long to;
        memset(&z, 0, sizeof z);
        if (step(&k, &z, i, &fall, &to) == T_UNDECIDABLE) { *sink = k.x[i].next - (uint64_t)k.x[i].len; goto out; }
        if (to >= 0) lead[to] = 1;
        if (to >= 0 || !fall) lead[i + 1] = 1;
    }
    for (i = 0; i < k.n; i++) { if (lead[i]) nb++; blk[i] = nb - 1; }
    if (nb > MAXBLK) goto out;
    st = calloc(nb, sizeof *st); first = malloc(nb * sizeof *first); work = malloc(nb * sizeof *work);
    queued = calloc(nb, 1);
    if (!st || !first || !work || !queued) goto out;
    for (i = k.n; i-- > 0;) first[blk[i]] = i;
    st[0].on = 1; work[nw++] = 0; queued[0] = 1;
    rule = T_OK;
    while (nw && rule == T_OK) {
        size_t b = work[--nw];
        queued[b] = 0;
        cur = st[b];
        for (i = first[b]; i < k.n && blk[i] == b && rule == T_OK; i++) {
            int fall, g;
            long to;
            size_t s[2], ns = 0, q;
            if ((rule = step(&k, &cur, i, &fall, &to))) { *sink = k.x[i].next - (uint64_t)k.x[i].len; break; }
            if (fall && i + 1 < k.n && lead[i + 1]) s[ns++] = blk[i + 1];
            if (to >= 0) s[ns++] = blk[to];
            for (q = 0; q < ns; q++) {
                if ((g = join(&st[s[q]], &cur)) < 0) { rule = -g; *sink = k.x[i].next - (uint64_t)k.x[i].len; break; }
                if (g && !queued[s[q]]) { queued[s[q]] = 1; work[nw++] = s[q]; }
            }
            if (fall && i + 1 >= k.n) { rule = T_UNDECIDABLE; *sink = k.x[i].next - (uint64_t)k.x[i].len; }
        }
    }
out:
    free(k.x); free(lead); free(blk); free(st); free(first); free(work); free(queued);
    return rule;
}
