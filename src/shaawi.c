/*
 * Shaawi Stage-0 bootstrap compiler (prototype)
 *
 * This compiler translates a deliberately small Shaawi subset into C source.
 * It is a bootstrap tool, not the final self-hosted implementation.
 * Build: cc -std=c11 -Wall -Wextra -O2 shaawi.c -o shaawi
 * Use:   ./shaawi compile program.shaawi -o program.c
 * Then:  cc -std=c11 -Wall -Wextra -O2 program.c -o program && ./program
 *
 * Supported: # comments, let/دع, var/متغير, print/اطبع, if/اذا, else/وإلا,
 *             true/صح, false/خطأ, numeric/string expressions, comparisons,
 *             arithmetic, &&/and, ||/or, !/ليس/not.
 */
#define _XOPEN_SOURCE 700
#include "keywords.h"
#include <ctype.h>
#ifdef _WIN32
#include <process.h>
#define realpath(path, out) _fullpath((out), (path), 0)
#else
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "vm.h"
#include "swb_compiler.h"
#include "ir_backend.h"
#include "ir_c_backend.h"

#define SOURCE_CAP (1024u * 1024u)
#define NAME_CAP 128
#define EXPR_CAP 4096
#define SYMBOL_CAP 2048
#define ERROR_CAP 512

typedef enum {
    T_EOF, T_NEWLINE, T_IDENT, T_NUMBER, T_STRING,
    T_LBRACE, T_RBRACE, T_LPAREN, T_RPAREN, T_COMMA,
    T_ASSIGN, T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT,
    T_EQ, T_NE, T_LT, T_GT, T_LE, T_GE, T_AND, T_OR, T_NOT,
    T_BAD
} TokenKind;

typedef struct {
    TokenKind kind;
    char text[NAME_CAP];
    double number;
    int line;
    int column;
} Token;

typedef struct {
    const char *source;
    size_t length;
    size_t offset;
    int line;
    int column;
    Token current;
    char error[ERROR_CAP];
    int error_line;
    int error_column;
} Parser;

typedef enum { V_NUMBER, V_STRING, V_BOOL } ValueType;
typedef struct { char name[NAME_CAP]; char cname[NAME_CAP]; ValueType type; int mutable; int line; } Symbol;

static Symbol symbols[SYMBOL_CAP];
static size_t symbol_count = 0;
static Parser parser;
static FILE *output_file = NULL;
static int indent_level = 1;

static void fail_at(int line, int column, const char *message) {
    if (parser.error[0]) return;
    snprintf(parser.error, sizeof(parser.error), "%s", message);
    parser.error_line = line;
    parser.error_column = column;
}

static void fail_token(const char *message) {
    fail_at(parser.current.line, parser.current.column, message);
}

static int is_arabic_byte(unsigned char c) { return c >= 0xD8 && c <= 0xDB; }
static int is_ident_start(unsigned char c) { return isalpha(c) || c == '_' || is_arabic_byte(c); }
static int is_ident_part(unsigned char c) { return isalnum(c) || c == '_' || is_arabic_byte(c) || c >= 0x80; }

static int peek_byte(size_t lookahead) {
    size_t at = parser.offset + lookahead;
    return at < parser.length ? (unsigned char)parser.source[at] : 0;
}
static int source_digit(size_t at, int *value, size_t *bytes) {
    if (at >= parser.length) return 0;
    unsigned char a = (unsigned char)parser.source[at];
    if (a >= '0' && a <= '9') { *value = a - '0'; *bytes = 1; return 1; }
    if (at + 1 < parser.length) {
        unsigned char b = (unsigned char)parser.source[at + 1];
        if (a == 0xD9 && b >= 0xA0 && b <= 0xA9) { *value = b - 0xA0; *bytes = 2; return 1; }
        if (a == 0xDB && b >= 0xB0 && b <= 0xB9) { *value = -1; *bytes = 2; return 2; }
    }
    return 0;
}

static int take_byte(void) {
    if (parser.offset >= parser.length) return 0;
    unsigned char c = (unsigned char)parser.source[parser.offset++];
    if (c == '\n') { parser.line++; parser.column = 1; }
    else parser.column++;
    return c;
}

static Token make_token(TokenKind kind, const char *text, size_t n, int line, int col) {
    Token t; memset(&t, 0, sizeof(t)); t.kind = kind; t.line = line; t.column = col;
    if (text && n) { if (n >= sizeof(t.text)) n = sizeof(t.text) - 1; memcpy(t.text, text, n); t.text[n] = 0; }
    return t;
}

static Token scan_token(void) {
    while (parser.offset < parser.length) {
        int c = peek_byte(0);
        if (c == ' ' || c == '\t' || c == '\r') { take_byte(); continue; }
        break;
    }
    int line = parser.line, col = parser.column;
    int c = peek_byte(0);
    if (!c) return make_token(T_EOF, "", 0, line, col);
    if (c == '\n') { take_byte(); return make_token(T_NEWLINE, "\\n", 2, line, col); }
    if (c == '#') { while (peek_byte(0) && peek_byte(0) != '\n') take_byte(); return scan_token(); }
    if (c == '"' || c == '\'') {
        int quote = take_byte(); char text[NAME_CAP]; size_t n = 0;
        while (peek_byte(0) && peek_byte(0) != quote && peek_byte(0) != '\n') {
            int ch = take_byte();
            if (ch == '\\' && peek_byte(0)) { int esc = take_byte(); ch = esc == 'n' ? '\n' : esc == 't' ? '\t' : esc; }
            if (n + 1 < sizeof(text)) text[n++] = (char)ch;
        }
        if (peek_byte(0) != quote) { fail_at(line, col, "Unclosed string literal / نص غير مغلق"); return make_token(T_BAD, "", 0, line, col); }
        take_byte(); return make_token(T_STRING, text, n, line, col);
    }
    int digit_value = 0; size_t digit_bytes = 0;
    int digit_kind = source_digit(parser.offset, &digit_value, &digit_bytes);
    if (digit_kind == 2) { fail_at(line, col, "Persian digits U+06F0..U+06F9 are not supported; use 0-9 or ٠-٩"); return make_token(T_BAD, "", 0, line, col); }
    if (digit_kind == 1) {
        char raw[NAME_CAP]; size_t n = 0; int dot = 0;
        for (;;) {
            int value = 0; size_t bytes = 0;
            int kind = source_digit(parser.offset, &value, &bytes);
            if (kind == 2) { fail_at(parser.line, parser.column, "Persian digits U+06F0..U+06F9 are not supported; use 0-9 or ٠-٩"); return make_token(T_BAD, "", 0, line, col); }
            if (kind == 1) {
                take_byte(); if (bytes == 2) take_byte();
                if (n + 1 < sizeof(raw)) raw[n++] = (char)('0' + value);
                continue;
            }
            if (!dot && peek_byte(0) == '.') { take_byte(); dot = 1; if (n + 1 < sizeof(raw)) raw[n++] = '.'; continue; }
            break;
        }
        raw[n] = 0; Token t = make_token(T_NUMBER, raw, n, line, col); t.number = strtod(raw, NULL); return t;
    }
    if (is_ident_start((unsigned char)c)) {
        char raw[NAME_CAP]; size_t n = 0;
        while (is_ident_part((unsigned char)peek_byte(0))) {
            int iv = 0; size_t ib = 0;
            if (source_digit(parser.offset, &iv, &ib) == 2) { fail_at(parser.line, parser.column, "Persian digits U+06F0..U+06F9 are not supported; use 0-9 or ٠-٩"); return make_token(T_BAD, "", 0, line, col); }
            int ch = take_byte(); if (n + 1 < sizeof(raw)) raw[n++] = (char)ch;
        }
        Token word = make_token(T_IDENT, raw, n, line, col);
        sw_fold_keyword(word.text);
        return word;
    }
    take_byte();
    switch (c) {
        case '{': return make_token(T_LBRACE, "{", 1, line, col); case '}': return make_token(T_RBRACE, "}", 1, line, col);
        case '(': return make_token(T_LPAREN, "(", 1, line, col); case ')': return make_token(T_RPAREN, ")", 1, line, col);
        case ',': return make_token(T_COMMA, ",", 1, line, col); case '+': return make_token(T_PLUS, "+", 1, line, col);
        case '-': return make_token(T_MINUS, "-", 1, line, col); case '*': return make_token(T_STAR, "*", 1, line, col);
        case '/': return make_token(T_SLASH, "/", 1, line, col); case '%': return make_token(T_PERCENT, "%", 1, line, col);
        case '=': if (peek_byte(0) == '=') { take_byte(); return make_token(T_EQ, "==", 2, line, col); } return make_token(T_ASSIGN, "=", 1, line, col);
        case '!': if (peek_byte(0) == '=') { take_byte(); return make_token(T_NE, "!=", 2, line, col); } return make_token(T_NOT, "!", 1, line, col);
        case '<': if (peek_byte(0) == '=') { take_byte(); return make_token(T_LE, "<=", 2, line, col); } return make_token(T_LT, "<", 1, line, col);
        case '>': if (peek_byte(0) == '=') { take_byte(); return make_token(T_GE, ">=", 2, line, col); } return make_token(T_GT, ">", 1, line, col);
        case '&': if (peek_byte(0) == '&') { take_byte(); return make_token(T_AND, "&&", 2, line, col); } break;
        case '|': if (peek_byte(0) == '|') { take_byte(); return make_token(T_OR, "||", 2, line, col); } break;
    }
    fail_at(line, col, "Unknown character / رمز غير معروف");
    return make_token(T_BAD, "", 0, line, col);
}

