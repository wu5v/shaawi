#include "ast_frontend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x, m) do { if (!(x)) { fprintf(stderr, "AST FAIL: %s\n", m); failures++; } } while (0)

static int failures;

int main(void) {
    SwAstProgram p = {0};
    SwAstError e = {0};

    /* 1. Paren-free / brace-free Arabic program with ثابت, نهاية, والا, lists, dicts, loops, builtins, functions */
    const char *pf_ar =
        "ثابت اسم = \"شاوي\"\n"
        "متغير درجات = [10, 20, 30]\n"
        "أضف درجات, 40\n"
        "اطبع طول درجات\n"
        "اطبع نوع اسم\n"
        "متغير حساب = {\"الاسم\": اسم, \"نشط\": صح, \"ملاحظة\": فارغ}\n"
        "درجات[1] = 15\n"
        "لكل د في درجات\n"
        "  اذا د >= 20\n"
        "    اطبع د\n"
        "  والا\n"
        "    تابع\n"
        "  نهاية\n"
        "نهاية\n"
        "لكل عداد من ١ إلى ٣\n"
        "  اطبع عداد\n"
        "نهاية\n"
        "متغير س = 0\n"
        "بينما س < 3\n"
        "  س = س + 1\n"
        "  اذا س == 2\n"
        "    توقف\n"
        "  نهاية\n"
        "نهاية\n"
        "اطبع اجمع(10, 20)\n"
        "دالة اجمع(أ, ب)\n"
        "  أرجع أ + ب\n"
        "نهاية\n";
    CHECK(sw_ast_parse(pf_ar, &p, &e), "Paren-free Arabic full program parses");
    CHECK(sw_ast_check(&p, &e), "Paren-free Arabic full program passes scope check");
    sw_ast_program_free(&p);

    /* 2. Legacy brace/paren compatibility (Arabic + English) */
    memset(&e, 0, sizeof(e));
    const char *ar =
        "متغير العدد = ١٢٣\n"
        "اطبع(العدد + 7)\n"
        "اذا صح {\n"
        "  دع الاسم = \"شاوي\"\n"
        "  اطبع(الاسم)\n"
        "} وإلا {\n"
        "  اطبع(خطأ)\n"
        "}\n";
    CHECK(sw_ast_parse(ar, &p, &e), "Legacy brace Arabic program parses");
    CHECK(sw_ast_check(&p, &e), "Legacy brace Arabic program checks");
    CHECK(p.count == 3, "Arabic top-level statement count");
    if (p.count == 3) {
        CHECK(p.items[0]->kind == SW_AST_VAR, "Arabic var node");
        CHECK(p.items[1]->kind == SW_AST_PRINT, "Arabic print node");
        CHECK(p.items[2]->kind == SW_AST_IF, "Arabic if node");
        CHECK(p.items[2]->then_count == 2, "if body nodes");
        CHECK(p.items[2]->else_count == 1, "else body nodes");
        CHECK(p.items[0]->expr && p.items[0]->expr->column == 15, "Arabic Unicode column for literal");
    }
    sw_ast_program_free(&p);

    /* 3. English program */
    memset(&e, 0, sizeof(e));
    const char *en = "let count = 10\nvar total = 0\nfor i from 1 to 5\n  total = total + i\nend\nprint total >= 10 && true\n";
    CHECK(sw_ast_parse(en, &p, &e), "English paren-free program parses");
    CHECK(sw_ast_check(&p, &e), "English paren-free program checks");
    sw_ast_program_free(&p);

    /* 4. Persian digits rejected */
    memset(&e, 0, sizeof(e));
    CHECK(!sw_ast_parse("let x = ۰۱۲\n", &p, &e), "Persian digits rejected");
    CHECK(strstr(e.message, "Persian") != NULL, "Persian diagnostic");

    /* 5. Malformed expression rejected */
    memset(&e, 0, sizeof(e));
    CHECK(!sw_ast_parse("print 1 + \n", &p, &e), "Malformed expression rejected");
    CHECK(e.line == 1, "Syntax diagnostic has line");

    /* 6. Exact 64-bit integer precision preserved */
    memset(&e, 0, sizeof(e));
    CHECK(sw_ast_parse("ثابت big = 9007199254740993\n", &p, &e), "Exact 64-bit integer parses");
    if (p.count == 1 && p.items[0]->expr) {
        CHECK(p.items[0]->expr->is_float == 0, "Exact integer marked non-float");
        CHECK(p.items[0]->expr->int_value == INT64_C(9007199254740993), "Exact 64-bit integer value preserved");
    }
    sw_ast_program_free(&p);

    /* 7. Deeply nested parens (10,000) rejected cleanly */
    size_t depth = 10000;
    char *deep = (char *)malloc(6 + depth * 2 + 4);
    CHECK(deep != NULL, "Allocate deep parens buffer");
    if (deep) {
        size_t pos = 0;
        memcpy(deep + pos, "print ", 6); pos += 6;
        memset(deep + pos, '(', depth); pos += depth;
        deep[pos++] = '1';
        memset(deep + pos, ')', depth); pos += depth;
        deep[pos++] = '\n';
        deep[pos] = '\0';
        memset(&e, 0, sizeof(e));
        CHECK(!sw_ast_parse(deep, &p, &e), "10k nested parens rejected");
        CHECK(strstr(e.message, "depth limit") != NULL, "Depth limit diagnostic");
        free(deep);
    }

    /* 8. Overlong string & identifier rejected */
    char long_str[700];
    memcpy(long_str, "print \"", 7);
    memset(long_str + 7, 'a', 600);
    memcpy(long_str + 607, "\"\n", 3);
    memset(&e, 0, sizeof(e));
    CHECK(!sw_ast_parse(long_str, &p, &e), "Overlong string rejected");
    CHECK(strstr(e.message, "maximum length") != NULL, "Overlong string diagnostic");

    char long_id[700];
    memcpy(long_id, "let ", 4);
    memset(long_id + 4, 'x', 600);
    memcpy(long_id + 604, " = 1\n", 6);
    memset(&e, 0, sizeof(e));
    CHECK(!sw_ast_parse(long_id, &p, &e), "Overlong identifier rejected");
    CHECK(strstr(e.message, "maximum length") != NULL, "Overlong identifier diagnostic");

    /* 9. Invalid UTF-8 rejected */
    memset(&e, 0, sizeof(e));
    CHECK(!sw_ast_parse("print \"\xFF\xFE\"\n", &p, &e), "Invalid UTF-8 rejected");
    CHECK(strstr(e.message, "UTF-8") != NULL, "Invalid UTF-8 diagnostic");

    /* 10. Negative semantic checks via sw_ast_check */
    memset(&e, 0, sizeof(e));
    CHECK(sw_ast_parse("اطبع غير_معرف\n", &p, &e), "Undefined var parses");
    CHECK(!sw_ast_check(&p, &e), "Undefined var rejected by checker");
    CHECK(strstr(e.message, "Undefined") != NULL, "Undefined var diagnostic");
    sw_ast_program_free(&p);

    memset(&e, 0, sizeof(e));
    CHECK(sw_ast_parse("ثابت س = 5\nس = 10\n", &p, &e), "Const reassignment parses");
    CHECK(!sw_ast_check(&p, &e), "Const reassignment rejected by checker");
    CHECK(strstr(e.message, "constant") != NULL, "Const reassignment diagnostic");
    sw_ast_program_free(&p);

    memset(&e, 0, sizeof(e));
    CHECK(sw_ast_parse("توقف\n", &p, &e), "Break outside loop parses");
    CHECK(!sw_ast_check(&p, &e), "Break outside loop rejected by checker");
    sw_ast_program_free(&p);

    memset(&e, 0, sizeof(e));
    CHECK(sw_ast_parse("أرجع 1\n", &p, &e), "Return outside func parses");
    CHECK(!sw_ast_check(&p, &e), "Return outside func rejected by checker");
    sw_ast_program_free(&p);

    memset(&e, 0, sizeof(e));
    CHECK(sw_ast_parse("دالة د(أ, ب)\n  أرجع أ + ب\nنهاية\nاطبع د(1)\n", &p, &e), "Wrong arity parses");
    CHECK(!sw_ast_check(&p, &e), "Wrong arity rejected by checker");
    sw_ast_program_free(&p);


    /* 11. Hamza forms: equivalent in reserved words, distinct in names */
    memset(&e, 0, sizeof(e));
    CHECK(sw_ast_parse("متغير أحمد = \"أهلاً\"\nمتغير احمد = 2\nإطبع أحمد\n", &p, &e), "Hamza program parses");
    CHECK(sw_ast_check(&p, &e), "أحمد and احمد are different variables");
    if (p.count == 3 && p.items[0]->expr && p.items[0]->expr->text) {
        CHECK(strcmp(p.items[0]->expr->text, "أهلاً") == 0, "String literal preserves hamza");
    }
    sw_ast_program_free(&p);

    /* 12. Static Type Checker negative tests */
    const char *bad_types[] = {
        "متغير س = 5\nس = \"نص\"\n",
        "اذا 123\n  اطبع 1\nنهاية\n",
        "اطبع \"abc\" - 1\n",
        "متغير ق = [1, 2]\nاطبع ق[\"واحد\"]\n",
        "لكل س في 42\n  اطبع س\nنهاية\n",
        "اطبع طول 5\n",
        "دالة ف(س)\n  اذا س\n    أرجع 1\n  والا\n    أرجع \"نص\"\n  نهاية\nنهاية\n",
        "اطبع 5 < \"abc\"\n"
    };
    for (size_t i = 0; i < sizeof(bad_types) / sizeof(bad_types[0]); i++) {
        memset(&e, 0, sizeof(e));
        CHECK(sw_ast_parse(bad_types[i], &p, &e), "Type negative case parses");
        CHECK(!sw_ast_check(&p, &e), "Type negative case rejected by type checker");
        sw_ast_program_free(&p);
    }

    if (failures) {
        fprintf(stderr, "%d AST test(s) failed\n", failures);
        return 1;
    }
    puts("AST frontend + scope checker tests passed (all checks)");
    return 0;
}
