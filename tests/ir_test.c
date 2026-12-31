#include "ir.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x, m) do { if (!(x)) { fprintf(stderr, "IR FAIL: %s\n", m); failures++; } } while (0)

static int failures;

int main(void) {
    SwAstProgram prog = {0};
    SwIrModule mod = {0};
    SwAstError err = {0};

    /* 1. Full paren-free Arabic program lowers and verifies cleanly */
    const char *src =
        "ثابت اسم = \"شاوي\"\n"
        "متغير مجموع = 0\n"
        "لكل ع من ١ إلى ٥\n"
        "  اذا ع == 4\n"
        "    توقف\n"
        "  نهاية\n"
        "  مجموع = مجموع + ع\n"
        "نهاية\n"
        "اطبع اجمع(مجموع, 10)\n"
        "دالة اجمع(أ, ب)\n"
        "  أرجع أ + ب\n"
        "نهاية\n";

    CHECK(sw_ast_parse(src, &prog, &err), "Arabic program parses");
    CHECK(sw_ir_lower(&prog, &mod, &err), "Arabic program lowers to verified IR");
    CHECK(mod.func_count == 2, "IR module has main + اجمع");
    if (mod.func_count == 2) {
        CHECK(mod.funcs[1].arity == 2, "اجمع has arity 2");
        CHECK(sw_ir_verify(&mod, &err), "IR verifier passes");
    }

    /* Dump IR to stdout only on request or verify non-empty */
    FILE *sink = fopen("/tmp/shaawi-ir-dump.txt", "w");
    CHECK(sink != NULL, "Open IR dump output");
    if (sink) {
        sw_ir_dump(&mod, sink);
        fclose(sink);
    }

    /* 2. Negative test: corrupted jump target caught by verifier */
    if (mod.func_count >= 1 && mod.funcs[0].code_count >= 1) {
        SwIrInstr saved = mod.funcs[0].code[0];
        mod.funcs[0].code[0].op = IR_JMP;
        mod.funcs[0].code[0].arg1 = 99999u;
        CHECK(!sw_ir_verify(&mod, &err), "Corrupted IR jump rejected by verifier");
        mod.funcs[0].code[0] = saved;
    }

    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);

    /* 3. Negative test: invalid AST (type mismatch) rejected before IR lowering */
    memset(&err, 0, sizeof(err));
    CHECK(sw_ast_parse("متغير س = 5\nس = \"خطأ\"\n", &prog, &err), "Bad type parses");
    CHECK(!sw_ir_lower(&prog, &mod, &err), "Bad type rejected by sw_ir_lower");
    sw_ast_program_free(&prog);

    /* 4. Batch 02: lists, dicts, indexing, index assignment, for-in, and builtins */
    const char *b2_src =
        "متغير ق = [10, 20, 30]\n"
        "أضف ق, 40\n"
        "ق[1] = 15\n"
        "اطبع ق[1]\n"
        "اطبع طول ق\n"
        "اطبع نوع ق\n"
        "ثابت د = {\"اسم\": \"شاوي\", \"نسخة\": 2}\n"
        "لكل عنصر في ق\n"
        "  اطبع عنصر\n"
        "نهاية\n"
        "اطبع احذف ق\n";
    memset(&err, 0, sizeof(err));
    CHECK(sw_ast_parse(b2_src, &prog, &err), "Batch 02 program parses");
    CHECK(sw_ir_lower(&prog, &mod, &err), "Batch 02 program lowers to verified IR");
    CHECK(sw_ir_verify(&mod, &err), "Batch 02 IR verifies");
    FILE *b2_dump = fopen("/tmp/shaawi-ir-batch02.txt", "w");
    if (b2_dump) { sw_ir_dump(&mod, b2_dump); fclose(b2_dump); }
    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);

    if (failures) {
        fprintf(stderr, "%d IR test(s) failed\n", failures);
        return 1;
    }
    puts("IR tests passed (all checks)");
    return 0;
}