static void advance(void) { parser.current = scan_token(); }
static int is_word(const char *word) { return parser.current.kind == T_IDENT && strcmp(parser.current.text, word) == 0; }
static int match_kind(TokenKind kind) { if (parser.current.kind != kind) return 0; advance(); return 1; }
static int match_word(const char *a, const char *b) { if (is_word(a) || is_word(b)) { advance(); return 1; } return 0; }
static void skip_newlines(void) { while (parser.current.kind == T_NEWLINE) advance(); }
static int expect(TokenKind kind, const char *message) { if (!match_kind(kind)) { fail_token(message); return 0; } return 1; }

static int lookup(const char *name) { for (size_t i = 0; i < symbol_count; i++) if (!strcmp(symbols[i].name, name)) return (int)i; return -1; }
static void emit_indent(void) { for (int i = 0; i < indent_level; i++) fputs("    ", output_file); }
static void emit_expr(char out[EXPR_CAP], const char *piece) { size_t a = strlen(out), b = strlen(piece); if (a + b + 1 >= EXPR_CAP) { fail_token("Expression too long / التعبير طويل جداً"); return; } memcpy(out + a, piece, b + 1); }

static int precedence(TokenKind k) {
    switch (k) { case T_OR: return 1; case T_AND: return 2; case T_EQ: case T_NE: case T_LT: case T_GT: case T_LE: case T_GE: return 3; case T_PLUS: case T_MINUS: return 4; case T_STAR: case T_SLASH: case T_PERCENT: return 5; default: return 0; }
}
static const char *operator_text(TokenKind k) {
    switch (k) { case T_OR: return " || "; case T_AND: return " && "; case T_EQ: return " == "; case T_NE: return " != "; case T_LT: return " < "; case T_GT: return " > "; case T_LE: return " <= "; case T_GE: return " >= "; case T_PLUS: return " + "; case T_MINUS: return " - "; case T_STAR: return " * "; case T_SLASH: return " / "; case T_PERCENT: return " % "; default: return ""; }
}
static ValueType parse_expression(char out[EXPR_CAP], int min_prec);

static ValueType parse_primary(char out[EXPR_CAP]) {
    Token t = parser.current;
    if (match_kind(T_NUMBER)) { emit_expr(out, t.text); return V_NUMBER; }
    if (match_kind(T_STRING)) {
        emit_expr(out, "\"");
        for (const char *p = t.text; *p; p++) { char tmp[3] = {0}; if (*p == '"' || *p == '\\') { tmp[0] = '\\'; tmp[1] = *p; } else if (*p == '\n') { tmp[0] = '\\'; tmp[1] = 'n'; } else { tmp[0] = *p; } emit_expr(out, tmp); }
        emit_expr(out, "\""); return V_STRING;
    }
    if (match_kind(T_LPAREN)) { emit_expr(out, "("); ValueType type = parse_expression(out, 1); expect(T_RPAREN, "Expected ) / توقعت قوس إغلاق"); emit_expr(out, ")"); return type; }
    if (match_kind(T_MINUS) || match_kind(T_NOT) || is_word("ليس") || is_word("not")) {
        TokenKind op = t.kind; if (t.kind == T_IDENT) advance();
        emit_expr(out, op == T_MINUS ? "(-" : "(!"); parse_expression(out, 6); emit_expr(out, ")"); return op == T_MINUS ? V_NUMBER : V_BOOL;
    }
    if (parser.current.kind == T_IDENT) {
        advance();
        if (!strcmp(t.text, "صح") || !strcmp(t.text, "true")) { emit_expr(out, "1"); return V_BOOL; }
        if (!strcmp(t.text, "خطا") || !strcmp(t.text, "false")) { emit_expr(out, "0"); return V_BOOL; }
        int id = lookup(t.text);
        if (id < 0) { fail_at(t.line, t.column, "Unknown variable / متغير غير معرّف"); return V_NUMBER; }
        emit_expr(out, symbols[id].cname); return symbols[id].type;
    }
    fail_token("Expected value / توقعت قيمة أو متغيراً"); return V_NUMBER;
}

static ValueType parse_expression(char out[EXPR_CAP], int min_prec) {
    ValueType left_type = parse_primary(out);
    while (!parser.error[0]) {
        TokenKind op = parser.current.kind; int prec = precedence(op);
        if (prec < min_prec || prec == 0) break;
        advance(); char right[EXPR_CAP] = ""; ValueType right_type = parse_expression(right, prec + 1);
        if (op == T_PLUS && (left_type == V_STRING || right_type == V_STRING)) { fail_at(parser.current.line, parser.current.column, "String concatenation is not in Stage-0 yet / دمج النصوص غير مدعوم بعد"); }
        emit_expr(out, operator_text(op)); emit_expr(out, right);
        left_type = (op == T_EQ || op == T_NE || op == T_LT || op == T_GT || op == T_LE || op == T_GE || op == T_AND || op == T_OR) ? V_BOOL : V_NUMBER;
    }
    return left_type;
}

static void parse_statements(int in_block);
static void parse_block(void) {
    if (!expect(T_LBRACE, "Expected { / أضف قوس بداية الكتلة")) return;
    fputs(" {\n", output_file); indent_level++; skip_newlines(); parse_statements(1);
    if (!expect(T_RBRACE, "Unclosed block / الكتلة تحتاج إلى }") ) return;
    indent_level--; emit_indent(); fputs("}\n", output_file);
}

