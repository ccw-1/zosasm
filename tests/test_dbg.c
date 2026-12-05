/* test_dbg.c - debug information of -g: MD5, host paths, the .dbg ELF/DWARF
 * and the GOFF link module appended to the object (DESIGN.md 21). */
#include <stdlib.h>
#include <string.h>

#include "../src/asm.h"
#include "../src/dbg.h"
#include "../src/ebcdic.h"
#include "../src/goff.h"
#include "../src/md5.h"
#include "testlib.h"

static void md5_hex(const void *p, size_t n, char out[33]) {
    Md5 c;
    uint8_t d[16];
    int i;
    md5_init(&c);
    md5_update(&c, p, n);
    md5_final(&c, d);
    for (i = 0; i < 16; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static void test_md5(void) {
    char h[33];
    char *big;
    Md5 c;
    uint8_t d[16];
    int i;
    md5_hex("", 0, h);
    CHECK_STR(h, "d41d8cd98f00b204e9800998ecf8427e");
    md5_hex("abc", 3, h);
    CHECK_STR(h, "900150983cd24fb0d6963f7d28e17f72");
    md5_hex("message digest", 14, h);
    CHECK_STR(h, "f96b697d7cb7938d525a2f31aaf161d0");
    md5_hex("12345678901234567890123456789012345678901234567890123456789012345678901234567890", 80, h);
    CHECK_STR(h, "57edf4a22be3c955ac49da2e2107b67a");
    /* a million bytes fed in odd pieces */
    big = malloc(1000000);
    memset(big, 'a', 1000000);
    md5_init(&c);
    for (i = 0; i < 1000000; i += 7777) md5_update(&c, big + i, (size_t)(1000000 - i < 7777 ? 1000000 - i : 7777));
    md5_final(&c, d);
    for (i = 0; i < 16; i++) sprintf(h + 2 * i, "%02x", d[i]);
    CHECK_STR(h, "7707d6ae4e027c70eea2a935c2296f21");
    free(big);
}

static void test_paths(void) {
    DbgOptions o;
    char *p;
    memset(&o, 0, sizeof o);
    o.cwd = "/home/me/proj";
    p = dbg_host_path(&o, "a.asm");
    CHECK_STR(p, "/home/me/proj/a.asm");
    free(p);
    p = dbg_host_path(&o, "./sub/../b.asm");
    CHECK_STR(p, "/home/me/proj/b.asm");
    free(p);
    p = dbg_host_path(&o, "/abs//x/./y.asm");
    CHECK_STR(p, "/abs/x/y.asm");
    free(p);
    o.gdir = "/u/ccw/tmp";
    p = dbg_host_path(&o, "sub/a.asm");
    CHECK_STR(p, "/u/ccw/tmp/sub/a.asm");
    free(p);
    p = dbg_host_path(&o, "../other/a.asm"); /* outside the directory */
    CHECK_STR(p, "/home/me/other/a.asm");
    free(p);
    vec_push(&o.map_from, "/home/me/other");
    vec_push(&o.map_to, "/u/ccw/other");
    p = dbg_host_path(&o, "../other/a.asm");
    CHECK_STR(p, "/u/ccw/other/a.asm");
    free(p);
}

/* ---- the .dbg ELF ---- */

static uint64_t be(const uint8_t *p, int n) {
    uint64_t v = 0;
    int i;
    for (i = 0; i < n; i++) v = (v << 8) | p[i];
    return v;
}

typedef struct {
    const uint8_t *b;
    size_t n, shoff, shnum, shstr;
} Elf;

static int elf_parse(Elf *e, const uint8_t *b, size_t n) {
    memset(e, 0, sizeof *e);
    e->b = b;
    e->n = n;
    if (n < 52 || memcmp(b, "\x7f" "ELF", 4) != 0) return 0;
    e->shoff = (size_t)be(b + 0x20, 4);
    e->shnum = (size_t)be(b + 0x30, 2);
    e->shstr = (size_t)be(b + 0x32, 2);
    return e->shoff + e->shnum * 40 <= n;
}
static uint32_t shf(const Elf *e, size_t i, int off) { return (uint32_t)be(e->b + e->shoff + i * 40 + (size_t)off, 4); }
static const char *shname(const Elf *e, size_t i) {
    return (const char *)e->b + shf(e, e->shstr, 16) + shf(e, i, 0);
}
static long find_sec(const Elf *e, const char *name) {
    size_t i;
    for (i = 1; i < e->shnum; i++)
        if (!strcmp(shname(e, i), name)) return (long)i;
    return -1;
}

/* value of the symbol with this name or prefix, -1 when absent; *nm gets its full name */
static long sym_find(const Elf *e, const char *prefix, const char **nm) {
    long st = find_sec(e, ".symtab");
    size_t i, n;
    const char *strs;
    if (st < 0) return -1;
    strs = (const char *)e->b + shf(e, shf(e, (size_t)st, 24), 16);
    n = shf(e, (size_t)st, 20) / 16;
    for (i = 0; i < n; i++) {
        const uint8_t *s = e->b + shf(e, (size_t)st, 16) + i * 16;
        const char *name = strs + be(s, 4);
        if (!strncmp(name, prefix, strlen(prefix))) {
            if (nm) *nm = name;
            return (long)be(s + 4, 4);
        }
    }
    return -1;
}

static int contains(const uint8_t *h, size_t n, const char *x, size_t xn) {
    size_t i;
    for (i = 0; i + xn <= n; i++)
        if (!memcmp(h + i, x, xn)) return 1;
    return 0;
}

static Module *assemble(const char *src, uint8_t **obj, size_t *olen) {
    Reporter *rep = rep_new(0);
    char err[256];
    Module *m = asm_assemble_text("t.asm", src, strlen(src), rep);
    if (!m) {
        rep_print(rep, stdout, 0);
        return NULL;
    }
    *obj = module_emit(m, olen, err, sizeof err);
    if (!*obj) printf("emit: %s\n", err);
    return m;
}

static const char *const PROG = "PB       CSECT\n"
                                "         USING *,15\n"
                                "START    LR    1,1\n"
                                "         LA    2,FLD\n"
                                "         BR    14\n"
                                "FLD      DC    F'1'\n"
                                "TXT      DC    CL10'abc'\n"
                                "         END\n";

static void test_build(void) {
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(PROG, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    const char *nm = NULL;
    long v, s;
    const char *perr = NULL;
    GoffModule *g1, *g2;
    size_t k;
    int found_dbgname = 0, found_map = 0, found_lit = 0;
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/home/me/proj";
    o.gdir = "/u/ccw/dbg";
    o.main_file = "t.asm";
    o.dbg_path = "/u/ccw/dbg/t.dbg";
    o.producer = "test 1";
    CHECK_MSG(dbg_build(m, obj, olen, &o, &r, err, sizeof err), "dbg_build: %s", err);
    if (!r.elf) return;

    /* ELF32, big endian, ET_REL, EM_S390 */
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    CHECK(r.elf[4] == 1 && r.elf[5] == 2);
    CHECK(be(r.elf + 16, 2) == 1 && be(r.elf + 18, 2) == 22);
    CHECK(e.shoff % 8 == 0); /* z/OS libelf rejects an unaligned section header table */
    CHECK(find_sec(&e, ".text") == 1);
    CHECK(find_sec(&e, ".debug_info") > 0);
    CHECK(find_sec(&e, ".debug_line") > 0);
    CHECK(find_sec(&e, ".debug_abbrev") > 0);
    CHECK(find_sec(&e, ".debug_aranges") > 0);
    CHECK(find_sec(&e, ".debug_pubnames") > 0);
    CHECK(find_sec(&e, ".debug_srcfiles") > 0);
    CHECK(find_sec(&e, ".rel.debug_info") > 0);
    CHECK(find_sec(&e, ".debug_frame") == -1); /* no DWCFI: no FDE, so LLDB keeps its DSA-chain plan */
    CHECK(find_sec(&e, ".strtab") > 0 && find_sec(&e, ".symtab") > 0);
    CHECK(shf(&e, 1, 4) == 8); /* .text is NOBITS */
    /* DWARF 4 unit, big endian, address size 8 */
    s = find_sec(&e, ".debug_info");
    if (s > 0) {
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        CHECK(be(d + 4, 2) == 4);
        CHECK(d[10] == 8);
        CHECK(shf(&e, (size_t)s, 20) == be(d, 4) + 4);
        CHECK(contains(d, shf(&e, (size_t)s, 20), "test 1", 7));
        CHECK(contains(d, shf(&e, (size_t)s, 20), "/u/ccw/dbg", 10));
        CHECK(contains(d, shf(&e, (size_t)s, 20), "FLD", 4));
        CHECK(contains(d, shf(&e, (size_t)s, 20), "START", 6));
    }
    v = sym_find(&e, ".text_cu1_id", &nm);
    CHECK(v == 0 && nm);
    v = sym_find(&e, ".ADATA_", &nm);
    CHECK(v == 0 && nm && strlen(nm) == 7 + 32);

    /* the link module */
    CHECK(r.mod2_len > 0 && r.mod2_len % 80 == 0);
    g1 = goff_parse(obj, olen, &perr);
    CHECK(g1 != NULL);
    g2 = goff_parse(r.mod2, r.mod2_len, &perr);
    CHECK_MSG(g2 != NULL, "module 2: %s", perr ? perr : "");
    if (!g2) return;
    CHECK(g2->bytes == r.mod2_len);
    for (k = 0; k < g2->esds.n; k++) {
        const GoffESD *d = g2->esds.v[k];
        char nb[64];
        size_t i;
        for (i = 0; i < d->name_len && i < 63; i++) nb[i] = (char)za_to_latin1[d->name[i]];
        nb[i] = 0;
        if (!strcmp(nb, "D_@@ADBG_DBG")) found_dbgname = 1;
        if (!strcmp(nb, "D_@@ADBG_MAP")) found_map = 1;
        if (!strcmp(nb, "D_@@ADBG_LIT")) found_lit = 1;
    }
    CHECK(found_dbgname && found_map && found_lit);
    /* DBGNAME: 8 byte length, 16 byte signature = the ADATA symbol, the EBCDIC path of the .dbg, NUL */
    {
        uint32_t id = 0;
        int ok = 0;
        for (k = 0; k < g2->esds.n; k++) {
            const GoffESD *d = g2->esds.v[k];
            if (d->type == GOFF_PR && d->name_len == 7 && !memcmp(d->name, "\xC4\xC2\xC7\xD5\xC1\xD4\xC5", 7)) id = d->id; /* DBGNAME */
        }
        CHECK(id != 0);
        for (k = 0; k < g2->texts.n; k++) {
            const GoffText *t = &g2->texts.v[k];
            if (t->esdid != id) continue;
            ok = 1;
            CHECK(be(t->data, 8) == ((t->len + 7) & ~(size_t)7)); /* the padded length */
            {
                char hex[33], path[64];
                size_t i;
                for (i = 0; i < 16; i++) sprintf(hex + 2 * i, "%02X", t->data[8 + i]);
                CHECK(nm && !strcmp(nm + 7, hex));
                for (i = 0; 24 + i < t->len && i < 63; i++) path[i] = (char)za_to_latin1[t->data[24 + i]];
                path[i] = 0;
                CHECK_STR(path, "/u/ccw/dbg/t.dbg");
                CHECK(t->data[t->len - 1] == 0);
            }
        }
        CHECK(ok);
    }
    /* the same ELF inside the link module: class C_ADATAE9C3, text = 8 byte BE length + the file */
    {
        uint32_t id = 0;
        int ok = 0;
        for (k = 0; k < g2->esds.n; k++) {
            const GoffESD *d = g2->esds.v[k];
            size_t i;
            if (d->type != GOFF_ED || d->name_len != 11) continue;
            for (i = 0; i < 11 && (char)za_to_latin1[d->name[i]] == "C_ADATAE9C3"[i]; i++)
                ;
            if (i == 11) id = d->id;
        }
        CHECK(id != 0);
        for (k = 0; k < g2->texts.n; k++) {
            const GoffText *t = &g2->texts.v[k];
            if (t->esdid != id) continue;
            ok = 1;
            CHECK(t->len >= 8 && be(t->data, 8) == r.elf_len);
            CHECK(t->len == 8 + r.elf_len && !memcmp(t->data + 8, r.elf, r.elf_len));
        }
        CHECK(ok);
    }

    /* one ER per CSECT in the module: the section PB */
    {
        int er = 0;
        for (k = 0; k < g2->esds.n; k++)
            if (g2->esds.v[k]->type == GOFF_ER && g2->esds.v[k]->name_len == 2 && !memcmp(g2->esds.v[k]->name, "\xD7\xC2", 2)) er++;
        CHECK(er == 1);
    }
}

/* several CSECTs: the symbol of each gets its offset in the B_TEXT class of the module (the binder
 * concatenates them, doublewords), the addresses in the DWARF carry it too */
static void test_multi(void) {
    const char *src = "AA       CSECT\n"
                      "         LR    1,1\n"
                      "         LR    2,2\n"
                      "         LR    3,3\n"
                      "BB       CSECT\n"
                      "         LR    3,3\n"
                      "         DC    F'1'\n"
                      "CC       RSECT\n"
                      "         LR    5,5\n"
                      "         END\n";
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(src, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    long st;
    size_t i, n, nsym = 0;
    long vals[8];
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/w";
    o.main_file = "t.asm";
    o.dbg_path = "/w/t.dbg";
    o.producer = "test";
    CHECK(dbg_build(m, obj, olen, &o, &r, err, sizeof err));
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    st = find_sec(&e, ".symtab");
    n = shf(&e, (size_t)st, 20) / 16;
    for (i = 0; i < n; i++) {
        const uint8_t *s = r.elf + shf(&e, (size_t)st, 16) + i * 16;
        const char *strs = (const char *)r.elf + shf(&e, shf(&e, (size_t)st, 24), 16);
        if (!strncmp(strs + be(s, 4), ".text_cu1_id", 12) && nsym < 8) vals[nsym++] = (long)be(s + 4, 4);
    }
    CHECK(nsym == 3);
    if (nsym == 3) {
        CHECK(vals[0] == 0);  /* AA: 6 bytes */
        CHECK(vals[1] == 8);  /* BB */
        CHECK(vals[2] == 16); /* CC: BB is 8 bytes (LR, pad?, F) */
    }
    /* the line program: a set_address (DW_LNE_set_address, opcode 2, length 9) per sequence whose operand
     * is the offset of the section */
    {
        long s = find_sec(&e, ".debug_line");
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        size_t len = shf(&e, (size_t)s, 20), k;
        int seq = 0;
        long want[3] = {0, 8, 16};
        for (k = 0; k + 11 <= len; k++)
            if (d[k] == 0 && d[k + 1] == 9 && d[k + 2] == 2 && seq < 3) {
                CHECK_MSG((long)be(d + k + 3, 8) == want[seq], "sequence %d starts at %ld", seq, (long)be(d + k + 3, 8));
                seq++;
            }
        CHECK(seq == 3);
    }
}

/* a DSECT becomes a structure type (abbrev 8: name, byte_size) with a member (abbrev 9: name, type, offset)
 * for each data item; items of length 0 and code labels are left out */
static void test_dsect(void) {
    const char *src = "PB       CSECT\n"
                      "         LR    1,1\n"
                      "MYD      DSECT\n"
                      "F1       DS    F\n"
                      "C2       DS    CL6\n"
                      "Z0       DS    0H\n"
                      "H3       DS    2H\n"
                      "PB       CSECT\n"
                      "         END\n";
    static const uint8_t st_hdr[] = {8, 'M', 'Y', 'D', 0, 0, 0, 0, 14};
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(src, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    long s;
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/w";
    o.main_file = "t.asm";
    o.dbg_path = "/w/t.dbg";
    o.producer = "test";
    CHECK(dbg_build(m, obj, olen, &o, &r, err, sizeof err));
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    s = find_sec(&e, ".debug_info");
    CHECK(s > 0);
    if (s > 0) {
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        size_t len = shf(&e, (size_t)s, 20), k;
        long at = -1;
        for (k = 0; k + sizeof st_hdr <= len; k++)
            if (!memcmp(d + k, st_hdr, sizeof st_hdr)) at = (long)k;
        CHECK(at > 0);
        if (at > 0) {
            const uint8_t *p = d + at + sizeof st_hdr;
            CHECK(p[0] == 9 && !strcmp((const char *)p + 1, "F1"));
            CHECK(be(p + 4 + 4, 4) == 0); /* F1 at 0 */
            p += 12;
            CHECK(p[0] == 9 && !strcmp((const char *)p + 1, "C2"));
            CHECK(be(p + 4 + 4, 4) == 4);
            p += 12;
            CHECK(p[0] == 9 && !strcmp((const char *)p + 1, "H3"));
            CHECK(be(p + 4 + 4, 4) == 10);
            CHECK(p[12] == 0); /* the end of the children: no Z0 */
        }
    }
}

/* a USING of a DSECT with a base register: a lexical block over the range it holds (from the USING to
 * the DROP), with a variable of the structure type at register - offset (abbrev 10, 7, DW_OP_breg3) */
static void test_using(void) {
    const char *src = "PB       CSECT\n"
                      "         BALR  12,0\n"
                      "         USING *,12\n"
                      "         USING MYD,3\n"
                      "         LR    1,1\n"
                      "         DROP  3\n"
                      "         LR    2,2\n"
                      "OLD      USING MYD,4\n"
                      "         LR    1,1\n"
                      "MYD      DSECT\n"
                      "F1       DS    F\n"
                      "PB       CSECT\n"
                      "         END\n";
    /* block [2,4): MYD at r3; block [6,8): OLD at r4 */
    static const uint8_t b1[] = {10, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 4, 7, 'M', 'Y', 'D', 0};
    static const uint8_t b2[] = {10, 0, 0, 0, 0, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0, 8, 7, 'O', 'L', 'D', 0};
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(src, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    long s;
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/w";
    o.main_file = "t.asm";
    o.dbg_path = "/w/t.dbg";
    o.producer = "test";
    CHECK(dbg_build(m, obj, olen, &o, &r, err, sizeof err));
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    s = find_sec(&e, ".debug_info");
    CHECK(s > 0);
    if (s > 0) {
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        size_t len = shf(&e, (size_t)s, 20), k;
        int f1 = 0, f2 = 0;
        for (k = 0; k + sizeof b1 + 8 <= len; k++) {
            if (!memcmp(d + k, b1, sizeof b1)) {
                f1 = 1;
                CHECK(d[k + sizeof b1 + 4] == 2 && d[k + sizeof b1 + 5] == 0x73 && d[k + sizeof b1 + 6] == 0);
            }
            if (!memcmp(d + k, b2, sizeof b2)) {
                f2 = 1;
                CHECK(d[k + sizeof b2 + 5] == 0x74); /* DW_OP_breg4 */
            }
        }
        CHECK(f1 && f2);
    }
}


/* an EQU with a value is a variable with DW_AT_const_value (abbrev 11: name, type, sleb) */
static void test_equ(void) {
    const char *src = "PB       CSECT\n"
                      "         LR    1,1\n"
                      "LEN      EQU   12\n"
                      "NEG      EQU   -3\n"
                      "         END\n";
    static const uint8_t c1[] = {11, 'L', 'E', 'N', 0};
    static const uint8_t c2[] = {11, 'N', 'E', 'G', 0};
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(src, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    long s;
    int f1 = 0, f2 = 0;
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/w";
    o.main_file = "t.asm";
    o.dbg_path = "/w/t.dbg";
    o.producer = "test";
    CHECK(dbg_build(m, obj, olen, &o, &r, err, sizeof err));
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    s = find_sec(&e, ".debug_info");
    CHECK(s > 0);
    if (s > 0) {
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        size_t len = shf(&e, (size_t)s, 20), k;
        for (k = 0; k + 10 <= len; k++) {
            if (!memcmp(d + k, c1, sizeof c1) && d[k + 9] == 12) f1 = 1;
            if (!memcmp(d + k, c2, sizeof c2) && d[k + 9] == 0x7d) f2 = 1; /* sleb -3 */
        }
        CHECK(f1 && f2);
    }
}

/* a dependent USING is at the register of the USING it depends on, plus the distance */
static void test_dependent(void) {
    const char *src = "PB       CSECT\n"
                      "         LR    1,1\n"
                      "         USING OUT,3\n"
                      "         USING INN,MID\n"
                      "         LR    1,1\n"
                      "OUT      DSECT\n"
                      "A        DS    F\n"
                      "MID      DS    F\n"
                      "INN      DSECT\n"
                      "B        DS    F\n"
                      "PB       CSECT\n"
                      "         END\n";
    static const uint8_t v[] = {7, 'I', 'N', 'N', 0};
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(src, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    long s;
    int found = 0;
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/w";
    o.main_file = "t.asm";
    o.dbg_path = "/w/t.dbg";
    o.producer = "test";
    CHECK(dbg_build(m, obj, olen, &o, &r, err, sizeof err));
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    s = find_sec(&e, ".debug_info");
    CHECK(s > 0);
    if (s > 0) {
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        size_t len = shf(&e, (size_t)s, 20), k;
        for (k = 0; k + 12 <= len; k++)
            if (!memcmp(d + k, v, sizeof v)) {
                found = 1;
                CHECK(d[k + 9] == 2 && d[k + 10] == 0x73 && d[k + 11] == 4); /* DW_OP_breg3 4 */
            }
        CHECK(found);
    }
}

/* the GOFF form keeps the CFI in the .dbg: one FDE per CSECT whose initial location is the section's
 * offset in B_TEXT (the relocation is against .text_cu1_idN), and the DWCFI rules of the directives */
static void test_cfi_goff(void) {
    const char *src = "MAIN     CSECT\n"
                      "         AMODE 64\n"
                      "         LR    1,1\n"
                      "         DWCFI SAVE,14,112\n"
                      "         LR    2,2\n"
                      "         DWCFI SAME,2\n"
                      "         LR    3,3\n"
                      "         DWCFI CFA,15,160\n"
                      "         BR    14\n"
                      "SUB      CSECT\n"
                      "         AMODE 64\n"
                      "         LR    1,1\n"
                      "         DWCFI UNDEF,14\n"
                      "         BR    14\n"
                      "         END\n";
    static const uint8_t save[] = {0x11, 0x0E, 0xF0, 0x00}; /* offset_extended_sf r14, 112 */
    static const uint8_t same[] = {0x08, 0x02};             /* same_value r2 */
    static const uint8_t cfa[] = {0x12, 0x0F, 0xA0, 0x01};  /* def_cfa_sf r15, 160 */
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(src, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    long s;
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/w";
    o.main_file = "t.asm";
    o.dbg_path = "/w/t.dbg";
    o.producer = "test";
    CHECK(dbg_build(m, obj, olen, &o, &r, err, sizeof err));
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    s = find_sec(&e, ".debug_frame");
    CHECK(s > 0);
    if (s > 0) {
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        size_t len = shf(&e, (size_t)s, 20), pos;
        int nfde = 0, first = 1;
        CHECK(be(d + 4, 4) == 0xFFFFFFFF && d[8] == 1 && d[12] == 14); /* CIE */
        for (pos = 0; pos + 4 <= len; pos += 4 + (size_t)be(d + pos, 4)) {
            const uint8_t *f = d + pos;
            uint64_t loc, range;
            size_t flen;
            if (be(f + 4, 4) == 0xFFFFFFFF) continue; /* the CIE */
            flen = (size_t)be(f, 4);
            loc = be(f + 8, 8);
            range = be(f + 16, 8);
            nfde++;
            if (first) {
                CHECK(loc == 0 && range == 8); /* MAIN, 8 bytes */
                CHECK(contains(f, flen + 4, (const char *)save, sizeof save));
                CHECK(contains(f, flen + 4, (const char *)same, sizeof same));
                CHECK(contains(f, flen + 4, (const char *)cfa, sizeof cfa));
                first = 0;
            } else {
                CHECK(loc == 8 && range == 4); /* SUB, after MAIN aligned to 8 */
            }
        }
        CHECK(nfde == 2);
        CHECK(find_sec(&e, ".rel.debug_frame") > 0);
        if (find_sec(&e, ".rel.debug_frame") > 0)
            CHECK(shf(&e, (size_t)find_sec(&e, ".rel.debug_frame"), 20) == 16); /* one initial location per FDE */
    }
}

/* a CSECT without DWCFI gets no FDE, so its DSA-chain unwind plan still applies */
static void test_cfi_partial(void) {
    const char *src = "AA       CSECT\n"
                      "         AMODE 64\n"
                      "         LR    1,1\n"
                      "         DWCFI UNDEF,14\n"
                      "         BR    14\n"
                      "BB       CSECT\n"
                      "         LR    2,2\n"
                      "         BR    14\n"
                      "CC       CSECT\n"
                      "         LR    3,3\n"
                      "         DWCFI UNDEF,14\n"
                      "         BR    14\n"
                      "         END\n";
    uint8_t *obj = NULL;
    size_t olen = 0;
    Module *m = assemble(src, &obj, &olen);
    DbgOptions o;
    DbgResult r;
    char err[256];
    Elf e;
    long s;
    CHECK(m && obj);
    if (!m || !obj) return;
    memset(&o, 0, sizeof o);
    o.cwd = "/w";
    o.main_file = "t.asm";
    o.dbg_path = "/w/t.dbg";
    o.producer = "test";
    CHECK(dbg_build(m, obj, olen, &o, &r, err, sizeof err));
    CHECK(elf_parse(&e, r.elf, r.elf_len));
    s = find_sec(&e, ".debug_frame");
    CHECK(s > 0);
    if (s > 0) {
        const uint8_t *d = r.elf + shf(&e, (size_t)s, 16);
        size_t len = shf(&e, (size_t)s, 20), pos;
        int nfde = 0;
        for (pos = 0; pos + 4 <= len; pos += 4 + (size_t)be(d + pos, 4)) {
            if (be(d + pos + 4, 4) == 0xFFFFFFFF) continue; /* the CIE */
            nfde++;
            CHECK(be(d + pos + 8, 8) == 0); /* only AA at 0 */
        }
        CHECK(nfde == 1);
        CHECK(shf(&e, (size_t)find_sec(&e, ".rel.debug_frame"), 20) == 8);
    }
}

/* the exact .dbg bytes for a fixed set of options */
static void test_golden_dbg(void) {
    size_t sn, on, en;
    char *src = read_file("testdata/golden.za", &sn);
    char *want = read_file("testdata/golden.dbg", &en);
    char err[256];
    Reporter *rep = rep_new(0);
    Module *m;
    DbgOptions o;
    DbgResult r;
    uint8_t *obj;
    CHECK_MSG(src && want, "missing testdata/golden.dbg");
    if (!src || !want) { free(src); free(want); return; }
    m = asm_assemble_text("testdata/golden.za", src, sn, rep);
    if (!m) { free(src); free(want); return; }
    obj = module_emit(m, &on, err, sizeof err);
    CHECK_MSG(obj != NULL, "golden emit: %s", err);
    memset(&o, 0, sizeof o);
    o.cwd = "/u/test";
    o.main_file = "testdata/golden.za";
    o.producer = "zosasm 0.3.0";
    o.dbg_path = "/u/test/golden.dbg";
    CHECK_MSG(dbg_build(m, obj, on, &o, &r, err, sizeof err), "golden dbg_build: %s", err);
    CHECK_MSG(r.elf_len == en && !memcmp(r.elf, want, en), "the .dbg golden differs");
    free(src);
    free(want);
    free(obj);
}

int main(void) {
    test_md5();
    test_paths();
    test_build();
    test_multi();
    test_dsect();
    test_using();
    test_equ();
    test_dependent();
    test_cfi_goff();
    test_cfi_partial();
    test_golden_dbg();
    TEST_MAIN_END();
}
