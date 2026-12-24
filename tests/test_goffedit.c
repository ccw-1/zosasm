#include <stdlib.h>
#include <string.h>

#include "../src/ebcdic.h"
#include "../src/goff.h"
#include "../src/json.h"
#define GOFFEDIT_NO_MAIN
#include "../src/goffedit.c"
#include "testlib.h"

static void test_roundtrip(void) {
    GoffWriter *w = goff_writer_new(1);
    GoffESD sd, ed, ld;
    GoffEnd end;
    const uint8_t *obj;
    size_t n;
    GoffModule *m, *m2;
    char errbuf[256];
    const char *err = NULL;
    char *js;
    Json *j;
    Buf out = {0};

    memset(&sd, 0, sizeof sd); sd.type = GOFF_SD; sd.name = (uint8_t *)"S"; sd.name_len = 1; sd.name_space = 1;
    goff_write_esd(w, &sd);
    memset(&ed, 0, sizeof ed); ed.type = GOFF_ED; ed.parent = sd.id; ed.name = (uint8_t *)"B_TEXT"; ed.name_len = 6;
    ed.name_space = 1; ed.length = 4; ed.attr.alignment = 3; goff_write_esd(w, &ed);
    memset(&ld, 0, sizeof ld); ld.type = GOFF_LD; ld.parent = ed.id; ld.name = (uint8_t *)"S"; ld.name_len = 1;
    ld.name_space = 1; goff_write_esd(w, &ld);
    { uint8_t data[4] = {1,2,3,4}; goff_write_text(w, ed.id, 0, GOFF_STYLE_BYTE, data, 4); }
    memset(&end, 0, sizeof end); goff_write_end(w, &end, &obj, &n);
    m = goff_parse(obj, n, &err);
    CHECK_MSG(m != NULL, "parse: %s", err ? err : "");
    if (!m) return;
    js = module_json(m);
    j = json_parse(js, strlen(js), &err);
    CHECK_MSG(j != NULL, "json: %s", err ? err : "");
    if (j) {
        const char *re = reverse_module(j, &out, errbuf, sizeof errbuf);
        CHECK_MSG(re == NULL, "reverse: %s", re ? re : "");
        if (!re) {
            m2 = goff_parse((const uint8_t *)out.p, out.len, &err);
            CHECK_MSG(m2 != NULL, "parse back: %s", err ? err : "");
            if (m2) {
                CHECK(m2->esds.n == 3 && m2->texts.n == 1 && m2->texts.v[0].len == 4);
                goff_free(m2);
            }
        }
        json_free(j);
    }
    free(out.p); free(js); goff_free(m); goff_writer_free(w);
}

static void setn(GoffESD *e, const char *name) {
    size_t n = 0;
    e->name = ebcdic_from_source(name, strlen(name), &n);
    e->name_len = n;
}

static void put_ed(GoffWriter *w, uint32_t parent, const char *name) {
    GoffESD e;
    memset(&e, 0, sizeof e);
    e.type = GOFF_ED;
    e.parent = parent;
    setn(&e, name);
    e.name_space = GOFF_NS_NORMAL;
    e.attr.alignment = GOFF_ALIGN_DBL;
    goff_write_esd(w, &e);
    free(e.name);
}

/* F-1: an unresolved key with "length":"auto" is an error, not map[-1] */
static void test_len_auto_unresolved(void) {
    const char *js =
        "{\"esds\":[{\"key\":\"SD:S\",\"type\":\"SD\",\"name\":\"S\"}],"
        "\"lengths\":[{\"esd\":\"NOPE\",\"length\":\"auto\"}]}";
    const char *err = NULL;
    Json *j = json_parse(js, strlen(js), &err);
    Buf out = {0};
    char errbuf[256];
    const char *re;
    CHECK_MSG(j != NULL, "json: %s", err ? err : "");
    if (!j) return;
    re = reverse_module(j, &out, errbuf, sizeof errbuf);
    CHECK_MSG(re != NULL, "unresolved length key was accepted");
    CHECK_MSG(re && strstr(errbuf, "does not resolve") != NULL, "error: %s", errbuf);
    free(out.p);
    json_free(j);
}

/* the valid "auto" path still resolves */
static void test_len_auto_ok(void) {
    const char *js =
        "{\"esds\":["
        "{\"key\":\"SD:S\",\"type\":\"SD\",\"name\":\"S\"},"
        "{\"key\":\"ED:B_TEXT\",\"type\":\"ED\",\"parent\":\"SD:S\","
        "\"name\":\"B_TEXT\",\"length\":\"auto\"}],"
        "\"lengths\":[{\"esd\":\"ED:B_TEXT\",\"length\":\"auto\"}]}";
    const char *err = NULL;
    Json *j = json_parse(js, strlen(js), &err);
    Buf out = {0};
    char errbuf[256];
    const char *re;
    CHECK_MSG(j != NULL, "json: %s", err ? err : "");
    if (!j) return;
    re = reverse_module(j, &out, errbuf, sizeof errbuf);
    CHECK_MSG(re == NULL, "reverse: %s", re ? errbuf : "");
    free(out.p);
    json_free(j);
}

/* F-2: a generated #N suffix must not collide with a real name that
 * already contains #N. B_TEXT repeats in ordinary multi-CSECT objects. */