static void parse_statement(void) {
    Token first = parser.current;
    if (match_word("دع", "let") || match_word("متغير", "var")) {
        int mutable = !strcmp(first.text, "متغير") || !strcmp(first.text, "var");
        if (parser.current.kind != T_IDENT) { fail_token("Expected variable name / اكتب اسم المتغير"); return; }
        Token name = parser.current; advance();
        if (lookup(name.text) >= 0) { fail_at(name.line, name.column, "Variable already declared / المتغير معرّف مسبقاً"); return; }
        if (symbol_count >= SYMBOL_CAP) { fail_token("Too many variables / عدد المتغيرات كبير"); return; }
        if (!expect(T_ASSIGN, "Expected = / أضف علامة =")) return;
        char expr[EXPR_CAP] = ""; ValueType type = parse_expression(expr, 1);
        Symbol *s = &symbols[symbol_count]; snprintf(s->name, sizeof(s->name), "%s", name.text); snprintf(s->cname, sizeof(s->cname), "shaawi_v%zu", symbol_count); s->type = type; s->mutable = mutable; s->line = first.line; symbol_count++;
        emit_indent();
        if (type == V_STRING) fprintf(output_file, "const char *%s = %s;\n", s->cname, expr);
        else if (type == V_BOOL) fprintf(output_file, "int %s = %s;\n", s->cname, expr);
        else fprintf(output_file, "double %s = %s;\n", s->cname, expr);
        return;
    }
    if (match_word("اطبع", "print")) {
        if (!expect(T_LPAREN, "Expected ( after print / أضف قوساً بعد اطبع")) return;
        char expr[EXPR_CAP] = ""; ValueType type = parse_expression(expr, 1);
        if (!expect(T_RPAREN, "Expected ) / أغلق أمر الطباعة")) return;
        emit_indent();
        if (type == V_STRING) fprintf(output_file, "printf(\"%%s\\n\", %s);\n", expr);
        else if (type == V_BOOL) fprintf(output_file, "printf(\"%%s\\n\", (%s) ? \"true\" : \"false\");\n", expr);
        else fprintf(output_file, "printf(\"%%g\\n\", (double)(%s));\n", expr);
        return;
    }
    if (match_word("اذا", "if")) {
        char expr[EXPR_CAP] = ""; parse_expression(expr, 1); emit_indent(); fprintf(output_file, "if (%s)", expr); parse_block(); skip_newlines();
        if (match_word("والا", "else")) { emit_indent(); fputs("else", output_file); if (match_word("اذا", "if")) { char e[EXPR_CAP] = ""; parse_expression(e, 1); fprintf(output_file, " if (%s)", e); } parse_block(); }
        return;
    }
    if (parser.current.kind == T_IDENT) {
        Token name = parser.current; advance(); int id = lookup(name.text);
        if (!expect(T_ASSIGN, "Expected assignment = / توقعت إسناداً بعلامة =")) return;
        if (id < 0) { fail_at(name.line, name.column, "Unknown variable / متغير غير معرّف"); return; }
        if (!symbols[id].mutable) { fail_at(name.line, name.column, "Cannot assign to let constant / لا يمكن تعديل ثابت دع أو let"); return; }
        char expr[EXPR_CAP] = ""; ValueType rhs = parse_expression(expr, 1);
        if (rhs != symbols[id].type) { fail_at(name.line, name.column, "Assignment type mismatch / نوع القيمة لا يطابق المتغير"); return; }
        emit_indent(); fprintf(output_file, "%s = %s;\n", symbols[id].cname, expr); return;
    }
    fail_token("Unsupported statement in Stage-0 / تعليمة غير مدعومة في المرحلة التأسيسية");
}

static void parse_statements(int in_block) {
    skip_newlines();
    while (!parser.error[0] && parser.current.kind != T_EOF && (!in_block || parser.current.kind != T_RBRACE)) {
        parse_statement();
        if (parser.current.kind != T_NEWLINE && parser.current.kind != T_RBRACE && parser.current.kind != T_EOF && !parser.error[0]) fail_token("Expected end of line / ابدأ التعليمة التالية بسطر جديد");
        skip_newlines();
    }
}

static char *read_file(const char *path, size_t *length) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f); if (n < 0 || (unsigned long)n > SOURCE_CAP) { fclose(f); return NULL; }
    rewind(f); char *data = (char *)malloc((size_t)n + 1); if (!data) { fclose(f); return NULL; }
    size_t got = fread(data, 1, (size_t)n, f); fclose(f); data[got] = 0; *length = got; return data;
}

static int compile_file(const char *input_path, const char *output_path) {
    size_t length = 0; char *source = read_file(input_path, &length);
    if (!source) { fprintf(stderr, "shaawi: cannot read %s\n", input_path); return 1; }
    output_file = fopen(output_path, "wb"); if (!output_file) { fprintf(stderr, "shaawi: cannot write %s\n", output_path); free(source); return 1; }
    memset(&parser, 0, sizeof(parser)); parser.source = source; parser.length = length; parser.line = 1; parser.column = 1;
    symbol_count = 0; indent_level = 1;
    fputs("/* Generated by the Shaawi Stage-0 compiler. */\n#include <stdio.h>\nint main(void) {\n", output_file);
    advance(); parse_statements(0); fputs("    return 0;\n}\n", output_file);
    int io_error = fclose(output_file) != 0; free(source);
    if (parser.error[0]) { fprintf(stderr, "%s:%d:%d: %s\n", input_path, parser.error_line, parser.error_column, parser.error); remove(output_path); return 1; }
    if (io_error) { fprintf(stderr, "shaawi: failed writing output\n"); return 1; }
    fprintf(stderr, "Compiled %s -> %s\n", input_path, output_path); return 0;
}

static const char *arabic_message(const char *english) {
    static const char *const table[][2] = {
        {"A function call supports at most 255 arguments", "استدعاء الدالة يقبل 255 معاملاً كحد أقصى"},
        {"A function may have at most 255 parameters", "الدالة تقبل 255 معاملاً كحد أقصى"},
        {"Arithmetic operator requires numeric operands", "العملية الحسابية تحتاج إلى أرقام"},
        {"Block nesting exceeds AST depth limit", "تداخل الكتل تجاوز الحد المسموح"},
        {"Builtin expects 1 argument", "هذا الأمر يحتاج إلى معامل واحد"},
        {"Cannot assign to undefined variable", "لا يمكن الإسناد إلى متغير غير معرّف"},
        {"Cannot reassign constant variable", "لا يمكن تعديل ثابت"},
        {"Dictionary literal exceeds 65535 entries", "القاموس تجاوز 65535 عنصراً"},
        {"Duplicate function declaration", "الدالة معرّفة مسبقاً"},
        {"Equality operands have incompatible types", "لا يمكن مقارنة نوعين مختلفين"},
        {"Expected 'إلى' or 'to' in range loop", "توقعت «إلى» في حلقة المجال"},
        {"Expected 'في'/'in' or 'من'/'from' after loop variable", "توقعت «في» أو «من» بعد متغير الحلقة"},
        {"Expected 'نهاية' or 'end' to close block", "أغلق الكتلة بكلمة «نهاية»"},
        {"Expected 'والا' or 'نهاية' to close if block", "توقعت «والا» أو «نهاية»"},
        {"Expected end of statement", "ابدأ التعليمة التالية بسطر جديد"},
        {"Expected expression", "توقعت قيمة أو تعبيراً"},
        {"Expected function name", "اكتب اسم الدالة"},
        {"Expected loop variable name", "اكتب اسم متغير الحلقة"},
        {"Expected parameter name", "اكتب اسم المعامل"},
        {"Expected variable name", "اكتب اسم المتغير"},
        {"Expression nesting exceeds AST depth limit", "تداخل التعبير تجاوز الحد المسموح"},
        {"Floating-point literal out of range", "العدد العشري خارج المدى"},
        {"Function call argument count mismatch", "عدد معاملات الاستدعاء غير صحيح"},
        {"Functions can only be declared at top level", "تُعرّف الدوال خارج الكتل فقط"},
        {"Identifier exceeds maximum length", "الاسم أطول من الحد المسموح"},
        {"If condition must be a boolean", "شرط «اذا» يجب أن يكون صح أو خطأ"},
        {"Inconsistent return type in function", "الدالة ترجع أنواعاً مختلفة"},
        {"Integer literal out of 64-bit range", "العدد الصحيح خارج المدى"},
        {"Invalid UTF-8 byte sequence", "ترميز الملف ليس UTF-8 صحيحاً"},
        {"Invalid assignment target", "لا يمكن الإسناد إلى هذا"},
        {"List literal exceeds 65535 items", "القائمة تجاوزت 65535 عنصراً"},
        {"List index must be an integer", "فهرس القائمة يجب أن يكون عدداً صحيحاً"},
        {"Logical 'not' / 'ليس' requires a boolean", "«ليس» تحتاج إلى صح أو خطأ"},
        {"Logical operators require boolean operands", "العمليات المنطقية تحتاج إلى صح أو خطأ"},
        {"Loop nesting exceeds IR limit", "تداخل الحلقات تجاوز الحد المسموح"},
        {"Number literal exceeds maximum length", "العدد أطول من الحد المسموح"},
        {"Operator '+' requires numbers or a string", "«+» تحتاج إلى أرقام أو نص"},
        {"Ordered comparison requires two numbers or two strings", "المقارنة تحتاج إلى رقمين أو نصين"},
        {"Persian digits are not supported", "الأرقام الفارسية غير مدعومة"},
        {"Range loop bounds must be numbers", "حدود الحلقة يجب أن تكون أرقاماً"},
        {"String literal exceeds maximum length", "النص أطول من الحد المسموح"},
        {"Too many function declarations", "عدد الدوال كبير جداً"},
        {"Too many local variables in IR function", "عدد المتغيرات كبير جداً"},
        {"Too many symbols in scope checker", "عدد المتغيرات كبير جداً"},
        {"Type mismatch in assignment", "نوع القيمة لا يطابق المتغير"},
        {"Unary '-' requires a number", "إشارة السالب تحتاج إلى رقم"},
        {"Unclosed string literal", "نص غير مغلق"},
        {"Statement has no effect", "هذا السطر لا يفعل شيئاً"},
        {"Undefined function", "دالة غير معرّفة"},
        {"Undefined variable", "متغير غير معرّف"},
        {"Unknown character", "رمز غير معروف"},
        {"Unsupported statement in AST frontend", "تعليمة غير مدعومة"},
        {"Value is not indexable", "هذه القيمة لا تقبل الفهرسة"},
        {"Variable already declared in this scope", "المتغير معرّف مسبقاً"},
        {"While condition must be a boolean", "شرط «طالما» يجب أن يكون صح أو خطأ"},
        {"break / توقف is only valid inside a loop", "«توقف» داخل الحلقات فقط"},
        {"continue / تابع is only valid inside a loop", "«استمر» داخل الحلقات فقط"},
        {"for-in expects a list or dictionary", "«لكل ... في» تقبل قائمة أو قاموساً"},
        {"len / طول expects a list, dict, or string", "«طول» تقبل قائمة أو قاموساً أو نصاً"},
        {"pop / احذف expects a list", "«احذف» تقبل قائمة"},
        {"push / أضف expects 2 arguments", "«أضف» تحتاج إلى قائمة وقيمة"},
        {"push / أضف expects a list as first argument", "المعامل الأول لـ«أضف» قائمة"},
        {"return / أرجع is only valid inside a function", "«ارجع» داخل الدوال فقط"},
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++)
        if (strcmp(english, table[i][0]) == 0) return table[i][1];
    return NULL;
}

