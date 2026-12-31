#include "ast_frontend.h"
#include "shaawi_embed.h"
#include "vm.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rng_state = 0x51a7c0de12345678ULL;
static uint32_t rng_u32(void) {
    uint64_t x = rng_state;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    rng_state = x;
    return (uint32_t)((x * 2685821657736338717ULL) >> 32);
}

static void fuzz_ast(void) {
    static const char *const seeds[] = {
        "دع س = 1 + 2 * 3",
        "سجل ش أ, ب",
        "جرب\n ارمي \"err\"\nامسك ه\n اطبع ه\nنهاية",
        "دالة f x\n ارجع x.a[1]\nنهاية",
        "ثابت ج = فك_json \"{\\\"a\\\":[1,2,3]}\"",
        "اطبع تقسيم \"a,b\", \",\"",
        "لكل i من 1 الى 5\n اطبع i\nنهاية",
        "(((((((((1)))))))))",
        "[[[[[[[[[[]]]]]]]]]]",
        "{\"a\":{\"b\":{\"c\":null}}}",
        "ثابت x = 9999999999999999999999999999999",
        "\"unterminated string \\",
    };
    const size_t nseeds = sizeof(seeds) / sizeof(seeds[0]);
    for (size_t i = 0; i < 400; i++) {
        const char *base = seeds[i % nseeds];
        size_t blen = strlen(base);
        char buf[256];
        size_t len = blen < 200 ? blen : 200;
        memcpy(buf, base, len);
        /* Apply 1-4 deterministic mutations */
        unsigned muts = 1u + (rng_u32() % 4u);
        for (unsigned m = 0; m < muts; m++) {
            unsigned kind = rng_u32() % 4u;
            if (kind == 0 && len > 1) {
                buf[rng_u32() % len] = (char)(rng_u32() & 0xFFu);
            } else if (kind == 1 && len > 0) {
                len = 1u + (rng_u32() % len);
            } else if (kind == 2 && len + 1 < sizeof(buf) - 1) {
                buf[len++] = (char)("()[]{}\",.:=+-*/\n"[rng_u32() % 16u]);
            } else if (len + 2 < sizeof(buf) - 1) {
                buf[len++] = (char)0xD8u;
                buf[len++] = (char)(0x80u + (rng_u32() % 0x40u));
            }
        }
        buf[len] = '\0';
        SwAstProgram prog;
        SwAstError err;
        if (sw_ast_parse(buf, &prog, &err)) {
            (void)sw_ast_check(&prog, &err);
            sw_ast_program_free(&prog);
        }
    }
}

static void fuzz_json(void) {
    static const char *const jcases[] = {
        "{\"a\":1,\"b\":[true,false,null,-3.14e2]}",
        "\"\\u0645\\u0631\\u062d\\u0628\\u0627\"",
        "\"\\uD83D\\uDE00\"",
        "\"\\uD83D\"",
        "\"\\u123\"",
        "\"\\x\"",
        "[1,2,",
        "{1:2}",
        "{\"a\":1} extra",
        "9999999999999999999999999999999999999999",
        "1e9999",
        "-",
        "[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]"
    };
    char out[4096], err[512];
    for (size_t i = 0; i < sizeof(jcases) / sizeof(jcases[0]); i++) {
        char prog[512];
        /* Escape for Shaawi string literal */
        size_t p = 0;
        const char *hdr = "جرب\n اطبع نص_json فك_json \"";
        memcpy(prog, hdr, strlen(hdr)); p = strlen(hdr);
        for (const char *s = jcases[i]; *s && p + 4 < sizeof(prog); s++) {
            if (*s == '"' || *s == '\\') prog[p++] = '\\';
            prog[p++] = *s;
        }
        const char *ftr = "\"\nامسك e\n اطبع \"ERR\"\nنهاية\n";
        if (p + strlen(ftr) < sizeof(prog)) {
            memcpy(prog + p, ftr, strlen(ftr) + 1u);
            (void)shaawi_eval_memory(prog, 200000u, out, sizeof(out), err, sizeof(err));
        }
    }
}

static void fuzz_swb(void) {
    unsigned char buf[128];
    char err[256];
    for (size_t i = 0; i < 400; i++) {
        size_t len = rng_u32() % sizeof(buf);
        for (size_t j = 0; j < len; j++) buf[j] = (unsigned char)(rng_u32() & 0xFFu);
        if (len >= 4 && (i % 2 == 0)) {
            buf[0] = 'S'; buf[1] = 'W'; buf[2] = 'B'; buf[3] = 'C';
        }
        FILE *tf = tmpfile();
        if (tf) {
            (void)shaawi_vm_run_with_limit(buf, len, 1000u, tf, err, sizeof(err));
            fclose(tf);
        }
    }
}

int main(void) {
    fuzz_ast();
    fuzz_json();
    fuzz_swb();
    puts("Fuzz tests passed (AST + JSON + SWB, 800+ adversarial cases)");
    return 0;
}