static void test_key_collision(void) {
    GoffWriter *w = goff_writer_new(1);
    GoffESD sd, sd2;
    GoffEnd end;
    const uint8_t *obj;
    size_t n, i, q;
    const char *err = NULL;
    GoffModule *m, *m2;
    char *js;
    Json *j;
    Json *esds;
    Buf out = {0};
    char errbuf[256];
    const char *re;

    memset(&sd, 0, sizeof sd);
    sd.type = GOFF_SD;
    setn(&sd, "S");
    sd.name_space = GOFF_NS_NORMAL;
    goff_write_esd(w, &sd);
    free(sd.name);
    memset(&sd2, 0, sizeof sd2);
    sd2.type = GOFF_SD;
    setn(&sd2, "S2");
    sd2.name_space = GOFF_NS_NORMAL;
    goff_write_esd(w, &sd2);
    free(sd2.name);
    put_ed(w, sd.id, "B_TEXT");
    put_ed(w, sd.id, "B_TEXT#5");
    put_ed(w, sd2.id, "B_TEXT");
    memset(&end, 0, sizeof end);
    goff_write_end(w, &end, &obj, &n);
    m = goff_parse(obj, n, &err);
    CHECK_MSG(m != NULL, "parse: %s", err ? err : "");
    if (!m) { goff_writer_free(w); return; }
    js = module_json(m);
    j = json_parse(js, strlen(js), &err);
    CHECK_MSG(j != NULL, "json: %s", err ? err : "");
    if (!j) { free(js); goff_free(m); goff_writer_free(w); return; }
    esds = json_get(j, "esds");
    CHECK(esds && esds->type == JSON_ARR && esds->n == 5);
    if (esds && esds->type == JSON_ARR) {
        for (i = 0; i < esds->n; i++) {
            const char *k = json_str(esds->v[i], "key");
            CHECK(k != NULL);
            for (q = 0; q < i; q++) {
                const char *p = json_str(esds->v[q], "key");
                CHECK_MSG(!k || !p || strcmp(k, p) != 0, "duplicate key %s", k ? k : "");
            }
        }
    }
    re = reverse_module(j, &out, errbuf, sizeof errbuf);
    CHECK_MSG(re == NULL, "reverse: %s", re ? errbuf : "");
    if (!re) {
        m2 = goff_parse((const uint8_t *)out.p, out.len, &err);
        CHECK_MSG(m2 != NULL, "parse back: %s", err ? err : "");
        if (m2) {
            CHECK(m2->esds.n == 5);
            goff_free(m2);
        }
    }
    free(out.p);
    json_free(j);
    free(js);
    goff_free(m);
    goff_writer_free(w);
}

/* A contiguous second text record for an ESD id above 255 omits its offset
 * in JSON; the reverse path must resolve that implicit offset for the same
 * range of ids as the forward path. */
static void test_text_offset_high_id(void) {
    GoffWriter *w = goff_writer_new(1);
    GoffESD e;
    GoffEnd end;
    const uint8_t *obj;
    size_t n;
    const char *err = NULL;
    GoffModule *m, *m2;
    char *js;
    Json *j;
    Buf out = {0};
    char errbuf[256];
    const char *re;
    uint32_t last_sd = 0, last_ed = 0;
    uint8_t data[4] = {1, 2, 3, 4};
    int i;

    for (i = 0; i < 150; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "S%d", i);
        memset(&e, 0, sizeof e);
        e.type = GOFF_SD;
        setn(&e, nm);
        e.name_space = GOFF_NS_NORMAL;
        goff_write_esd(w, &e);
        free(e.name);
        last_sd = e.id;
        snprintf(nm, sizeof nm, "T%d", i);
        memset(&e, 0, sizeof e);
        e.type = GOFF_ED;
        e.parent = last_sd;
        setn(&e, nm);
        e.name_space = GOFF_NS_NORMAL;
        e.length = 8;
        e.attr.alignment = GOFF_ALIGN_DBL;
        goff_write_esd(w, &e);
        free(e.name);
        last_ed = e.id;
    }
    CHECK_MSG(last_ed > 255, "last ESD id is %lu", (unsigned long)last_ed);
    goff_write_text(w, last_ed, 0, GOFF_STYLE_BYTE, data, 4);
    goff_write_text(w, last_ed, 4, GOFF_STYLE_BYTE, data, 4);
    memset(&end, 0, sizeof end);
    goff_write_end(w, &end, &obj, &n);
    m = goff_parse(obj, n, &err);
    CHECK_MSG(m != NULL, "parse: %s", err ? err : "");
    if (!m) { goff_writer_free(w); return; }
    js = module_json(m);
    j = json_parse(js, strlen(js), &err);
    CHECK_MSG(j != NULL, "json: %s", err ? err : "");
    if (!j) { free(js); goff_free(m); goff_writer_free(w); return; }
    re = reverse_module(j, &out, errbuf, sizeof errbuf);
    CHECK_MSG(re == NULL, "reverse: %s", re ? errbuf : "");
    if (!re) {
        m2 = goff_parse((const uint8_t *)out.p, out.len, &err);
        CHECK_MSG(m2 != NULL, "parse back: %s", err ? err : "");
        if (m2) {
            CHECK(m2->texts.n == 2);
            if (m2->texts.n == 2) {
                CHECK(m2->texts.v[0].offset == 0);
                CHECK_MSG(m2->texts.v[1].offset == 4, "second text offset %lu",
                          (unsigned long)m2->texts.v[1].offset);
            }
            goff_free(m2);
        }
    }
    free(out.p);
    json_free(j);
    free(js);
    goff_free(m);
    goff_writer_free(w);
}

int main(void) {
    test_roundtrip();
    test_len_auto_unresolved();
    test_len_auto_ok();
    test_key_collision();
    test_text_offset_high_id();
    TEST_MAIN_END();
}