static int sw_origin(int global, char *file, size_t cap, int *line);

static void report(const char *path, const SwAstError *err) {
    const char *ar = arabic_message(err->message);
    char file[1024];
    int line = err->line;
    if (sw_origin(err->line, file, sizeof file, &line)) path = file;
    else line = err->line;
    fprintf(stderr, "%s:%d:%d: %s%s%s\n", path, line, err->column, err->message, ar ? " / " : "", ar ? ar : "");
}


#define SW_IMPORT_DEPTH_LIMIT 16
#define SW_IMPORT_MAX_FILES 64

typedef struct {
    char *seen[SW_IMPORT_MAX_FILES];
    size_t seen_count;
    char *buf;
    size_t len;
    size_t cap;
} SwImportCtx;

static int sw_imp_append(SwImportCtx *ctx, const char *s, size_t n) {
    if (n == 0) return 1;
    if (ctx->len + n + 1u > ctx->cap) {
        size_t nx = ctx->cap ? ctx->cap * 2u : 1024u;
        while (nx < ctx->len + n + 1u) nx *= 2u;
        if (nx > SOURCE_CAP) return 0;
        char *g = (char *)realloc(ctx->buf, nx);
        if (!g) return 0;
        ctx->buf = g;
        ctx->cap = nx;
    }
    memcpy(ctx->buf + ctx->len, s, n);
    ctx->len += n;
    ctx->buf[ctx->len] = '\0';
    return 1;
}

static int sw_imp_seen(const SwImportCtx *ctx, const char *path) {
    for (size_t i = 0; i < ctx->seen_count; i++)
        if (strcmp(ctx->seen[i], path) == 0) return 1;
    return 0;
}

static void sw_imp_free(SwImportCtx *ctx) {
    for (size_t i = 0; i < ctx->seen_count; i++) free(ctx->seen[i]);
    free(ctx->buf);
    memset(ctx, 0, sizeof(*ctx));
}


static int sw_ns_is_id_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c >= 0x80u;
}

typedef struct { char **names; size_t count, cap; } SwSymList;
static void sw_symlist_free(SwSymList *l) {
    for (size_t i = 0; i < l->count; i++) free(l->names[i]);
    free(l->names); l->names = NULL; l->count = 0; l->cap = 0;
}
static int sw_symlist_add(SwSymList *l, const char *s, size_t n) {
    for (size_t i = 0; i < l->count; i++)
        if (strlen(l->names[i]) == n && strncmp(l->names[i], s, n) == 0) return 1;
    if (l->count == l->cap) {
        size_t nc = l->cap ? l->cap * 2u : 8u;
        char **g = (char **)realloc(l->names, nc * sizeof(*g));
        if (!g) return 0;
        l->names = g; l->cap = nc;
    }
    char *copy = (char *)malloc(n + 1u);
    if (!copy) return 0;
    memcpy(copy, s, n); copy[n] = '\0';
    l->names[l->count++] = copy;
    return 1;
}
static int sw_symlist_has(const SwSymList *l, const char *s, size_t n) {
    for (size_t i = 0; i < l->count; i++)
        if (strlen(l->names[i]) == n && strncmp(l->names[i], s, n) == 0) return 1;
    return 0;
}

typedef struct { char alias[128]; SwSymList syms; } SwNsEntry;
typedef struct { SwNsEntry *items; size_t count, cap; } SwNsList;
static void sw_nslist_free(SwNsList *nl) {
    for (size_t i = 0; i < nl->count; i++) sw_symlist_free(&nl->items[i].syms);
    free(nl->items); nl->items = NULL; nl->count = 0; nl->cap = 0;
}

static void sw_collect_exports(const char *src, size_t len, SwSymList *out) {
    static const char *const decls[] = { "function", "دالة", "fn", "func", "struct", "سجل", "record" };
    size_t pos = 0;
    while (pos < len) {
        size_t lstart = pos;
        while (pos < len && src[pos] != '\n') pos++;
        size_t lend = pos;
        if (pos < len && src[pos] == '\n') pos++;
        size_t p = lstart;
        while (p < lend && (src[p] == ' ' || src[p] == '\t')) p++;
        size_t kwlen = 0;
        for (size_t k = 0; k < sizeof(decls) / sizeof(decls[0]); k++) {
            size_t dl = strlen(decls[k]);
            if (lend - p > dl && strncmp(src + p, decls[k], dl) == 0 &&
                (src[p + dl] == ' ' || src[p + dl] == '\t')) { kwlen = dl; break; }
        }
        if (!kwlen) continue;
        size_t q = p + kwlen;
        while (q < lend && (src[q] == ' ' || src[q] == '\t')) q++;
        size_t idstart = q;
        while (q < lend && sw_ns_is_id_char((unsigned char)src[q])) q++;
        if (q > idstart) (void)sw_symlist_add(out, src + idstart, q - idstart);
    }
}

