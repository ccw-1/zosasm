/* hex2za.c - hand-tool to decode hexadecimal machine code to zosasm assembly.
 *
 * Reads hexadecimal bytes from standard input or a file and prints decoded
 * z/Architecture instructions with machine code and instruction descriptions.
 * The instruction tables are generated from isa/isa.json via tools/isagen.c.
 *
 * Uses dynamic programming heuristics to discover the globally optimal
 * instruction sequence, handling unaligned prefixes, embedded data, and branch
 * target consistency. Branch targets within the disassembled range receive
 * synthetic labels (L0000, L000a, ...) instead of numeric offsets.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "isa.h"
#include "regops.h"
#include "util.h"

typedef struct {
    size_t off;
    size_t len;
    const IsaInst *in;
    int64_t vals[6];
} DecodedItem;

typedef struct {
    DecodedItem *v;
    size_t n, cap;
} DecodedVec;

typedef struct {
    const IsaInst *in;
    int64_t vals[6];
    int has_branch;
    int64_t target;
} Candidate;

static void usage(FILE *f) {
    fprintf(f, "usage: hex2za [-h] [FILE]\n"
               "  hand-tool: decode hexadecimal machine code to zosasm assembly.\n"
               "  reads from FILE or standard input if FILE is omitted or '-'.\n");
}

/* Consume hexadecimal digits from input, packing them into bytes in out.
 * Non-hex characters, comments (//, #, block comments) and 0x prefixes are skipped. */
static void slurp_hex_all(FILE *in, Buf *out) {
    int c;
    int state = 0;
    int byte = 0;
    while ((c = fgetc(in)) != EOF) {
        if (c == '/') {
            int next = fgetc(in);
            if (next == '/') {
                while ((c = fgetc(in)) != EOF && c != '\n');
                continue;
            } else if (next == '*') {
                int prev = 0;
                while ((c = fgetc(in)) != EOF) {
                    if (prev == '*' && c == '/') break;
                    prev = c;
                }
                continue;
            } else if (next != EOF) {
                ungetc(next, in);
            }
        } else if (c == '#') {
            while ((c = fgetc(in)) != EOF && c != '\n');
            continue;
        } else if (c == '0' && state == 0) {
            int next = fgetc(in);
            if (next == 'x' || next == 'X') {
                continue;
            } else if (next != EOF) {
                ungetc(next, in);
            }
        }

        int v = -1;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        if (v >= 0) {
            if (state == 0) {
                byte = v;
                state = 1;
            } else {
                byte = (byte << 4) | v;
                buf_putc(out, (uint8_t)byte);
                state = 0;
            }
        }
    }
}

/* Dynamic programming instruction planning:
 * Discovers the optimal sequence of instructions and raw data bytes to maximize
 * valid instruction coverage and branch target consistency across the stream. */
static void plan_disassembly(const uint8_t *raw, size_t nbytes, DecodedVec *out_items,
                             uint8_t *has_label) {
    if (nbytes == 0) return;

    Candidate *cand = xcalloc(nbytes * sizeof *cand);
    size_t i;
    for (i = 0; i < nbytes; i++) {
        int64_t v[6] = {0};
        const IsaInst *inst = isa_decode(raw + i, nbytes - i, v);
        if (inst && isa_rules_ok(inst, v)) {
            cand[i].in = inst;
            memcpy(cand[i].vals, v, sizeof v);

            IsaSlots sl;
            isa_slots(inst, &sl);
            int s;
            for (s = 0; s < sl.n; s++) {
                if (sl.s[s].kind == SK_REL) {
                    int fld = sl.s[s].field;
                    cand[i].has_branch = 1;
                    cand[i].target = (int64_t)i + 2 * v[fld];
                    break;
                }
            }
        }
    }

    /* Backward pass: calculate maximum reward from each offset to the end */
    int *dp = xcalloc((nbytes + 1) * sizeof *dp);
    int *choice = xcalloc((nbytes + 1) * sizeof *choice);
    dp[nbytes] = 0;

    for (i = nbytes; i > 0; i--) {
        size_t off = i - 1;

        /* Option 1: Data byte fallback */
        int best_score = dp[off + 1];
        int best_choice = 0; /* 0 means single data byte */

        /* Option 2: Decode instruction at off */
        if (cand[off].in) {
            size_t ilen = cand[off].in->length;
            if (off + ilen <= nbytes) {
                int score = dp[off + ilen] + (int)(10 * ilen);

                /* Branch target consistency bonus */
                if (cand[off].has_branch) {
                    int64_t tgt = cand[off].target;
                    if (tgt >= 0 && (size_t)tgt <= nbytes) {
                        if ((size_t)tgt == nbytes || cand[tgt].in) {
                            score += 40;
                        }
                    }
                }

                if (score > best_score) {
                    best_score = score;
                    best_choice = (int)ilen;
                }
            }
        }

        dp[off] = best_score;
        choice[off] = best_choice;
    }

    /* Forward pass: materialize chosen instructions and mark branch labels */
    size_t cur = 0;
    while (cur < nbytes) {
        DecodedItem item;
        memset(&item, 0, sizeof item);
        item.off = cur;

        int ch = choice[cur];
        if (ch > 0 && cand[cur].in) {
            item.in = cand[cur].in;
            item.len = cand[cur].in->length;
            memcpy(item.vals, cand[cur].vals, sizeof cand[cur].vals);

            if (cand[cur].has_branch) {
                int64_t tgt = cand[cur].target;
                if (tgt >= 0 && (size_t)tgt <= nbytes) {
                    has_label[tgt] = 1;
                }
            }
            cur += item.len;
        } else {
            item.in = NULL;
            item.len = 1;
            cur += 1;
        }
        vec_push(out_items, item);
    }

    free(cand);
    free(dp);
    free(choice);
}

