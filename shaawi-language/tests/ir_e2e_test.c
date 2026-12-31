#include "ir_backend.h"

#include <stdio.h>

int main(void) {
    SwAstProgram prog = {0};
    SwIrModule mod = {0};
    SwAstError err = {0};

    const char *src =
        "ثابت اسم = \"شاوي\"\n"
        "اطبع اسم\n"
        "متغير مجموع = 0\n"
        "لكل ع من ١ إلى ٥\n"
        "  اذا ع == 4\n"
        "    توقف\n"
        "  نهاية\n"
        "  مجموع = مجموع + ع\n"
        "نهاية\n"
        "اطبع اجمع(مجموع, 10)\n"
        "متغير ق = [10, 20, 30]\n"
        "أضف ق, 40\n"
        "ق[1] = 15\n"
        "اطبع ق[1]\n"
        "اطبع طول ق\n"
        "اطبع نوع ق\n"
        "لكل عنصر في ق\n"
        "  اطبع عنصر\n"
        "نهاية\n"
        "اطبع احذف ق\n"
        "ثابت د = {\"اسم\": \"شاوي\", \"نسخة\": 2}\n"
        "اطبع د[\"نسخة\"]\n"
        "دالة اجمع(أ, ب)\n"
        "  أرجع أ + ب\n"
        "نهاية\n";

    if (!sw_ast_parse(src, &prog, &err)) {
        fprintf(stderr, "PARSE FAIL %d:%d: %s\n", err.line, err.column, err.message);
        return 1;
    }
    if (!sw_ir_lower(&prog, &mod, &err)) {
        fprintf(stderr, "IR FAIL %d:%d: %s\n", err.line, err.column, err.message);
        sw_ast_program_free(&prog);
        return 1;
    }
    if (!sw_ir_emit_swb(&mod, "/tmp/shaawi-ir-e2e.swb", &err)) {
        fprintf(stderr, "SWBC EMIT FAIL %d:%d: %s\n", err.line, err.column, err.message);
        sw_ir_module_free(&mod);
        sw_ast_program_free(&prog);
        return 1;
    }

    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);
    puts("IR -> SWBC 1.1 emitted /tmp/shaawi-ir-e2e.swb");
    return 0;
}