static char *sw_rewrite_module(const char *src, size_t len, const char *alias, const SwSymList *exports, size_t *out_len) {
    size_t cap = len + 128u, n = 0;
    size_t alen = strlen(alias);
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    size_t i = 0;
    while (i < len) {
        /* Copy strings verbatim */
        if (src[i] == '"' || src[i] == '\'') {
            char q = src[i];
            if (n + 2u >= cap) { cap *= 2u; buf = (char *)realloc(buf, cap); if (!buf) return NULL; }
            buf[n++] = src[i++];
            while (i < len) {
                if (n + 3u >= cap) { cap *= 2u; buf = (char *)realloc(buf, cap); if (!buf) return NULL; }
                char c = src[i++];
                buf[n++] = c;
                if (c == '\\' && i < len) buf[n++] = src[i++];
                else if (c == q) break;
            }
            continue;
        }
        /* Copy // or # comments verbatim */
        if ((src[i] == '/' && i + 1u < len && src[i + 1u] == '/') || src[i] == '#') {
            while (i < len && src[i] != '\n') {
                if (n + 2u >= cap) { cap *= 2u; buf = (char *)realloc(buf, cap); if (!buf) return NULL; }
                buf[n++] = src[i++];
            }
            continue;
        }
        /* Identifiers */
        if (sw_ns_is_id_char((unsigned char)src[i])) {
            size_t st = i;
            while (i < len && sw_ns_is_id_char((unsigned char)src[i])) i++;
            size_t il = i - st;
            int prev_dot = (st > 0 && src[st - 1] == '.');
            if (!prev_dot && sw_symlist_has(exports, src + st, il)) {
                size_t need = alen + 2u + il + 1u;
                while (n + need >= cap) { cap *= 2u; buf = (char *)realloc(buf, cap); if (!buf) return NULL; }
                memcpy(buf + n, alias, alen); n += alen;
                buf[n++] = '_'; buf[n++] = '_';
                memcpy(buf + n, src + st, il); n += il;
            } else {
                while (n + il + 1u >= cap) { cap *= 2u; buf = (char *)realloc(buf, cap); if (!buf) return NULL; }
                memcpy(buf + n, src + st, il); n += il;
            }
            continue;
        }
        if (n + 2u >= cap) { cap *= 2u; buf = (char *)realloc(buf, cap); if (!buf) return NULL; }
        buf[n++] = src[i++];
    }
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static int sw_append_ns_line(SwImportCtx *ctx, const char *line, size_t len, const SwNsList *ns) {
    if (ns->count == 0u) return sw_imp_append(ctx, line, len);
    size_t i = 0;
    while (i < len) {
        if (line[i] == '"' || line[i] == '\'') {
            char q = line[i++];
            if (!sw_imp_append(ctx, &q, 1u)) return 0;
            while (i < len) {
                char c = line[i++];
                if (!sw_imp_append(ctx, &c, 1u)) return 0;
                if (c == '\\' && i < len) { char e = line[i++]; if (!sw_imp_append(ctx, &e, 1u)) return 0; }
                else if (c == q) break;
            }
            continue;
        }
        if ((line[i] == '/' && i + 1u < len && line[i + 1u] == '/') || line[i] == '#') {
            return sw_imp_append(ctx, line + i, len - i);
        }
        if (sw_ns_is_id_char((unsigned char)line[i])) {
            size_t st = i;
            while (i < len && sw_ns_is_id_char((unsigned char)line[i])) i++;
            size_t il = i - st;
            if (i < len && line[i] == '.' && i + 1u < len && sw_ns_is_id_char((unsigned char)line[i + 1u])) {
                size_t mstart = i + 1u, m = mstart;
                while (m < len && sw_ns_is_id_char((unsigned char)line[m])) m++;
                size_t ml = m - mstart;
                int matched = 0;
                for (size_t k = 0; k < ns->count; k++) {
                    if (strlen(ns->items[k].alias) == il &&
                        strncmp(ns->items[k].alias, line + st, il) == 0 &&
                        sw_symlist_has(&ns->items[k].syms, line + mstart, ml)) {
                        if (!sw_imp_append(ctx, line + st, il) ||
                            !sw_imp_append(ctx, "__", 2u) ||
                            !sw_imp_append(ctx, line + mstart, ml)) return 0;
                        i = m;
                        matched = 1;
                        break;
                    }
                }
                if (matched) continue;
            }
            if (!sw_imp_append(ctx, line + st, il)) return 0;
            continue;
        }
        if (!sw_imp_append(ctx, line + i, 1u)) return 0;
        i++;
    }
    return 1;
}

/* علامة "#@ <سطر> <ملف>" تعني أن السطر التالي هو ذلك السطر من ذلك الملف */
static char *g_source_map = NULL;

static int sw_mark(SwImportCtx *ctx, const char *path, int line) {
    char m[1100];
    int n = snprintf(m, sizeof m, "#@ %d %s\n", line, path);
    return n > 0 && (size_t)n < sizeof m && sw_imp_append(ctx, m, (size_t)n);
}

/* يحوّل سطراً في المصدر المدمج إلى ملفه وسطره الأصليين */
static int sw_origin(int global, char *file, size_t cap, int *line) {
    const char *p = g_source_map;
    int n = 1, found = 0;
    while (p && *p && n < global) {
        const char *end = strchr(p, '\n');
        int base = 0, off = 0;
        if (strncmp(p, "#@ ", 3) == 0 && sscanf(p + 3, "%d %n", &base, &off) == 1) {
            size_t len = end ? (size_t)(end - (p + 3 + off)) : strlen(p + 3 + off);
            if (len >= cap) len = cap - 1u;
            memcpy(file, p + 3 + off, len);
            file[len] = '\0';
            *line = base + (global - n - 1);
            found = 1;
        }
        if (!end) break;
        p = end + 1;
        n++;
    }
    return found;
}

static const char *g_main_path = "";

static void c_location(int global, char *buf, size_t cap) {
    char file[1024];
    int line = global;
    const char *path = sw_origin(global, file, sizeof file, &line) ? file : g_main_path;
    snprintf(buf, cap, "%s:%d", path, line);
}

static int sw_load_with_imports(SwImportCtx *ctx, const char *path, int depth, char *err, size_t err_cap) {
    if (depth > SW_IMPORT_DEPTH_LIMIT) {
        snprintf(err, err_cap, "Import depth exceeded (%d) at %s / عمق الاستيراد تجاوز الحد", SW_IMPORT_DEPTH_LIMIT, path);
        return 0;
    }
    char *canon = realpath(path, NULL);
    const char *key = canon ? canon : path;
    if (sw_imp_seen(ctx, key)) { free(canon); return 1; }
    if (ctx->seen_count >= SW_IMPORT_MAX_FILES) {
        free(canon);
        snprintf(err, err_cap, "Too many imported files / عدد الملفات المستوردة كبير جداً");
        return 0;
    }
    size_t klen = strlen(key);
    ctx->seen[ctx->seen_count] = (char *)malloc(klen + 1u);
    if (!ctx->seen[ctx->seen_count]) { free(canon); snprintf(err, err_cap, "Out of memory"); return 0; }
    memcpy(ctx->seen[ctx->seen_count], key, klen + 1u);
    ctx->seen_count++;

    size_t flen = 0;
    char *src = read_file(path, &flen);
    if (!src) {
        free(canon);
        snprintf(err, err_cap, "shaawi: cannot read %s", path);
        return 0;
    }

    /* Extract directory of current file for relative imports */
    const char *slash = strrchr(path, '/');
    size_t dir_len = slash ? (size_t)(slash - path + 1) : 0u;

    SwNsList ns_list = {0};
    size_t pos = 0;
    int file_line = 0;
    if (!sw_mark(ctx, path, 1)) { free(src); free(canon); snprintf(err, err_cap, "Combined source too large"); return 0; }
    while (pos < flen) {
        file_line++;
        size_t lstart = pos;
        while (pos < flen && src[pos] != '\n') pos++;
        size_t lend = pos;
        if (pos < flen && src[pos] == '\n') pos++;

        /* Trim leading spaces/tabs to inspect directive */
        size_t p = lstart;
        while (p < lend && (src[p] == ' ' || src[p] == '\t')) p++;
        const char *kw_en = "import";
        const char *kw_ar = "استورد";
        size_t kw_len = 0;
        if (lend - p > 6 && strncmp(src + p, kw_en, 6) == 0 && (src[p + 6] == ' ' || src[p + 6] == '\t')) kw_len = 6;
        else if (lend - p > strlen(kw_ar) && strncmp(src + p, kw_ar, strlen(kw_ar)) == 0 &&
                 (src[p + strlen(kw_ar)] == ' ' || src[p + strlen(kw_ar)] == '\t')) kw_len = strlen(kw_ar);

        if (kw_len > 0) {
            size_t q = p + kw_len;
            while (q < lend && (src[q] == ' ' || src[q] == '\t')) q++;
            if (q < lend && (src[q] == '"' || src[q] == '\'')) {
                char quote = src[q++];
                size_t rstart = q;
                while (q < lend && src[q] != quote) q++;
                if (q >= lend) {
                    free(src); free(canon);
                    snprintf(err, err_cap, "Unclosed import path in %s / مسار الاستيراد غير مغلق", path);
                    return 0;
                }
                size_t rlen = q - rstart;
                char rel[512];
                if (rlen >= sizeof(rel)) {
                    free(src); free(canon);
                    snprintf(err, err_cap, "Import path too long / مسار الاستيراد طويل جداً");
                    return 0;
                }
                memcpy(rel, src + rstart, rlen);
                rel[rlen] = '\0';
                char full[1024];
                if (rel[0] != '/' && dir_len > 0 && dir_len + rlen < sizeof(full)) {
                    memcpy(full, path, dir_len);
                    memcpy(full + dir_len, rel, rlen + 1u);
                } else {
                    snprintf(full, sizeof(full), "%s", rel);
                }
                /* Optional namespace alias: `as <name>` / `كـ <name>` / `ك <name>` / `باسم <name>` */
                char alias[128] = {0};
                size_t aq = q + 1u;
                while (aq < lend && (src[aq] == ' ' || src[aq] == '\t')) aq++;
                const char *as_kws[] = { "as", "كـ", "باسم", "ك" };
                for (size_t k = 0; k < sizeof(as_kws) / sizeof(as_kws[0]); k++) {
                    size_t kl = strlen(as_kws[k]);
                    if (lend - aq > kl && strncmp(src + aq, as_kws[k], kl) == 0 &&
                        (src[aq + kl] == ' ' || src[aq + kl] == '\t')) {
                        aq += kl;
                        while (aq < lend && (src[aq] == ' ' || src[aq] == '\t')) aq++;
                        size_t ast = aq;
                        while (aq < lend && sw_ns_is_id_char((unsigned char)src[aq])) aq++;
                        if (aq > ast && (aq - ast) < sizeof(alias)) {
                            memcpy(alias, src + ast, aq - ast);
                            alias[aq - ast] = '\0';
                        }
                        break;
                    }
                }
                if (alias[0] != '\0') {
                    SwImportCtx mod_ctx = {0};
                    if (!sw_load_with_imports(&mod_ctx, full, depth + 1, err, err_cap)) {
                        sw_imp_free(&mod_ctx); sw_nslist_free(&ns_list); free(src); free(canon);
                        return 0;
                    }
                    const char *msrc = mod_ctx.buf ? mod_ctx.buf : "";
                    size_t mlen = mod_ctx.len;
                    SwSymList exports = {0};
                    sw_collect_exports(msrc, mlen, &exports);
                    size_t rmlen = 0;
                    char *rewritten = sw_rewrite_module(msrc, mlen, alias, &exports, &rmlen);
                    sw_imp_free(&mod_ctx);
                    if (!rewritten || !sw_imp_append(ctx, rewritten, rmlen) || !sw_imp_append(ctx, "\n", 1u)) {
                        free(rewritten); sw_symlist_free(&exports); sw_nslist_free(&ns_list); free(src); free(canon);
                        snprintf(err, err_cap, "Out of memory processing namespaced import");
                        return 0;
                    }
                    free(rewritten);
                    if (ns_list.count == ns_list.cap) {
                        size_t nc = ns_list.cap ? ns_list.cap * 2u : 4u;
                        SwNsEntry *g = (SwNsEntry *)realloc(ns_list.items, nc * sizeof(*g));
                        if (!g) { sw_symlist_free(&exports); sw_nslist_free(&ns_list); free(src); free(canon); return 0; }
                        ns_list.items = g; ns_list.cap = nc;
                    }
                    memcpy(ns_list.items[ns_list.count].alias, alias, sizeof(alias));
                    ns_list.items[ns_list.count].syms = exports;
                    ns_list.count++;
                } else {
                    if (!sw_load_with_imports(ctx, full, depth + 1, err, err_cap)) {
                        sw_nslist_free(&ns_list); free(src); free(canon);
                        return 0;
                    }
                    if (!sw_imp_append(ctx, "\n", 1u)) {
                        sw_nslist_free(&ns_list); free(src); free(canon);
                        snprintf(err, err_cap, "Combined source too large");
                        return 0;
                    }
                }
                if (!sw_mark(ctx, path, file_line + 1)) {
                    sw_nslist_free(&ns_list); free(src); free(canon);
                    snprintf(err, err_cap, "Combined source too large");
                    return 0;
                }
                continue;
            }
        }
        if (!sw_append_ns_line(ctx, src + lstart, (pos - lstart), &ns_list)) {
            sw_nslist_free(&ns_list); free(src); free(canon);
            snprintf(err, err_cap, "Combined source too large");
            return 0;
        }
    }
    sw_nslist_free(&ns_list);
    free(src);
    free(canon);
    return 1;
}

static char *read_file_expanded(const char *path, char *err, size_t err_cap) {
    SwImportCtx ctx = {0};
    if (!sw_load_with_imports(&ctx, path, 0, err, err_cap)) {
        sw_imp_free(&ctx);
        return NULL;
    }
    char *out = ctx.buf ? ctx.buf : (char *)calloc(1u, 1u);
    ctx.buf = NULL;
    sw_imp_free(&ctx);
    free(g_source_map);
    g_source_map = (char *)malloc(strlen(out) + 1u);
    if (g_source_map) strcpy(g_source_map, out);
    return out;
}

static int compile_swb_v2(const char *input_path, const char *output_path) {
    char imp_err[512] = {0};
    char *source = read_file_expanded(input_path, imp_err, sizeof(imp_err));
    if (!source) {
        fprintf(stderr, "%s\n", imp_err[0] ? imp_err : "shaawi: cannot read input");
        return 1;
    }
    SwAstProgram prog = {0};
    SwIrModule mod = {0};
    SwAstError err = {0};
    if (!sw_ast_parse(source, &prog, &err)) {
        report(input_path, &err);
        free(source);
        return 1;
    }
    if (!sw_ir_lower(&prog, &mod, &err)) {
        report(input_path, &err);
        sw_ast_program_free(&prog);
        free(source);
        return 1;
    }
    if (!sw_ir_emit_swb(&mod, output_path, &err)) {
        report(input_path, &err);
        sw_ir_module_free(&mod);
        sw_ast_program_free(&prog);
        free(source);
        return 1;
    }
    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);
    free(source);
    fprintf(stderr, "Compiled %s -> %s (SWBC 1.1)\n", input_path, output_path);
    return 0;
}