int main(int argc, char **argv) {
    const char *inpath = NULL;
    FILE *in = stdin;
    Buf raw = {0};
    int i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(stdout);
            return 0;
        }
        if (argv[i][0] == '-' && strcmp(argv[i], "-") != 0) {
            usage(stderr);
            return 2;
        }
        if (inpath) {
            usage(stderr);
            return 2;
        }
        inpath = argv[i];
    }

    if (inpath && strcmp(inpath, "-") != 0) {
        in = fopen(inpath, "rb");
        if (!in) {
            fprintf(stderr, "hex2za: cannot open %s\n", inpath);
            return 1;
        }
    }

    slurp_hex_all(in, &raw);
    if (in != stdin) fclose(in);

    if (raw.len == 0) {
        free(raw.p);
        return 0;
    }

    size_t nbytes = raw.len;
    uint8_t *has_label = xcalloc(nbytes + 1);
    DecodedVec items = {0};

    plan_disassembly((const uint8_t *)raw.p, nbytes, &items, has_label);

    /* Output disassembled instructions and data with synthetic labels */
    size_t idx;
    for (idx = 0; idx < items.n; idx++) {
        const DecodedItem *it = &items.v[idx];
        size_t cur_off = it->off;

        fprintf(stdout, "0x%x %d:\t", (unsigned int)cur_off, (int)cur_off);
        if (has_label[cur_off]) {
            fprintf(stdout, "L%04x:\t", (unsigned int)cur_off);
        }

        if (it->in) {
            const IsaInst *inst = it->in;
            IsaSlots sl;
            isa_slots(inst, &sl);

            if (sl.n > 0)
                fprintf(stdout, "%s\t", inst->mnemonic);
            else
                fprintf(stdout, "%s", inst->mnemonic);

            int sidx;
            for (sidx = 0; sidx < sl.n; sidx++) {
                if (sidx > 0) fputc(',', stdout);
                const IsaSlot *s = &sl.s[sidx];
                const IsaOperand *f = isa_op(inst, (size_t)s->field);
                int64_t v = it->vals[s->field];

                switch (s->kind) {
                case SK_REG: {
                    char rlet = regops_letter(f->flags);
                    fprintf(stdout, "%%%c%lld", rlet, (long long)v);
                    break;
                }
                case SK_IMM: {
                    if (f->bits < 32 && isa_rule(inst, 's', sidx, NULL) &&
                        v >= ((int64_t)1 << (f->bits - 1)))
                        v -= (int64_t)1 << f->bits;
                    fprintf(stdout, "%lld", (long long)v);
                    break;
                }
                case SK_REL: {
                    int64_t target = (int64_t)cur_off + 2 * v;
                    if (target >= 0 && (size_t)target <= nbytes) {
                        fprintf(stdout, "L%04x", (unsigned int)target);
                    } else {
                        fprintf(stdout, "%lld", (long long)target);
                    }
                    break;
                }
                case SK_ADDR: {
                    fprintf(stdout, "%lld", (long long)v);
                    if (s->mid >= 0 || s->base >= 0) {
                        if (s->mid >= 0) {
                            if (s->mid_kind == 'L') {
                                int64_t lv = it->vals[s->mid] + 1;
                                if (s->base >= 0) {
                                    fprintf(stdout, "(%lld,%%r%lld)", (long long)lv,
                                            (long long)it->vals[s->base]);
                                } else {
                                    fprintf(stdout, "(%lld)", (long long)lv);
                                }
                            } else if (s->mid_kind == 'X') {
                                int64_t xv = it->vals[s->mid];
                                int64_t bv = (s->base >= 0) ? it->vals[s->base] : 0;
                                if (xv == 0 && bv == 0) {
                                    /* omit parens */
                                } else if (xv == 0 && bv != 0) {
                                    fprintf(stdout, "(%%r%lld)", (long long)bv);
                                } else if (xv != 0 && bv == 0) {
                                    fprintf(stdout, "(%%r%lld,%%r0)", (long long)xv);
                                } else {
                                    fprintf(stdout, "(%%r%lld,%%r%lld)", (long long)xv, (long long)bv);
                                }
                            } else {
                                int64_t mv = it->vals[s->mid];
                                int64_t bv = (s->base >= 0) ? it->vals[s->base] : 0;
                                fprintf(stdout, "(%%r%lld,%%r%lld)", (long long)mv, (long long)bv);
                            }
                        } else if (s->base >= 0) {
                            int64_t bv = it->vals[s->base];
                            if (bv != 0) {
                                fprintf(stdout, "(%%r%lld)", (long long)bv);
                            }
                        }
                    }
                    break;
                }
                }
            }
        } else {
            /* Raw data display in zosasm syntax (DC X'...') */
            fprintf(stdout, "dc\tX'");
            size_t bidx;
            for (bidx = 0; bidx < it->len; bidx++) {
                fprintf(stdout, "%02x", (unsigned char)raw.p[cur_off + bidx]);
            }
            fprintf(stdout, "'");
        }

        /* Machine code and description in comment */
        fprintf(stdout, "\t\t// ");
        size_t bidx;
        for (bidx = 0; bidx < it->len; bidx++) {
            fprintf(stdout, " %02x", (unsigned char)raw.p[cur_off + bidx]);
        }
        if (it->in && it->in->desc && it->in->desc[0]) {
            fprintf(stdout, " ( %s )", it->in->desc);
        }
        fprintf(stdout, "\n");
    }

    if (has_label[nbytes]) {
        fprintf(stdout, "0x%x %d:\tL%04x:\n", (unsigned int)nbytes, (int)nbytes, (unsigned int)nbytes);
    }

    free(items.v);
    free(has_label);
    free(raw.p);
    return 0;
}
