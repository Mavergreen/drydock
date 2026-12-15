/* mkbindstream -- hand-built bind streams for tests/import_redirect_test.sh.
 *
 *   mkbindstream set IN OUT bind|weak|lazy TOKEN...
 *   mkbindstream info FILE
 *   mkbindstream noexports IN OUT
 *   mkbindstream nlist FILE SYMBOL
 *   mkbindstream desc FILE SYMBOL
 *   mkbindstream alias IN OUT
 *   mkbindstream dump FILE bind|weak|lazy
 *   mkbindstream clearflag IN OUT HEX
 *   mkbindstream indr IN OUT SYMBOL
 *   mkbindstream stubs FILE
 *   mkbindstream renameseg IN OUT INDEX NAME
 *
 * `set` writes the stream the tokens spell at the end of IN (8-aligned),
 * points LC_DYLD_INFO's offset and size at exactly it -- no padding after, so
 * a stream that must grow has no slack to grow into -- and extends __LINKEDIT
 * over it. Every other byte of IN is kept. Tokens:
 *
 *   ord:N        SET_DYLIB_ORDINAL, the shortest form (IMM up to 15)
 *   flat         SET_DYLIB_SPECIAL_IMM, flat lookup
 *   special:N    SET_DYLIB_SPECIAL_IMM with ordinal N, -8..0 (0 self, -1 main, -2 flat, -3 weak lookup)
 *   sym:NAME     SET_SYMBOL_TRAILING_FLAGS_IMM, no flags
 *   wsym:NAME    SET_SYMBOL_TRAILING_FLAGS_IMM, WEAK_IMPORT
 *   ann:NAME     SET_SYMBOL_TRAILING_FLAGS_IMM, NON_WEAK_DEFINITION (0x48), no DO_BIND
 *   type:N       SET_TYPE_IMM
 *   seg:S:OFF    SET_SEGMENT_AND_OFFSET_ULEB
 *   do           DO_BIND
 *   done         DONE
 *   copy         the stream's own bytes, through its last that is not 0
 *   ordfirst     copy, with each program's ordinal opcode moved to its start,
 *                which keeps every program's offset
 *
 * `info` prints `bind OFF SIZE`, `weak ...`, `lazy ...`, `linkedit FILESIZE`
 * and `flags HEX` (the mach header's), one per line. `noexports` zeroes
 * LC_DYLD_INFO's export offset and size, so the image has no export trie left
 * to read. `nlist` prints the library
 * ordinal the symbol table's undefined SYMBOL records, and `desc` its whole
 * n_desc in hex. `alias` points the
 * weak-bind table at the bind stream's own bytes, which no linker does and a
 * hostile file can. `dump` prints a stream's bytes as lowercase hex on one
 * line. `clearflag` clears the mach header flag bits HEX. `indr` makes the
 * symbol table's defined external SYMBOL an N_INDR, a re-export, which
 * ld64.lld cannot be asked for. `stubs` follows each lazy program's slot to
 * the stub-helper entry its initial value points at, and prints
 * `PROGRAM SYMBOL HELPER-OPERAND` for each, then `stubs N ok`, or exits 1 when
 * an entry's operand (x86_64's pushq, arm64's literal) is not its program's
 * offset in the lazy stream. `renameseg` renames the INDEXth LC_SEGMENT_64
 * (from 0) and its sections, and no other. Self-contained on
 * purpose: a fixture builder that shared the code under test could not catch
 * its mistakes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#ifndef CPU_TYPE_ARM64
#define CPU_TYPE_ARM64 (CPU_TYPE_ARM | CPU_ARCH_ABI64)
#endif

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)len + 4096 + 65536);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) { perror(path); exit(2); }
    fclose(f);
    *n = (size_t)len;
    return b;
}

static void find(uint8_t *b, struct dyld_info_command **di, struct segment_command_64 **le) {
    struct mach_header_64 *h = (struct mach_header_64 *)b;
    uint8_t *p = b + sizeof *h;
    *di = NULL; *le = NULL;
    if (h->magic != MH_MAGIC_64) { fprintf(stderr, "not a thin 64-bit Mach-O\n"); exit(2); }
    for (uint32_t i = 0; i < h->ncmds; i++) {
        struct load_command *lc = (struct load_command *)p;
        if (lc->cmd == LC_DYLD_INFO || lc->cmd == LC_DYLD_INFO_ONLY)
            *di = (struct dyld_info_command *)p;
        if (lc->cmd == LC_SEGMENT_64 &&
            strncmp(((struct segment_command_64 *)p)->segname, "__LINKEDIT", 16) == 0)
            *le = (struct segment_command_64 *)p;
        p += lc->cmdsize;
    }
    if (!*di || !*le) { fprintf(stderr, "no LC_DYLD_INFO or no __LINKEDIT\n"); exit(2); }
}

static size_t uleb(uint8_t *p, uint64_t v) {
    size_t n = 0;
    do {
        uint8_t byte = v & 0x7f;
        v >>= 7;
        if (v) byte |= 0x80;
        p[n++] = byte;
    } while (v);
    return n;
}

static uint64_t uleb_rd(const uint8_t **p, const uint8_t *end) {
    uint64_t v = 0;
    int s = 0;
    while (*p < end) {
        uint8_t c = *(*p)++;
        if (s < 64) v |= (uint64_t)(c & 0x7f) << s;
        s += 7;
        if (!(c & 0x80)) break;
    }
    return v;
}

/* `stubs`: every lazy program against the stub-helper entry that names it. */
static int stubs(uint8_t *b, size_t n) {
    struct mach_header_64 *h = (struct mach_header_64 *)b;
    struct segment_command_64 *segs[16];
    struct section_64 *helper = NULL;
    struct dyld_info_command *di;
    struct segment_command_64 *le;
    int nseg = 0, bad = 0, count = 0;
    uint8_t *p = b + sizeof *h;
    find(b, &di, &le);
    for (uint32_t i = 0; i < h->ncmds; i++, p += ((struct load_command *)p)->cmdsize) {
        struct segment_command_64 *sc = (struct segment_command_64 *)p;
        if (sc->cmd != LC_SEGMENT_64) continue;
        if (nseg < 16) segs[nseg++] = sc;
        struct section_64 *sect = (struct section_64 *)(sc + 1);
        for (uint32_t k = 0; k < sc->nsects; k++)
            if (strncmp(sect[k].sectname, "__stub_helper", 16) == 0) helper = &sect[k];
    }
    if (!helper) { fprintf(stderr, "no __stub_helper section\n"); return 2; }
    if ((uint64_t)di->lazy_bind_off + di->lazy_bind_size > n) { fprintf(stderr, "lazy stream past the end\n"); return 2; }
    const uint8_t *s = b + di->lazy_bind_off, *q = s, *end = s + di->lazy_bind_size;
    uint32_t program = 0;
    int seg = -1;
    uint64_t off = 0;
    const char *sym = "?";
    while (q < end) {
        uint8_t op = *q & BIND_OPCODE_MASK, imm = *q & BIND_IMMEDIATE_MASK;
        q++;
        switch (op) {
        case BIND_OPCODE_DONE: program = (uint32_t)(q - s); break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB: case BIND_OPCODE_SET_ADDEND_SLEB:
            uleb_rd(&q, end); break;
        case BIND_OPCODE_ADD_ADDR_ULEB: off += uleb_rd(&q, end); break;
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM:
            sym = (const char *)q;
            while (q < end && *q) q++;
            q++;
            break;
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB: seg = imm; off = uleb_rd(&q, end); break;
        case BIND_OPCODE_DO_BIND: {
            count++;
            if (seg < 0 || seg >= nseg || off + 8 > segs[seg]->filesize) {
                printf("%u %s: no slot (segment %d offset 0x%llx)\n", program, sym, seg, (unsigned long long)off);
                bad++;
                break;
            }
            uint64_t v = *(uint64_t *)(b + segs[seg]->fileoff + off);
            off += 8;
            uint64_t entry = h->cputype == CPU_TYPE_ARM64 ? 12 : 10;
            if (v < helper->addr || v + entry > helper->addr + helper->size) {
                printf("%u %s: slot holds 0x%llx, outside __stub_helper\n", program, sym, (unsigned long long)v);
                bad++;
                break;
            }
            const uint8_t *e = b + helper->offset + (v - helper->addr);
            uint32_t operand;
            if (h->cputype == CPU_TYPE_X86_64 && e[0] == 0x68) memcpy(&operand, e + 1, 4);
            else if (h->cputype == CPU_TYPE_ARM64 && *(const uint32_t *)e == 0x18000050) memcpy(&operand, e + 8, 4);
            else { printf("%u %s: not a stub-helper entry this reads\n", program, sym); bad++; break; }
            printf("%u %s %u\n", program, sym, operand);
            if (operand != program) bad++;
            break;
        }
        case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM: case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM:
        case BIND_OPCODE_SET_TYPE_IMM: break;
        default: printf("lazy opcode 0x%02x this does not read\n", op); return 1;
        }
    }
    if (bad) { printf("stubs %d of %d wrong\n", bad, count); return 1; }
    printf("stubs %d ok\n", count);
    return 0;
}