static int compile_c_v2(const char *input_path, const char *output_path) {
    char imp_err[512] = {0};
    char *source = read_file_expanded(input_path, imp_err, sizeof(imp_err));
    if (!source) {
        fprintf(stderr, "%s\n", imp_err[0] ? imp_err : "shaawi: cannot read input");
        return 1;
    }
    SwAstProgram prog = {0};
    SwIrModule mod = {0};
    SwAstError err = {0};
    if (!sw_ast_parse(source, &prog, &err)) {
        report(input_path, &err);
        free(source);
        return 1;
    }
    if (!sw_ir_lower(&prog, &mod, &err)) {
        report(input_path, &err);
        sw_ast_program_free(&prog);
        free(source);
        return 1;
    }
    g_main_path = input_path;
    sw_c_location = c_location;
    if (!sw_ir_emit_c(&mod, output_path, &err)) {
        report(input_path, &err);
        sw_ir_module_free(&mod);
        sw_ast_program_free(&prog);
        free(source);
        return 1;
    }
    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);
    free(source);
    fprintf(stderr, "Compiled %s -> %s (C11)\n", input_path, output_path);
    return 0;
}

static int compile_native(const char *input_path, const char *output_path, int legacy) {
#ifdef _WIN32
    char tmp_c[512];
    const char *tmp_dir = getenv("TEMP");
    snprintf(tmp_c, sizeof(tmp_c), "%s/shaawi_nat_%ld.c", (tmp_dir && tmp_dir[0]) ? tmp_dir : ".", (long)_getpid());
#else
    char tmp_c[128];
    snprintf(tmp_c, sizeof(tmp_c), "/tmp/shaawi_nat_%ld.c", (long)getpid());
#endif
    int gen_rc = legacy ? compile_file(input_path, tmp_c) : compile_c_v2(input_path, tmp_c);
    if (gen_rc != 0) {
        remove(tmp_c);
        return gen_rc;
    }
    const char *env_cc = getenv("CC");
    const char *cc = (env_cc && env_cc[0]) ? env_cc : "cc";
#ifdef _WIN32
    const char *args[] = { cc, "-std=c11", "-O2", tmp_c, "-o", output_path, "-lm", NULL };
    intptr_t status = _spawnvp(_P_WAIT, cc, args);
    remove(tmp_c);
    if (status != 0) {
        fprintf(stderr, "shaawi: native C compilation failed\n");
        return 1;
    }
#else
    pid_t pid = fork();
    if (pid < 0) {
        perror("shaawi: fork");
        remove(tmp_c);
        return 1;
    }
    if (pid == 0) {
        char *args[] = { (char *)cc, "-std=c11", "-O2", tmp_c, "-o", (char *)output_path, "-lm", "-ldl", NULL };
        execvp(cc, args);
        perror("shaawi: execvp");
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            perror("shaawi: waitpid");
            remove(tmp_c);
            return 1;
        }
    }
    remove(tmp_c);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "shaawi: native C compilation failed\n");
        return 1;
    }
