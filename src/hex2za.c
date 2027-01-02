/* hex2za.c - hand-tool to decode hexadecimal machine code to zosasm assembly.
 *
 * Reads hexadecimal bytes from standard input or a file and prints decoded
 * z/Architecture instructions with machine code and instruction descriptions.
 * The instruction tables are generated from isa/isa.json via tools/isagen.c.
 *
 * Uses dynamic programming heuristics to discover the globally optimal
 * instruction sequence, enforcing 2-byte instruction alignment and selecting
 * the optimal start boundary (0x0 vs 0x1) to maximize valid decoded instructions.
 * Branch targets within the disassembled range receive synthetic labels
 * (L0000, L000a, ...) instead of numeric offsets.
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
    int64_t rel_halfwords;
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

/* Run DP on a given start_offset (0 or 1).
 * All instructions must be 2-byte aligned ((start_offset + idx) % 2 == 0).
 * Returns total score, and if out_choice != NULL fills the DP choices. */
static int run_dp(size_t nbytes, size_t start_offset,
                  const Candidate *cand, int *out_choice) {
    int *dp = xcalloc((nbytes + 1) * sizeof *dp);
    int *choice = xcalloc((nbytes + 1) * sizeof *choice);
    size_t total_limit = start_offset + nbytes;
    size_t i;

    dp[nbytes] = 0;

    for (i = nbytes; i > 0; i--) {
        size_t idx = i - 1;
        size_t cur_off = start_offset + idx;

        int best_score = dp[idx + 1];
        int best_choice = 0; /* 0 = data byte */

        /* Instructions can only be placed at even byte offsets */
        if (cur_off % 2 == 0 && cand[idx].in) {
            size_t ilen = cand[idx].in->length;
            if (idx + ilen <= nbytes) {
                int score = dp[idx + ilen] + (int)(10 * ilen);

                /* Branch target consistency bonus */
                if (cand[idx].has_branch) {
                    int64_t tgt = (int64_t)cur_off + 2 * cand[idx].rel_halfwords;
                    if (tgt >= (int64_t)start_offset && (size_t)tgt <= total_limit) {
                        size_t tgt_idx = (size_t)tgt - start_offset;
                        if ((size_t)tgt == total_limit || (tgt_idx < nbytes && cand[tgt_idx].in)) {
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

        dp[idx] = best_score;
        choice[idx] = best_choice;
    }

    int total_score = dp[0];
    if (out_choice) {
        memcpy(out_choice, choice, (nbytes + 1) * sizeof *choice);
    }
    free(dp);
    free(choice);
    return total_score;
}

/* Dynamic programming instruction planning:
 * Compares start_offset 0 vs 1 and chooses the boundary that yields the
 * most valid instructions, strictly enforcing 2-byte instruction alignment. */
static size_t plan_disassembly(const uint8_t *raw, size_t nbytes, DecodedVec *out_items,
                               uint8_t *has_label) {
    if (nbytes == 0) return 0;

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
                    cand[i].rel_halfwords = v[fld];
                    break;
                }
            }
        }
    }

    /* Evaluate both alignment phases: base 0 vs base 1 */
    int *choice0 = xcalloc((nbytes + 1) * sizeof *choice0);
    int *choice1 = xcalloc((nbytes + 1) * sizeof *choice1);

    int score0 = run_dp(nbytes, 0, cand, choice0);
    int score1 = run_dp(nbytes, 1, cand, choice1);

    size_t start_offset = (score1 > score0) ? 1 : 0;
    int *best_choice = (start_offset == 1) ? choice1 : choice0;
    size_t total_limit = start_offset + nbytes;

    /* Forward pass: materialize chosen instructions and mark branch labels */
    size_t cur = 0;
    while (cur < nbytes) {
        DecodedItem item;
        memset(&item, 0, sizeof item);
        size_t cur_off = start_offset + cur;
        item.off = cur_off;

        int ch = best_choice[cur];
        if (ch > 0 && cand[cur].in) {
            item.in = cand[cur].in;
            item.len = cand[cur].in->length;
            memcpy(item.vals, cand[cur].vals, sizeof cand[cur].vals);

            if (cand[cur].has_branch) {
                int64_t tgt = (int64_t)cur_off + 2 * cand[cur].rel_halfwords;
                if (tgt >= (int64_t)start_offset && (size_t)tgt <= total_limit) {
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

    free(choice0);
    free(choice1);
    free(cand);
    return start_offset;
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
    /* has_label covers offsets from 0 up to 1 + nbytes */
    uint8_t *has_label = xcalloc(nbytes + 2);
    DecodedVec items = {0};

    size_t start_offset = plan_disassembly((const uint8_t *)raw.p, nbytes, &items, has_label);
    size_t total_limit = start_offset + nbytes;

    /* Output disassembled instructions and data with synthetic labels */
    size_t idx;
    for (idx = 0; idx < items.n; idx++) {
        const DecodedItem *it = &items.v[idx];
        size_t cur_off = it->off;
        size_t raw_idx = cur_off - start_offset;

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
                    if (target >= (int64_t)start_offset && (size_t)target <= total_limit) {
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
                fprintf(stdout, "%02x", (unsigned char)raw.p[raw_idx + bidx]);
            }
            fprintf(stdout, "'");
        }

        /* Machine code and description in comment */
        fprintf(stdout, "\t\t// ");
        size_t bidx;
        for (bidx = 0; bidx < it->len; bidx++) {
            fprintf(stdout, " %02x", (unsigned char)raw.p[raw_idx + bidx]);
        }
        if (it->in && it->in->desc && it->in->desc[0]) {
            fprintf(stdout, " ( %s )", it->in->desc);
        }
        fprintf(stdout, "\n");
    }

    if (has_label[total_limit]) {
        fprintf(stdout, "0x%x %d:\tL%04x:\n", (unsigned int)total_limit, (int)total_limit,
                (unsigned int)total_limit);
    }

    free(items.v);
    free(has_label);
    free(raw.p);
    return 0;
}