int main(int argc, char **argv) {
    size_t n;
    struct dyld_info_command *di;
    struct segment_command_64 *le;
    if (argc == 3 && strcmp(argv[1], "info") == 0) {
        uint8_t *b = slurp(argv[2], &n);
        find(b, &di, &le);
        printf("bind %u %u\nweak %u %u\nlazy %u %u\nlinkedit %llu\nflags 0x%x\n",
               di->bind_off, di->bind_size, di->weak_bind_off, di->weak_bind_size,
               di->lazy_bind_off, di->lazy_bind_size, (unsigned long long)le->filesize,
               ((struct mach_header_64 *)b)->flags);
        return 0;
    }
    if (argc == 6 && strcmp(argv[1], "renameseg") == 0) {
        uint8_t *b = slurp(argv[2], &n);
        struct mach_header_64 *h = (struct mach_header_64 *)b;
        uint8_t *p = b + sizeof *h;
        int want = atoi(argv[4]), seg = 0, done = 0;
        char name[16];
        memset(name, 0, sizeof name);
        strncpy(name, argv[5], sizeof name);
        for (uint32_t i = 0; i < h->ncmds && !done; i++, p += ((struct load_command *)p)->cmdsize) {
            struct segment_command_64 *sc = (struct segment_command_64 *)p;
            if (sc->cmd != LC_SEGMENT_64 || seg++ != want) continue;
            struct section_64 *sect = (struct section_64 *)(sc + 1);
            memcpy(sc->segname, name, 16);
            for (uint32_t k = 0; k < sc->nsects; k++) memcpy(sect[k].segname, name, 16);
            done = 1;
        }
        if (!done) { fprintf(stderr, "no segment %d\n", want); return 1; }
        FILE *f = fopen(argv[3], "wb");
        if (!f || fwrite(b, 1, n, f) != n || fclose(f) != 0) { perror(argv[3]); return 2; }
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "stubs") == 0) {
        uint8_t *b = slurp(argv[2], &n);
        return stubs(b, n);
    }
    if (argc == 5 && strcmp(argv[1], "indr") == 0) {
        uint8_t *b = slurp(argv[2], &n);
        struct mach_header_64 *h = (struct mach_header_64 *)b;
        uint8_t *p = b + sizeof *h;
        int found = 0;
        for (uint32_t i = 0; i < h->ncmds; i++, p += ((struct load_command *)p)->cmdsize) {
            struct symtab_command *st = (struct symtab_command *)p;
            if (st->cmd != LC_SYMTAB) continue;
            struct nlist_64 *nl = (struct nlist_64 *)(b + st->symoff);
            for (uint32_t k = 0; k < st->nsyms; k++) {
                if ((nl[k].n_type & N_TYPE) != N_SECT || !(nl[k].n_type & N_EXT)) continue;
                if (strcmp((char *)b + st->stroff + nl[k].n_un.n_strx, argv[4]) != 0) continue;
                nl[k].n_type = N_INDR | N_EXT;
                nl[k].n_sect = NO_SECT;
                nl[k].n_value = nl[k].n_un.n_strx;
                found = 1;
            }
        }
        if (!found) { fprintf(stderr, "no defined external %s\n", argv[4]); return 1; }
        FILE *f = fopen(argv[3], "wb");
        if (!f || fwrite(b, 1, n, f) != n || fclose(f) != 0) { perror(argv[3]); return 2; }
        return 0;
    }
    if (argc == 4 && (strcmp(argv[1], "nlist") == 0 || strcmp(argv[1], "desc") == 0)) {
        uint8_t *b = slurp(argv[2], &n);
        struct mach_header_64 *h = (struct mach_header_64 *)b;
        uint8_t *p = b + sizeof *h;
        for (uint32_t i = 0; i < h->ncmds; i++, p += ((struct load_command *)p)->cmdsize) {
            struct symtab_command *st = (struct symtab_command *)p;
            if (st->cmd != LC_SYMTAB) continue;
            struct nlist_64 *nl = (struct nlist_64 *)(b + st->symoff);
            for (uint32_t k = 0; k < st->nsyms; k++) {
                if ((nl[k].n_type & N_TYPE) != N_UNDF || !(nl[k].n_type & N_EXT)) continue;
                if (strcmp((char *)b + st->stroff + nl[k].n_un.n_strx, argv[3]) != 0) continue;
                if (argv[1][0] == 'd') printf("%x\n", nl[k].n_desc);
                else printf("%d\n", GET_LIBRARY_ORDINAL(nl[k].n_desc));
                return 0;
            }
        }
        fprintf(stderr, "no undefined %s\n", argv[3]);
        return 1;
    }
    if (argc == 4 && strcmp(argv[1], "dump") == 0) {
        uint8_t *b = slurp(argv[2], &n);
        uint32_t off, size;
        find(b, &di, &le);
        if (strcmp(argv[3], "bind") == 0)      { off = di->bind_off;      size = di->bind_size; }
        else if (strcmp(argv[3], "weak") == 0) { off = di->weak_bind_off; size = di->weak_bind_size; }
        else if (strcmp(argv[3], "lazy") == 0) { off = di->lazy_bind_off; size = di->lazy_bind_size; }
        else { fprintf(stderr, "unknown stream '%s'\n", argv[3]); return 2; }
        if ((uint64_t)off + size > n) { fprintf(stderr, "stream past the end of the file\n"); return 2; }
        for (uint32_t i = 0; i < size; i++) printf("%02x", b[off + i]);
        printf("\n");
        return 0;
    }
    if (argc == 5 && strcmp(argv[1], "clearflag") == 0) {
        uint8_t *b = slurp(argv[2], &n);
        unsigned long bits = strtoul(argv[4], NULL, 16);
        if (n < sizeof(struct mach_header_64) || ((struct mach_header_64 *)b)->magic != MH_MAGIC_64) {
            fprintf(stderr, "not a thin 64-bit Mach-O\n");
            return 2;
        }
        ((struct mach_header_64 *)b)->flags &= ~(uint32_t)bits;
        FILE *f = fopen(argv[3], "wb");
        if (!f || fwrite(b, 1, n, f) != n || fclose(f) != 0) { perror(argv[3]); return 2; }
        return 0;
    }
    if (argc == 4 && (strcmp(argv[1], "noexports") == 0 || strcmp(argv[1], "alias") == 0)) {
        uint8_t *b = slurp(argv[2], &n);
        find(b, &di, &le);
        if (argv[1][0] == 'n') {
            di->export_off = 0;
            di->export_size = 0;
        } else {
            di->weak_bind_off = di->bind_off;
            di->weak_bind_size = di->bind_size;
        }
        FILE *f = fopen(argv[3], "wb");
        if (!f || fwrite(b, 1, n, f) != n || fclose(f) != 0) { perror(argv[3]); return 2; }
        return 0;
    }
    if (argc < 5 || strcmp(argv[1], "set") != 0) {
        fprintf(stderr, "usage: mkbindstream set IN OUT bind|weak|lazy TOKEN... | info FILE | noexports IN OUT | nlist FILE SYMBOL | desc FILE SYMBOL | alias IN OUT | dump FILE bind|weak|lazy | clearflag IN OUT HEX | indr IN OUT SYMBOL | stubs FILE | renameseg IN OUT INDEX NAME\n");
        return 2;
    }
    uint8_t *b = slurp(argv[2], &n);
    find(b, &di, &le);
    if (le->fileoff + le->filesize != n) { fprintf(stderr, "__LINKEDIT does not end the file\n"); return 2; }
    size_t at = (n + 7) & ~(size_t)7, o = at;
    memset(b + n, 0, at - n);
    for (int i = 5; i < argc; i++) {
        const char *t = argv[i];
        unsigned a;
        int sp;
        unsigned long long off;
        if (strncmp(t, "ord:", 4) == 0 && sscanf(t + 4, "%u", &a) == 1) {
            if (a <= 15) b[o++] = (uint8_t)(BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | a);
            else { b[o++] = BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB; o += uleb(b + o, a); }
        } else if (strncmp(t, "sym:", 4) == 0 || strncmp(t, "wsym:", 5) == 0 ||
                   strncmp(t, "ann:", 4) == 0) {
            const char *name = strchr(t, ':') + 1;
            uint8_t flags = t[0] == 'w' ? BIND_SYMBOL_FLAGS_WEAK_IMPORT
                          : t[0] == 'a' ? BIND_SYMBOL_FLAGS_NON_WEAK_DEFINITION : 0;
            b[o++] = (uint8_t)(BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM | flags);
            size_t l = strlen(name) + 1;
            memcpy(b + o, name, l);
            o += l;
        } else if (strncmp(t, "type:", 5) == 0 && sscanf(t + 5, "%u", &a) == 1) {
            b[o++] = (uint8_t)(BIND_OPCODE_SET_TYPE_IMM | a);
        } else if (strncmp(t, "seg:", 4) == 0 && sscanf(t + 4, "%u:%llx", &a, &off) == 2) {
            b[o++] = (uint8_t)(BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | a);
            o += uleb(b + o, off);
        } else if (strcmp(t, "flat") == 0) {
            b[o++] = (uint8_t)(BIND_OPCODE_SET_DYLIB_SPECIAL_IMM |
                               (BIND_SPECIAL_DYLIB_FLAT_LOOKUP & BIND_IMMEDIATE_MASK));
        } else if (strncmp(t, "special:", 8) == 0 && sscanf(t + 8, "%d", &sp) == 1 && sp >= -8 && sp <= 0) {
            b[o++] = (uint8_t)(BIND_OPCODE_SET_DYLIB_SPECIAL_IMM | (sp & BIND_IMMEDIATE_MASK));
        } else if (strcmp(t, "do") == 0) {
            b[o++] = BIND_OPCODE_DO_BIND;
        } else if (strcmp(t, "done") == 0) {
            b[o++] = BIND_OPCODE_DONE;
        } else if (strcmp(t, "ordfirst") == 0) {
            uint32_t from = di->lazy_bind_off, len = di->lazy_bind_size, p = 0;
            if ((uint64_t)from + len > n || len > 60000) { fprintf(stderr, "stream to copy does not fit\n"); return 2; }
            const uint8_t *src = b + from;
            uint8_t *tmp = malloc(len);
            while (len && src[len - 1] == 0) len--;
            while (p < len) {
                uint32_t q = p, ord = 0, ordlen = 0, m = 0;
                while (q < len && src[q] != BIND_OPCODE_DONE) {
                    uint8_t op = src[q] & BIND_OPCODE_MASK;
                    uint32_t at = q++;
                    if (op == BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM) { while (src[q]) q++; q++; }
                    else if (op == BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB || op == BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB) { while (src[q] & 0x80) q++; q++; }
                    if (op == BIND_OPCODE_SET_DYLIB_ORDINAL_IMM || op == BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB ||
                        op == BIND_OPCODE_SET_DYLIB_SPECIAL_IMM) { ord = at; ordlen = q - at; }
                }
                q++;   /* the DONE */
                if (ordlen) { memcpy(tmp + m, src + ord, ordlen); m += ordlen; }
                for (uint32_t r = p; r < q; r++)
                    if (!ordlen || r < ord || r >= ord + ordlen) tmp[m++] = src[r];
                memcpy(b + o, tmp, m);
                o += m;
                p = q;
            }
            free(tmp);
        } else if (strcmp(t, "copy") == 0) {
            uint32_t from = argv[4][0] == 'b' ? di->bind_off : argv[4][0] == 'w' ? di->weak_bind_off : di->lazy_bind_off;
            uint32_t len = argv[4][0] == 'b' ? di->bind_size : argv[4][0] == 'w' ? di->weak_bind_size : di->lazy_bind_size;
            if ((uint64_t)from + len > n || len > 60000) { fprintf(stderr, "stream to copy does not fit\n"); return 2; }
            while (len && b[from + len - 1] == 0) len--;
            memmove(b + o, b + from, len);
            o += len;
        } else {
            fprintf(stderr, "unknown token '%s'\n", t);
            return 2;
        }
        if (o - at > 60000) { fprintf(stderr, "stream too long\n"); return 2; }
    }
    uint32_t *off_f, *size_f;
    if (strcmp(argv[4], "bind") == 0)      { off_f = &di->bind_off;      size_f = &di->bind_size; }
    else if (strcmp(argv[4], "weak") == 0) { off_f = &di->weak_bind_off; size_f = &di->weak_bind_size; }
    else if (strcmp(argv[4], "lazy") == 0) { off_f = &di->lazy_bind_off; size_f = &di->lazy_bind_size; }
    else { fprintf(stderr, "unknown stream '%s'\n", argv[4]); return 2; }
    *off_f = (uint32_t)at;
    *size_f = (uint32_t)(o - at);
    le->filesize = o - le->fileoff;
    if (le->vmsize < ((le->filesize + 0xfff) & ~0xfffULL)) le->vmsize = (le->filesize + 0xfff) & ~0xfffULL;
    FILE *f = fopen(argv[3], "wb");
    if (!f || fwrite(b, 1, o, f) != o || fclose(f) != 0) { perror(argv[3]); return 2; }
    return 0;
}