#endif
    fprintf(stderr, "Compiled %s -> %s (native)\n", input_path, output_path);
    return 0;
}

static int run_source_direct(const char *input_path, unsigned long long step_limit) {
    char imp_err[512] = {0};
    char *source = read_file_expanded(input_path, imp_err, sizeof(imp_err));
    if (!source) {
        fprintf(stderr, "%s\n", imp_err[0] ? imp_err : "shaawi: cannot read input");
        return 1;
    }
    SwAstProgram prog = {0};
    SwIrModule mod = {0};
    SwAstError err = {0};
    if (!sw_ast_parse(source, &prog, &err)) {
        report(input_path, &err);
        free(source);
        return 1;
    }
    if (!sw_ir_lower(&prog, &mod, &err)) {
        report(input_path, &err);
        sw_ast_program_free(&prog);
        free(source);
        return 1;
    }
    unsigned char *swb = NULL;
    size_t swb_len = 0;
    if (!sw_ir_emit_swb_mem(&mod, &swb, &swb_len, &err)) {
        report(input_path, &err);
        sw_ir_module_free(&mod);
        sw_ast_program_free(&prog);
        free(source);
        return 1;
    }
    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);
    free(source);

    char vm_err[512] = {0};
    int rc = shaawi_vm_run_with_limit(swb, swb_len, step_limit, stdout, vm_err, sizeof(vm_err));
    free(swb);
    if (rc != 0) {
        char *at = strstr(vm_err, "(line ");
        char file[1024];
        int line = 0;
        if (at && sw_origin(atoi(at + 6), file, sizeof file, &line)) {
            *at = '\0';
            fprintf(stderr, "%s:%d: %s\n", file, line, vm_err);
        } else {
            fprintf(stderr, "%s: %s\n", input_path, vm_err[0] ? vm_err : "execution failed");
        }
    }
    return rc;
}

static int run_bytecode(const char *path, unsigned long long step_limit) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "shaawi: cannot read %s\n", path); return 1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); fprintf(stderr, "shaawi: cannot seek %s\n", path); return 1; }
    long n = ftell(f);
    if (n < 0 || n > 16 * 1024 * 1024) { fclose(f); fprintf(stderr, "shaawi: invalid SWB file size\n"); return 1; }
    rewind(f);
    unsigned char *data = (unsigned char *)malloc((size_t)n ? (size_t)n : 1);
    if (!data) { fclose(f); fprintf(stderr, "shaawi: out of memory reading SWB\n"); return 1; }
    size_t got = fread(data, 1, (size_t)n, f);
    int read_error = ferror(f); fclose(f);
    if (read_error || got != (size_t)n) { free(data); fprintf(stderr, "shaawi: failed reading %s\n", path); return 1; }
    char error[512] = {0};
    int result = shaawi_vm_run_with_limit(data, got, step_limit, stdout, error, sizeof(error));
    free(data);
    if (result != 0) fprintf(stderr, "%s: %s\n", path, error[0] ? error : "execution failed");
    return result;
}


static int repl_starts_word(const char *s, const char *w) {
    size_t n = strlen(w);
    if (strncmp(s, w, n) != 0) return 0;
    unsigned char c = (unsigned char)s[n];
    return c == '\0' || c == ' ' || c == '\t' || c == '(' || c == '{' || c == '\r' || c == '\n';
}

static int repl_is_print_or_input(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    if (repl_starts_word(s, "اطبع") || repl_starts_word(s, "print")) return 1;
    if (strstr(s, "اقرأ") || strstr(s, "اقرا") || strstr(s, "إقرأ") || strstr(s, "input(")) return 1;
    return 0;
}

static int repl_is_stmt_keyword(const char *s) {
    static const char *const kws[] = {
        "متغير", "ثابت", "دع", "let", "const", "var",
        "اطبع", "print", "اذا", "إذا", "if",
        "لكل", "for", "طالما", "بينما", "while",
        "دالة", "func", "function", "جرب", "try",
        "سجل", "struct", "استورد", "import", "ارمي", "throw",
        "ارجع", "return", "توقف", "break", "استمر", "continue"
    };
    while (*s == ' ' || *s == '\t') s++;
    for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); i++) {
        if (repl_starts_word(s, kws[i])) return 1;
    }
    return 0;
}

static void repl_update_depth(const char *line, int *brace_depth, int *end_depth) {
    int in_str = 0, esc = 0;
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '#') return;
    for (const char *c = p; *c; c++) {
        if (esc) { esc = 0; continue; }
        if (*c == '\\' && in_str) { esc = 1; continue; }
        if (*c == '"') { in_str = !in_str; continue; }
        if (in_str) continue;
        if (*c == '#') break;
        if (*c == '{') (*brace_depth)++;
        else if (*c == '}' && *brace_depth > 0) (*brace_depth)--;
    }
    if (strchr(p, '{') != NULL || strchr(p, '}') != NULL) return;
    if (repl_starts_word(p, "اذا") || repl_starts_word(p, "إذا") ||
        repl_starts_word(p, "لكل") || repl_starts_word(p, "طالما") ||
        repl_starts_word(p, "بينما") || repl_starts_word(p, "دالة") ||
        repl_starts_word(p, "جرب") || repl_starts_word(p, "if") ||
        repl_starts_word(p, "for") || repl_starts_word(p, "while") ||
        repl_starts_word(p, "func") || repl_starts_word(p, "try")) {
        (*end_depth)++;
    } else if ((repl_starts_word(p, "نهاية") || repl_starts_word(p, "end")) && *end_depth > 0) {
        (*end_depth)--;
    }
}

static int repl_compile_and_run(const char *code, unsigned long long step_limit, SwAstError *err_out, char *vm_err, size_t vm_err_cap) {
    SwAstProgram prog = {0};
    SwIrModule mod = {0};
    if (!sw_ast_parse(code, &prog, err_out)) return 0;
    if (!sw_ir_lower(&prog, &mod, err_out)) {
        sw_ast_program_free(&prog);
        return 0;
    }
    unsigned char *swb = NULL;
    size_t swb_len = 0;
    if (!sw_ir_emit_swb_mem(&mod, &swb, &swb_len, err_out)) {
        sw_ir_module_free(&mod);
        sw_ast_program_free(&prog);
        return 0;
    }
    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);
    int rc = shaawi_vm_run_with_limit(swb, swb_len, step_limit, stdout, vm_err, vm_err_cap);
    free(swb);
    return rc == 0 ? 1 : -1;
}

static int run_repl(void) {
    char *defs = (char *)calloc(1, 1);
    size_t defs_len = 0, defs_cap = 1;
    char *buf = (char *)calloc(1, 1);
    size_t buf_len = 0, buf_cap = 1;
    if (!defs || !buf) { free(defs); free(buf); fprintf(stderr, "shaawi: out of memory\n"); return 1; }

    int brace_depth = 0, end_depth = 0;
    char line[4096];
    puts("شاوي — الوضع التفاعلي (REPL)");
    puts("اكتب «مساعدة» للأوامر، أو «خروج» للإنهاء.");

    for (;;) {
        fputs((brace_depth > 0 || end_depth > 0) ? "...   " : "شاوي> ", stdout);
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) {
            putchar('\n');
            break;
        }
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';

        const char *trim = line;
        while (*trim == ' ' || *trim == '\t') trim++;

        if (buf_len == 0) {
            if (*trim == '\0') continue;
            if (strcmp(trim, "خروج") == 0 || strcmp(trim, "exit") == 0 || strcmp(trim, "quit") == 0) break;
            if (strcmp(trim, "مساعدة") == 0 || strcmp(trim, "help") == 0) {
                puts("أوامر الوضع التفاعلي: مساعدة | عرض | امسح | خروج");
                continue;
            }
            if (strcmp(trim, "امسح") == 0 || strcmp(trim, "clear") == 0) {
                defs_len = 0; defs[0] = '\0';
                puts("تم مسح الجلسة.");
                continue;
            }
            if (strcmp(trim, "عرض") == 0 || strcmp(trim, "history") == 0) {
                if (defs_len == 0) puts("(الجلسة فارغة)");
                else puts(defs);
                continue;
            }
        }

        size_t need = buf_len + l + 2;
        if (need > buf_cap) {
            size_t ncap = buf_cap * 2;
            while (ncap < need) ncap *= 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { fprintf(stderr, "shaawi: out of memory\n"); break; }
            buf = nb; buf_cap = ncap;
        }
        memcpy(buf + buf_len, line, l);
        buf_len += l;
        buf[buf_len++] = '\n';
        buf[buf_len] = '\0';

        repl_update_depth(line, &brace_depth, &end_depth);
        if (brace_depth > 0 || end_depth > 0) continue;

        int is_multi = (strchr(buf, '\n') != buf + buf_len - 1);
        size_t cand_len = defs_len + buf_len + 2;
        char *cand = (char *)malloc(cand_len);
        if (!cand) { fprintf(stderr, "shaawi: out of memory\n"); break; }
        memcpy(cand, defs, defs_len);
        memcpy(cand + defs_len, buf, buf_len + 1);

        SwAstError err = {0};
        char vm_err[512] = {0};
        int res = 0;
        int wrapped = 0;
        int try_wrap_first = 0;
        if (!is_multi && !repl_is_stmt_keyword(buf)) {
            const char *t = buf;
            while (*t == ' ' || *t == '\t') t++;
            if (!repl_starts_word(t, "اضف") && !repl_starts_word(t, "احذف") &&
                !repl_starts_word(t, "push") && !repl_starts_word(t, "pop") &&
                !repl_is_print_or_input(t)) {
                int has_assign = 0, in_s = 0, esc = 0;
                for (const char *c = t; *c; c++) {
                    if (esc) { esc = 0; continue; }
                    if (*c == '\\' && in_s) { esc = 1; continue; }
                    if (*c == '"') { in_s = !in_s; continue; }
                    if (in_s) continue;
                    if (*c == '=' && c[1] != '=' && (c == t || (c[-1] != '=' && c[-1] != '!' && c[-1] != '<' && c[-1] != '>'))) {
                        has_assign = 1;
                        break;
                    }
                }
                if (!has_assign) try_wrap_first = 1;
            }
        }

        if (try_wrap_first) {
            char *trimmed = (char *)malloc(buf_len + 1);
            if (trimmed) {
                memcpy(trimmed, buf, buf_len + 1);
                size_t tl = strlen(trimmed);
                while (tl > 0 && (trimmed[tl - 1] == '\n' || trimmed[tl - 1] == '\r' || trimmed[tl - 1] == ' ' || trimmed[tl - 1] == '\t')) trimmed[--tl] = '\0';
                char *wcand = (char *)malloc(defs_len + tl + 32);
                if (wcand) {
                    snprintf(wcand, defs_len + tl + 32, "%sاطبع (%s)\n", defs, trimmed);
                    res = repl_compile_and_run(wcand, 0, &err, vm_err, sizeof(vm_err));
                    if (res == 1 || res == -1) wrapped = 1;
                    free(wcand);
                }
                free(trimmed);
            }
        }
        if (!wrapped) {
            err = (SwAstError){0};
            vm_err[0] = '\0';
            res = repl_compile_and_run(cand, 0, &err, vm_err, sizeof(vm_err));
        }
        free(cand);

        if (res == 0) {
            report("repl", &err);
        } else if (res == -1) {
            fprintf(stderr, "repl: %s\n", vm_err[0] ? vm_err : "execution failed");
        } else if (!wrapped && (is_multi || !repl_is_print_or_input(buf))) {
            size_t dneed = defs_len + buf_len + 1;
            if (dneed > defs_cap) {
                size_t ncap = defs_cap * 2;
                while (ncap < dneed) ncap *= 2;
                char *nd = (char *)realloc(defs, ncap);
                if (!nd) { fprintf(stderr, "shaawi: out of memory\n"); break; }
                defs = nd; defs_cap = ncap;
            }
            memcpy(defs + defs_len, buf, buf_len + 1);
            defs_len += buf_len;
        }

        buf_len = 0;
        buf[0] = '\0';
    }

    free(defs);
    free(buf);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "repl") == 0)) {
        return run_repl();
    }
    int legacy = 0;
    if (argc > 2 && (strcmp(argv[2], "--legacy") == 0 || strcmp(argv[2], "--v2") == 0)) {
        legacy = strcmp(argv[2], "--legacy") == 0;
        for (int i = 2; i + 1 < argc; i++) argv[i] = argv[i + 1];
        argc--;
    }
    if (argc == 2 && strcmp(argv[1], "-h") != 0 && strcmp(argv[1], "--help") != 0) {
        size_t n = strlen(argv[1]);
        if ((n >= 4 && strcmp(argv[1] + n - 4, ".shw") == 0) ||
            (n >= 7 && strcmp(argv[1] + n - 7, ".shaawi") == 0)) {
            return run_source_direct(argv[1], 0);
        }
    }
    if (argc == 4 && strcmp(argv[2], "--max-steps") == 0) {
        size_t n = strlen(argv[1]);
        if ((n >= 4 && strcmp(argv[1] + n - 4, ".shw") == 0) ||
            (n >= 7 && strcmp(argv[1] + n - 7, ".shaawi") == 0)) {
            char *end = NULL; unsigned long long lim = strtoull(argv[3], &end, 10);
            if (!argv[3][0] || (end && *end) || lim == 0) { fprintf(stderr, "shaawi: invalid --max-steps value\n"); return 2; }
            return run_source_direct(argv[1], lim);
        }
    }
    if (argc == 3 && strcmp(argv[1], "run") == 0) {
        size_t n = strlen(argv[2]);
        if ((n >= 4 && strcmp(argv[2] + n - 4, ".shw") == 0) ||
            (n >= 7 && strcmp(argv[2] + n - 7, ".shaawi") == 0)) {
            return run_source_direct(argv[2], 0);
        }
        return run_bytecode(argv[2], 0);
    }
    if (argc == 5 && strcmp(argv[1], "run") == 0 && strcmp(argv[3], "--max-steps") == 0) {
        char *end = NULL; unsigned long long lim = strtoull(argv[4], &end, 10);
        if (!argv[4][0] || (end && *end) || lim == 0) { fprintf(stderr, "shaawi: invalid --max-steps value\n"); return 2; }
        return run_bytecode(argv[2], lim);
    }
    if (argc == 5 && strcmp(argv[3], "-o") == 0 && strcmp(argv[1], "build") == 0)
        return legacy ? shaawi_compile_swb(argv[2], argv[4]) : compile_swb_v2(argv[2], argv[4]);
    if (argc == 5 && strcmp(argv[1], "compile") == 0 && strcmp(argv[3], "-o") == 0) {
        size_t n = strlen(argv[4]);
        if (n >= 4 && strcmp(argv[4] + n - 4, ".swb") == 0)
            return legacy ? shaawi_compile_swb(argv[2], argv[4]) : compile_swb_v2(argv[2], argv[4]);
        if (n >= 2 && strcmp(argv[4] + n - 2, ".c") == 0)
            return legacy ? compile_file(argv[2], argv[4]) : compile_c_v2(argv[2], argv[4]);
        return compile_native(argv[2], argv[4], legacy);
    }
    fprintf(stderr, "Shaawi compiler\nUsage:\n  %s <program.shw|program.shaawi> [--max-steps <N>]\n  %s compile [--legacy] <input.shw> -o <program|output.c|program.swb>\n  %s build [--legacy] <input.shw> -o <program.swb>\n  %s run <program.swb|program.shw> [--max-steps <N>]\n  %s [repl]\n", argv[0], argv[0], argv[0], argv[0], argv[0]);
    return 2;
}
