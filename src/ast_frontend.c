#include "ast_frontend.h"
#include "keywords.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SW_AST_TOK_CAP 512u
#define SW_AST_EXPR_DEPTH_LIMIT 256u
#define SW_AST_BLOCK_DEPTH_LIMIT 128u
#define SW_AST_MAX_SYMBOLS 4096u
#define SW_AST_MAX_FUNCS 1024u

typedef enum {
    K_EOF,
    K_NL,
    K_ID,
    K_NUM,
    K_STR,
    K_LP,
    K_RP,
    K_LB,
    K_RB,
    K_LBR,
    K_RBR,
    K_COMMA,
    K_DOT,
    K_COLON,
    K_EQ,
    K_PLUS,
    K_MINUS,
    K_STAR,
    K_SLASH,
    K_PCT,
    K_EQEQ,
    K_NE,
    K_LT,
    K_GT,
    K_LE,
    K_GE,
    K_AND,
    K_OR,
    K_BAND,
    K_BOR,
    K_BXOR,
    K_SHL,
    K_SHR,
    K_BNOT,
    K_NOT,
    K_BAD
} Kind;

typedef struct {
    Kind k;
    char s[SW_AST_TOK_CAP];
    int is_float;
    int64_t int_value;
    double n;
    int line;
    int col;
} Tok;

typedef struct {
    const unsigned char *src;
    size_t pos;
    size_t len;
    int line;
    int col;
    unsigned expr_depth;
    unsigned block_depth;
    Tok t;
    SwAstError *err;
    unsigned catch_err_depth; /* داخل امسك خطأ */
} Parser;

static char *dupstr(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void set_error(SwAstError *err, int line, int col, const char *msg) {
    if (err && !err->message[0]) {
        err->line = line;
        err->column = col;
        (void)snprintf(err->message, sizeof(err->message), "%s", msg);
    }
}

static void p_error(Parser *p, int line, int col, const char *msg) {
    set_error(p->err, line, col, msg);
}

static int peek_byte(const Parser *p, size_t offset) {
    if (p->pos + offset >= p->len) return 0;
    return p->src[p->pos + offset];
}

/* RFC 3629 UTF-8 validator. Returns 1..4 bytes or 0 if invalid. */
static size_t utf8_valid_len(const unsigned char *s, size_t avail) {
    if (avail == 0) return 0;
    unsigned char b0 = s[0];
    if (b0 < 0x80) return 1;

    if ((b0 & 0xE0) == 0xC0) {
        if (avail < 2) return 0;
        unsigned char b1 = s[1];
        if ((b1 & 0xC0) != 0x80) return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
        return (cp >= 0x80) ? 2u : 0u;
    }

    if ((b0 & 0xF0) == 0xE0) {
        if (avail < 3) return 0;
        unsigned char b1 = s[1], b2 = s[2];
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) |
                      ((uint32_t)(b1 & 0x3F) << 6) |
                      (uint32_t)(b2 & 0x3F);
        if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
        return 3u;
    }

    if ((b0 & 0xF8) == 0xF0) {
        if (avail < 4) return 0;
        unsigned char b1 = s[1], b2 = s[2], b3 = s[3];
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) |
                      ((uint32_t)(b1 & 0x3F) << 12) |
                      ((uint32_t)(b2 & 0x3F) << 6) |
                      (uint32_t)(b3 & 0x3F);
        if (cp < 0x10000 || cp > 0x10FFFF) return 0;
        return 4u;
    }

    return 0;
}

static size_t take_char(Parser *p) {
    if (p->pos >= p->len) return 0;
    size_t n = utf8_valid_len(p->src + p->pos, p->len - p->pos);
    if (n == 0) {
        p_error(p, p->line, p->col, "Invalid UTF-8 byte sequence");
        p->pos++;
        p->col++;
        return 0;
    }
    unsigned char first = p->src[p->pos];
    p->pos += n;
    if (first == '\n') {
        p->line++;
        p->col = 1;
    } else {
        p->col++;
    }
    return n;
}

static int read_digit(const Parser *p, int *val, size_t *bytes) {
    int a = peek_byte(p, 0);
    int b = peek_byte(p, 1);
    if (a >= '0' && a <= '9') {
        *val = a - '0';
        *bytes = 1;
        return 1;
    }
    /* Arabic-Indic U+0660..U+0669 */
    if (a == 0xD9 && b >= 0xA0 && b <= 0xA9) {
        *val = b - 0xA0;
        *bytes = 2;
        return 1;
    }
    /* Persian U+06F0..U+06F9 (rejected) */
    if (a == 0xDB && b >= 0xB0 && b <= 0xB9) {
        *val = b - 0xB0;
        *bytes = 2;
        return 2;
    }
    return 0;
}

static Tok lex_token(Parser *p) {
    Tok t;
    memset(&t, 0, sizeof(t));

    while (peek_byte(p, 0) == ' ' || peek_byte(p, 0) == '\t' || peek_byte(p, 0) == '\r') {
        (void)take_char(p);
    }

    t.line = p->line;
    t.col = p->col;

    if (p->err && p->err->message[0]) {
        t.k = K_BAD;
        return t;
    }
    if (p->pos >= p->len) {
        t.k = K_EOF;
        return t;
    }

    int c = peek_byte(p, 0);
    if (c == '\n') {
        (void)take_char(p);
        t.k = K_NL;
        return t;
    }
    if (c == '#') {
        while (p->pos < p->len && peek_byte(p, 0) != '\n') {
            if (take_char(p) == 0) { t.k = K_BAD; return t; }
        }
        return lex_token(p);
    }
    if (c == '/' && peek_byte(p, 1) == '/') {
        while (p->pos < p->len && peek_byte(p, 0) != '\n') {
            if (take_char(p) == 0) { t.k = K_BAD; return t; }
        }
        return lex_token(p);
    }

    /* String literal */
    if (c == '"' || c == '\'') {
        int quote = c;
        (void)take_char(p);
        size_t n = 0;
        while (p->pos < p->len && peek_byte(p, 0) != quote && peek_byte(p, 0) != '\n') {
            if (peek_byte(p, 0) == '\\') {
                (void)take_char(p);
                if (p->pos >= p->len) break;
                int esc = peek_byte(p, 0);
                size_t start = p->pos;
                size_t m = take_char(p);
                if (m == 0) { t.k = K_BAD; return t; }
                if (m == 1) {
                    char ch = (char)esc;
                    if (esc == 'n') ch = '\n';
                    else if (esc == 't') ch = '\t';
                    else if (esc == 'r') ch = '\r';
                    if (n + 1 >= sizeof(t.s)) {
                        p_error(p, t.line, t.col, "String literal exceeds maximum length");
                        t.k = K_BAD;
                        return t;
                    }
                    t.s[n++] = ch;
                } else {
                    if (n + m >= sizeof(t.s)) {
                        p_error(p, t.line, t.col, "String literal exceeds maximum length");
                        t.k = K_BAD;
                        return t;
                    }
                    memcpy(t.s + n, p->src + start, m);
                    n += m;
                }
                continue;
            }
            size_t start = p->pos;
            size_t m = take_char(p);
            if (m == 0) { t.k = K_BAD; return t; }
            if (n + m >= sizeof(t.s)) {
                p_error(p, t.line, t.col, "String literal exceeds maximum length");
                t.k = K_BAD;
                return t;
            }
            memcpy(t.s + n, p->src + start, m);
            n += m;
        }
        if (p->pos >= p->len || peek_byte(p, 0) != quote) {
            p_error(p, t.line, t.col, "Unclosed string literal");
            t.k = K_BAD;
            return t;
        }
        (void)take_char(p);
        t.s[n] = '\0';
        t.k = K_STR;
        return t;
    }

    /* Numeric literal */
    int dv = 0;
    size_t db = 0;
    int dk = read_digit(p, &dv, &db);
    if (dk == 2) {
        p_error(p, t.line, t.col, "Persian digits are not supported");
        t.k = K_BAD;
        return t;
    }
    if (dk == 1) {
        char buf[SW_AST_TOK_CAP];
        size_t n = 0;
        int has_dot = 0;
        while (1) {
            int v = 0;
            size_t z = 0;
            int k = read_digit(p, &v, &z);
            if (k == 2) {
                p_error(p, p->line, p->col, "Persian digits are not supported");
                t.k = K_BAD;
                return t;
            }
            if (k == 1) {
                if (take_char(p) == 0) { t.k = K_BAD; return t; }
                if (n + 1 >= sizeof(buf)) {
                    p_error(p, t.line, t.col, "Number literal exceeds maximum length");
                    t.k = K_BAD;
                    return t;
                }
                buf[n++] = (char)('0' + v);
            } else if (!has_dot && peek_byte(p, 0) == '.') {
                has_dot = 1;
                (void)take_char(p);
                if (n + 1 >= sizeof(buf)) {
                    p_error(p, t.line, t.col, "Number literal exceeds maximum length");
                    t.k = K_BAD;
                    return t;
                }
                buf[n++] = '.';
            } else {
                break;
            }
        }
        buf[n] = '\0';
        memcpy(t.s, buf, n + 1);
        t.is_float = has_dot;
        errno = 0;
        if (!has_dot) {
            char *endp = NULL;
            long long iv = strtoll(buf, &endp, 10);
            if (errno == ERANGE || !endp || *endp != '\0') {
                if (strcmp(buf, "9223372036854775808") == 0) {
                    t.int_value = 0;
                    t.n = -9223372036854775808.0;
                } else {
                    p_error(p, t.line, t.col, "Integer literal out of 64-bit range");
                    t.k = K_BAD;
                    return t;
                }
            }
            t.int_value = (int64_t)iv;
            t.n = (double)iv;
        } else {
            char *endp = NULL;
            double fv = strtod(buf, &endp);
            if (errno == ERANGE || !endp || *endp != '\0') {
                p_error(p, t.line, t.col, "Floating-point literal out of range");
                t.k = K_BAD;
                return t;
            }
            t.n = fv;
        }
        t.k = K_NUM;
        return t;
    }

    /* Identifier */
    if (isalpha(c) || c == '_' || c >= 0x80) {
        size_t n = 0;
        while (p->pos < p->len) {
            int cur = peek_byte(p, 0);
            if (!(isalnum(cur) || cur == '_' || cur >= 0x80)) break;
            int v = 0;
            size_t z = 0;
            if (read_digit(p, &v, &z) == 2) {
                p_error(p, p->line, p->col, "Persian digits are not supported");
                t.k = K_BAD;
                return t;
            }
            size_t start = p->pos;
            size_t m = take_char(p);
            if (m == 0) { t.k = K_BAD; return t; }
            if (n + m >= sizeof(t.s)) {
                p_error(p, t.line, t.col, "Identifier exceeds maximum length");
                t.k = K_BAD;
                return t;
            }
            memcpy(t.s + n, p->src + start, m);
            n += m;
        }
        t.s[n] = '\0';
        sw_fold_keyword(t.s);
        t.k = K_ID;
        return t;
    }

    /* Punctuation & operators */
    (void)take_char(p);
    switch (c) {
        case '(': t.k = K_LP; break;
        case ')': t.k = K_RP; break;
        case '{': t.k = K_LB; break;
        case '}': t.k = K_RB; break;
        case '[': t.k = K_LBR; break;
        case ']': t.k = K_RBR; break;
        case ',': t.k = K_COMMA; break;
        case '.': t.k = K_DOT; break;
        case ':': t.k = K_COLON; break;
        case '+': t.k = K_PLUS; break;
        case '-': t.k = K_MINUS; break;
        case '*': t.k = K_STAR; break;
        case '/': t.k = K_SLASH; break;
        case '%': t.k = K_PCT; break;
        case '=':
            if (peek_byte(p, 0) == '=') { (void)take_char(p); t.k = K_EQEQ; }
            else t.k = K_EQ;
            break;
        case '!':
            if (peek_byte(p, 0) == '=') { (void)take_char(p); t.k = K_NE; }
            else t.k = K_NOT;
            break;
        case '<':
            if (peek_byte(p, 0) == '=') { (void)take_char(p); t.k = K_LE; }
            else if (peek_byte(p, 0) == '<') { (void)take_char(p); t.k = K_SHL; }
            else t.k = K_LT;
            break;
        case '>':
            if (peek_byte(p, 0) == '=') { (void)take_char(p); t.k = K_GE; }
            else if (peek_byte(p, 0) == '>') { (void)take_char(p); t.k = K_SHR; }
            else t.k = K_GT;
            break;
        case '&':
            if (peek_byte(p, 0) == '&') { (void)take_char(p); t.k = K_AND; }
            else t.k = K_BAND;
            break;
        case '|':
            if (peek_byte(p, 0) == '|') { (void)take_char(p); t.k = K_OR; }
            else t.k = K_BOR;
            break;
        case '^': t.k = K_BXOR; break;
        case '~': t.k = K_BNOT; break;
        default:
            p_error(p, t.line, t.col, "Unknown character");
            t.k = K_BAD;
            break;
    }
    return t;
}

static void next_tok(Parser *p) {
    p->t = lex_token(p);
}

static void skip_newlines(Parser *p) {
    while (p->t.k == K_NL) next_tok(p);
}

static int is_id(const Parser *p, const char *s) {
    return p->t.k == K_ID && strcmp(p->t.s, s) == 0;
}

static int is_word2(const Parser *p, const char *a, const char *b) {
    return is_id(p, a) || is_id(p, b);
}

static int is_word3(const Parser *p, const char *a, const char *b, const char *c) {
    return is_id(p, a) || is_id(p, b) || is_id(p, c);
}

static int is_else_kw(const Parser *p) {
    return is_word3(p, "else", "وإلا", "والا");
}

static int is_end_kw(const Parser *p) {
    return is_word2(p, "end", "نهاية");
}

static int is_and_kw(const Parser *p) {
    return p->t.k == K_AND || is_word2(p, "and", "و");
}

static int is_or_kw(const Parser *p) {
    return p->t.k == K_OR || is_word3(p, "or", "أو", "او");
}

static int eat(Parser *p, Kind k) {
    if (p->t.k != k) return 0;
    next_tok(p);
    return 1;
}

static int expect(Parser *p, Kind k, const char *msg) {
    if (eat(p, k)) return 1;
    p_error(p, p->t.line, p->t.col, msg);
    return 0;
}

static SwAstExpr *expr_new(SwAstExprKind k, Tok t) {
    SwAstExpr *x = (SwAstExpr *)calloc(1, sizeof(*x));
    if (x) {
        x->kind = k;
        x->line = t.line;
        x->column = t.col;
    }
    return x;
}

static void expr_free(SwAstExpr *x) {
    if (!x) return;
    expr_free(x->left);
    expr_free(x->right);
    for (size_t i = 0; i < x->item_count; i++) {
        expr_free(x->items[i]);
        if (x->values) expr_free(x->values[i]);
    }
    free(x->items);
    free(x->values);
    free(x->text);
    free(x);
}

static void stmt_free(SwAstStmt *s) {
    if (!s) return;
    free(s->name);
    expr_free(s->target);
    expr_free(s->expr);
    expr_free(s->range_end);
    for (size_t i = 0; i < s->param_count; i++) free(s->params[i]);
    free(s->params);
    for (size_t i = 0; i < s->then_count; i++) stmt_free(s->then_items[i]);
    for (size_t i = 0; i < s->else_count; i++) stmt_free(s->else_items[i]);
    free(s->then_items);
    free(s->else_items);
    free(s);
}

static int append_expr(SwAstExpr ***arr, size_t *count, SwAstExpr *e) {
    SwAstExpr **grown = (SwAstExpr **)realloc(*arr, (*count + 1) * sizeof(**arr));
    if (!grown) return 0;
    *arr = grown;
    grown[(*count)++] = e;
    return 1;
}

static int append_str(char ***arr, size_t *count, char *s) {
    char **grown = (char **)realloc(*arr, (*count + 1) * sizeof(**arr));
    if (!grown) return 0;
    *arr = grown;
    grown[(*count)++] = s;
    return 1;
}

static int append_stmt(SwAstStmt ***arr, size_t *count, SwAstStmt *stmt) {
    SwAstStmt **grown = (SwAstStmt **)realloc(*arr, (*count + 1) * sizeof(**arr));
    if (!grown) return 0;
    *arr = grown;
    grown[(*count)++] = stmt;
    return 1;
}

static int cur_op(const Parser *p) {
    if (is_or_kw(p)) return SW_AST_OP_OR;
    if (is_and_kw(p)) return SW_AST_OP_AND;
    switch (p->t.k) {
        case K_EQEQ: return SW_AST_OP_EQUAL;
        case K_NE: return SW_AST_OP_NOT_EQUAL;
        case K_LT: return SW_AST_OP_LESS;
        case K_GT: return SW_AST_OP_GREATER;
        case K_LE: return SW_AST_OP_LESS_EQUAL;
        case K_GE: return SW_AST_OP_GREATER_EQUAL;
        case K_PLUS: return SW_AST_OP_ADD;
        case K_MINUS: return SW_AST_OP_SUBTRACT;
        case K_STAR: return SW_AST_OP_MULTIPLY;
        case K_SLASH: return SW_AST_OP_DIVIDE;
        case K_PCT: return SW_AST_OP_REMAINDER;
        case K_BAND: return SW_AST_OP_BAND;
        case K_BOR: return SW_AST_OP_BOR;
        case K_BXOR: return SW_AST_OP_BXOR;
        case K_SHL: return SW_AST_OP_SHL;
        case K_SHR: return SW_AST_OP_SHR;
        default: return SW_AST_OP_NONE;
    }
}

static int op_prec(int op) {
    switch (op) {
        case SW_AST_OP_OR: return 1;
        case SW_AST_OP_AND: return 2;
        case SW_AST_OP_BOR: return 3;
        case SW_AST_OP_BXOR: return 4;
        case SW_AST_OP_BAND: return 5;
        case SW_AST_OP_EQUAL:
        case SW_AST_OP_NOT_EQUAL:
        case SW_AST_OP_LESS:
        case SW_AST_OP_GREATER:
        case SW_AST_OP_LESS_EQUAL:
        case SW_AST_OP_GREATER_EQUAL: return 6;
        case SW_AST_OP_SHL:
        case SW_AST_OP_SHR: return 7;
        case SW_AST_OP_ADD:
        case SW_AST_OP_SUBTRACT: return 8;
        case SW_AST_OP_MULTIPLY:
        case SW_AST_OP_DIVIDE:
        case SW_AST_OP_REMAINDER: return 9;
        default: return 0;
    }
}

static int is_unary_builtin(const char *s) {
    return strcmp(s, "طول") == 0 || strcmp(s, "len") == 0 ||
           strcmp(s, "احذف") == 0 || strcmp(s, "pop") == 0 ||
           strcmp(s, "نوع") == 0 || strcmp(s, "type") == 0 ||
           strcmp(s, "اقرأ_ملف") == 0 || strcmp(s, "اقرا_ملف") == 0 || strcmp(s, "read_file") == 0 ||
           strcmp(s, "عشوائي") == 0 || strcmp(s, "random") == 0 ||
           strcmp(s, "نص") == 0 || strcmp(s, "str") == 0 ||
           strcmp(s, "رقم") == 0 || strcmp(s, "num") == 0 ||
           strcmp(s, "فك_json") == 0 || strcmp(s, "json_decode") == 0 ||
           strcmp(s, "نص_json") == 0 || strcmp(s, "json_encode") == 0 ||
           strcmp(s, "قص") == 0 || strcmp(s, "trim") == 0 ||
           strcmp(s, "طول_بايت") == 0 || strcmp(s, "byte_len") == 0 ||
           strcmp(s, "جذر") == 0 || strcmp(s, "sqrt") == 0 ||
           strcmp(s, "مطلق") == 0 || strcmp(s, "abs") == 0 ||
           strcmp(s, "تقريب") == 0 || strcmp(s, "round") == 0 ||
           strcmp(s, "موجود") == 0 || strcmp(s, "exists") == 0 ||
           strcmp(s, "حذف_ملف") == 0 || strcmp(s, "remove_file") == 0 ||
           strcmp(s, "انشئ_مجلد") == 0 || strcmp(s, "mkdir") == 0 ||
           strcmp(s, "قائمة_مجلد") == 0 || strcmp(s, "list_dir") == 0 ||
           strcmp(s, "بيئة") == 0 || strcmp(s, "env") == 0 ||
           strcmp(s, "نفذ") == 0 || strcmp(s, "exec") == 0 ||
           strcmp(s, "اغلاق_tcp") == 0 || strcmp(s, "tcp_close") == 0 ||
           strcmp(s, "استماع_tcp") == 0 || strcmp(s, "tcp_listen") == 0 ||
           strcmp(s, "قبول_tcp") == 0 || strcmp(s, "tcp_accept") == 0 ||
           strcmp(s, "انتظر") == 0 || strcmp(s, "sleep_ms") == 0 ||
           strcmp(s, "تحميل_مكتبة") == 0 || strcmp(s, "dl_open") == 0 ||
           strcmp(s, "اغلاق_مكتبة") == 0 || strcmp(s, "dl_close") == 0;
}

static int is_push_builtin(const char *s) {
    return strcmp(s, "أضف") == 0 || strcmp(s, "اضف") == 0 || strcmp(s, "push") == 0 ||
           strcmp(s, "اكتب_ملف") == 0 || strcmp(s, "write_file") == 0 ||
           strcmp(s, "تقسيم") == 0 || strcmp(s, "split") == 0 ||
           strcmp(s, "يحتوي") == 0 || strcmp(s, "contains") == 0 ||
           strcmp(s, "دمج") == 0 || strcmp(s, "join") == 0 ||
           strcmp(s, "قوة") == 0 || strcmp(s, "pow") == 0 ||
           strcmp(s, "اتصال_tcp") == 0 || strcmp(s, "tcp_connect") == 0 ||
           strcmp(s, "ارسال_tcp") == 0 || strcmp(s, "tcp_send") == 0 ||
           strcmp(s, "استقبال_tcp") == 0 || strcmp(s, "tcp_recv") == 0 ||
           strcmp(s, "مؤقت_tcp") == 0 || strcmp(s, "tcp_set_timeout") == 0;
}

static int is_ternary_builtin(const char *s) {
    return strcmp(s, "استبدال") == 0 || strcmp(s, "replace") == 0 ||
           strcmp(s, "نداء_c_رقم") == 0 || strcmp(s, "ffi_call_num") == 0 ||
           strcmp(s, "نداء_c_صحيح") == 0 || strcmp(s, "ffi_call_int") == 0 ||
           strcmp(s, "نداء_c_نص") == 0 || strcmp(s, "ffi_call_str") == 0;
}

static SwAstExpr *parse_expr(Parser *p, int min_prec);

static SwAstExpr *parse_postfix(Parser *p, SwAstExpr *base) {
    while (base && (p->t.k == K_LBR || p->t.k == K_DOT)) {
        Tok t = p->t;
        next_tok(p);
        SwAstExpr *idx = NULL;
        if (t.k == K_LBR) {
            idx = parse_expr(p, 1);
            if (!idx || !expect(p, K_RBR, "Expected ']' after index")) {
                expr_free(idx);
                expr_free(base);
                return NULL;
            }
        } else {
            if (p->t.k != K_ID) {
                p_error(p, p->t.line, p->t.col, "Expected field name after '.'");
                expr_free(base);
                return NULL;
            }
            Tok mt = p->t;
            char *mname = dupstr(mt.s);
            if (!mname) { expr_free(base); return NULL; }
            next_tok(p);
            if (eat(p, K_LP)) {
                SwAstExpr *call = expr_new(SW_AST_CALL, mt);
                if (!call) { free(mname); expr_free(base); return NULL; }
                call->text = mname;
                if (!append_expr(&call->items, &call->item_count, base)) {
                    expr_free(base); expr_free(call); return NULL;
                }
                if (p->t.k != K_RP) {
                    do {
                        SwAstExpr *arg = parse_expr(p, 1);
                        if (!arg || !append_expr(&call->items, &call->item_count, arg)) {
                            expr_free(arg); expr_free(call); return NULL;
                        }
                    } while (eat(p, K_COMMA));
                }
                if (!expect(p, K_RP, "Expected ')' after method call arguments")) {
                    expr_free(call); return NULL;
                }
                base = call;
                continue;
            }
            idx = expr_new(SW_AST_STRING, mt);
            if (!idx) { free(mname); expr_free(base); return NULL; }
            idx->text = mname;
        }
        SwAstExpr *node = expr_new(SW_AST_INDEX, t);
        if (!node) {
            expr_free(idx);
            expr_free(base);
            return NULL;
        }
        node->left = base;
        node->right = idx;
        base = node;
    }
    return base;
}

static SwAstExpr *parse_primary(Parser *p) {
    Tok t = p->t;
    SwAstExpr *x = NULL;

    if (eat(p, K_NUM)) {
        /* 2^63 is valid only directly after unary minus (handled below). */
        if (!t.is_float && strcmp(t.s, "9223372036854775808") == 0) {
            p_error(p, t.line, t.col, "Integer literal out of 64-bit range");
            return NULL;
        }
        x = expr_new(SW_AST_NUMBER, t);
        if (x) {
            x->is_float = t.is_float;
            x->int_value = t.int_value;
            x->number = t.n;
            x->text = dupstr(t.s);
        }
        return x;
    }
    if (eat(p, K_STR)) {
        x = expr_new(SW_AST_STRING, t);
        if (x) x->text = dupstr(t.s);
        return parse_postfix(p, x);
    }
    if (t.k == K_LP) {
        next_tok(p);
        x = parse_expr(p, 1);
        if (!x || !expect(p, K_RP, "Expected closing parenthesis")) {
            expr_free(x);
            return NULL;
        }
        return parse_postfix(p, x);
    }
    if (t.k == K_LBR) {
        next_tok(p);
        x = expr_new(SW_AST_LIST, t);
        if (!x) return NULL;
        skip_newlines(p);
        if (p->t.k != K_RBR) {
            do {
                skip_newlines(p);
                if (p->t.k == K_RBR) break;
                SwAstExpr *item = parse_expr(p, 1);
                if (!item || !append_expr(&x->items, &x->item_count, item)) {
                    expr_free(item);
                    expr_free(x);
                    return NULL;
                }
                skip_newlines(p);
            } while (eat(p, K_COMMA));
        }
        skip_newlines(p);
        if (!expect(p, K_RBR, "Expected ']' after list items")) {
            expr_free(x);
            return NULL;
        }
        return parse_postfix(p, x);
    }
    if (t.k == K_LB) {
        next_tok(p);
        x = expr_new(SW_AST_DICT, t);
        if (!x) return NULL;
        skip_newlines(p);
        if (p->t.k != K_RB) {
            do {
                skip_newlines(p);
                if (p->t.k == K_RB) break;
                SwAstExpr *key = parse_expr(p, 1);
                if (!key) { expr_free(x); return NULL; }
                skip_newlines(p);
                if (!expect(p, K_COLON, "Expected ':' in dictionary entry")) {
                    expr_free(key);
                    expr_free(x);
                    return NULL;
                }
                skip_newlines(p);
                SwAstExpr *val = parse_expr(p, 1);
                if (!val) {
                    expr_free(key);
                    expr_free(x);
                    return NULL;
                }
                SwAstExpr **new_keys = (SwAstExpr **)realloc(x->items, (x->item_count + 1) * sizeof(*new_keys));
                SwAstExpr **new_vals = (SwAstExpr **)realloc(x->values, (x->item_count + 1) * sizeof(*new_vals));
                if (!new_keys || !new_vals) {
                    if (new_keys) x->items = new_keys;
                    if (new_vals) x->values = new_vals;
                    expr_free(key);
                    expr_free(val);
                    expr_free(x);
                    return NULL;
                }
                x->items = new_keys;
                x->values = new_vals;
                x->items[x->item_count] = key;
                x->values[x->item_count] = val;
                x->item_count++;
                skip_newlines(p);
            } while (eat(p, K_COMMA));
        }
        skip_newlines(p);
        if (!expect(p, K_RB, "Expected '}' after dictionary entries")) {
            expr_free(x);
            return NULL;
        }
        return parse_postfix(p, x);
    }
    if (t.k == K_MINUS || t.k == K_NOT || t.k == K_BNOT || is_word2(p, "not", "ليس")) {
        next_tok(p);
        if (t.k == K_MINUS && p->t.k == K_NUM && !p->t.is_float &&
            strcmp(p->t.s, "9223372036854775808") == 0) {
            Tok nt = p->t;
            next_tok(p);
            x = expr_new(SW_AST_NUMBER, t);
            if (x) {
                x->is_float = 0;
                x->int_value = INT64_MIN;
                x->number = (double)INT64_MIN;
                x->text = dupstr("-9223372036854775808");
            }
            (void)nt;
            return x;
        }
        x = expr_new(SW_AST_UNARY, t);
        if (!x) return NULL;
        x->op = (t.k == K_MINUS) ? SW_AST_OP_NEGATE : (t.k == K_BNOT ? SW_AST_OP_BNOT : SW_AST_OP_NOT);
        x->right = parse_expr(p, 10);
        if (!x->right) {
            expr_free(x);
            return NULL;
        }
        return x;
    }
    if (t.k == K_ID) {
        next_tok(p);
        if (!strcmp(t.s, "true") || !strcmp(t.s, "صح") ||
            !strcmp(t.s, "false") ||
            (!p->catch_err_depth && (!strcmp(t.s, "خطأ") || !strcmp(t.s, "خطا")))) {
            x = expr_new(SW_AST_BOOL, t);
            if (x) x->boolean = (!strcmp(t.s, "true") || !strcmp(t.s, "صح"));
            return x;
        }
        if (!strcmp(t.s, "null") || !strcmp(t.s, "فارغ")) {
            return expr_new(SW_AST_NULL, t);
        }
        if (!strcmp(t.s, "input") || !strcmp(t.s, "اقرا") || !strcmp(t.s, "اقرأ")) {
            if (eat(p, K_LP)) {
                if (!expect(p, K_RP, "Expected ')' after input()")) return NULL;
            }
            return expr_new(SW_AST_INPUT, t);
        }
        if (!strcmp(t.s, "time") || !strcmp(t.s, "وقت")) {
            if (eat(p, K_LP)) {
                if (!expect(p, K_RP, "Expected ')' after time()")) return NULL;
            }
            return expr_new(SW_AST_TIME, t);
        }
        if (!strcmp(t.s, "time_ms") || !strcmp(t.s, "وقت_مللي")) {
            if (eat(p, K_LP)) {
                if (!expect(p, K_RP, "Expected ')' after time_ms()")) return NULL;
            }
            x = expr_new(SW_AST_CALL, t);
            if (x) x->text = dupstr("time_ms");
            return x;
        }
        /* Standard call with parentheses: fn(a, b) */
        if (eat(p, K_LP)) {
            x = expr_new(SW_AST_CALL, t);
            if (!x) return NULL;
            x->text = dupstr(t.s);
            if (p->t.k != K_RP) {
                do {
                    SwAstExpr *arg = parse_expr(p, 1);
                    if (!arg || !append_expr(&x->items, &x->item_count, arg)) {
                        expr_free(arg);
                        expr_free(x);
                        return NULL;
                    }
                } while (eat(p, K_COMMA));
            }
            if (!expect(p, K_RP, "Expected ')' after call arguments")) {
                expr_free(x);
                return NULL;
            }
            return parse_postfix(p, x);
        }
        /* Paren-free unary builtins: طول x / احذف x / نوع x / رقم "42" / نص 123.
         * For رقم/num and نص/str, keep them usable as variable names when not followed by a value. */
        if (is_unary_builtin(t.s) &&
            !((strcmp(t.s, "رقم") == 0 || strcmp(t.s, "num") == 0 ||
               strcmp(t.s, "نص") == 0 || strcmp(t.s, "str") == 0) &&
              !(p->t.k == K_NUM || p->t.k == K_STR || p->t.k == K_LBR || p->t.k == K_LB ||
                (p->t.k == K_ID && strcmp(p->t.s, "و") != 0 && strcmp(p->t.s, "او") != 0 &&
                 strcmp(p->t.s, "من") != 0 && strcmp(p->t.s, "الى") != 0 &&
                 strcmp(p->t.s, "في") != 0 && strcmp(p->t.s, "نهاية") != 0 &&
                 strcmp(p->t.s, "والا") != 0)))) {
            if (p->expr_depth >= SW_AST_EXPR_DEPTH_LIMIT) {
                p_error(p, p->t.line, p->t.col, "Expression nesting exceeds AST depth limit");
                return NULL;
            }
            p->expr_depth++;
            SwAstExpr *arg = parse_primary(p);
            p->expr_depth--;
            if (!arg) return NULL;
            x = expr_new(SW_AST_CALL, t);
            if (!x) { expr_free(arg); return NULL; }
            x->text = dupstr(t.s);
            if (!append_expr(&x->items, &x->item_count, arg)) {
                expr_free(arg);
                expr_free(x);
                return NULL;
            }
            return x;
        }
        /* Paren-free ternary builtin: استبدال نص, قديم, جديد */
        if (is_ternary_builtin(t.s)) {
            SwAstExpr *a1 = parse_expr(p, 1);
            if (!a1 || !expect(p, K_COMMA, "Expected ',' after first argument in replace / استبدال")) { expr_free(a1); return NULL; }
            SwAstExpr *a2 = parse_expr(p, 1);
            if (!a2 || !expect(p, K_COMMA, "Expected ',' after second argument in replace / استبدال")) { expr_free(a1); expr_free(a2); return NULL; }
            SwAstExpr *a3 = parse_expr(p, 1);
            if (!a3) { expr_free(a1); expr_free(a2); return NULL; }
            x = expr_new(SW_AST_CALL, t);
            if (!x) { expr_free(a1); expr_free(a2); expr_free(a3); return NULL; }
            x->text = dupstr(t.s);
            if (!append_expr(&x->items, &x->item_count, a1) ||
                !append_expr(&x->items, &x->item_count, a2) ||
                !append_expr(&x->items, &x->item_count, a3)) {
                expr_free(a1); expr_free(a2); expr_free(a3); expr_free(x); return NULL;
            }
            return x;
        }
        /* Paren-free binary builtins: أضف / اكتب_ملف / تقسيم / يحتوي */
        if (is_push_builtin(t.s)) {
            SwAstExpr *a1 = parse_expr(p, 1);
            if (!a1 || !expect(p, K_COMMA, "Expected ',' between list and value in أضف / push")) {
                expr_free(a1);
                return NULL;
            }
            SwAstExpr *a2 = parse_expr(p, 1);
            if (!a2) { expr_free(a1); return NULL; }
            x = expr_new(SW_AST_CALL, t);
            if (!x) { expr_free(a1); expr_free(a2); return NULL; }
            x->text = dupstr(t.s);
            if (!append_expr(&x->items, &x->item_count, a1) ||
                !append_expr(&x->items, &x->item_count, a2)) {
                expr_free(a1);
                expr_free(a2);
                expr_free(x);
                return NULL;
            }
            return x;
        }
        x = expr_new(SW_AST_NAME, t);
        if (x) x->text = dupstr(t.s);
        return parse_postfix(p, x);
    }

    p_error(p, t.line, t.col, "Expected expression");
    return NULL;
}

static SwAstExpr *parse_expr(Parser *p, int min_prec) {
    if (p->expr_depth >= SW_AST_EXPR_DEPTH_LIMIT) {
        p_error(p, p->t.line, p->t.col, "Expression nesting exceeds AST depth limit");
        return NULL;
    }
    p->expr_depth++;

    SwAstExpr *left = parse_primary(p);
    while (left && !p->err->message[0]) {
        int op = cur_op(p);
        int pr = op_prec(op);
        if (!pr || pr < min_prec) break;
        Tok t = p->t;
        next_tok(p);
        SwAstExpr *right = parse_expr(p, pr + 1);
        if (!right) {
            expr_free(left);
            p->expr_depth--;
            return NULL;
        }
        SwAstExpr *bin = expr_new(SW_AST_BINARY, t);
        if (!bin) {
            expr_free(left);
            expr_free(right);
            p->expr_depth--;
            return NULL;
        }
        bin->op = op;
        bin->left = left;
        bin->right = right;
        left = bin;
    }

    p->expr_depth--;
    return left;
}

static SwAstStmt *parse_statement(Parser *p);

static int is_catch_kw(const Parser *p) {
    return is_word2(p, "catch", "امسك");
}

static int parse_stmt_list_until(Parser *p, SwAstStmt ***arr, size_t *count, int mode) {
    /* mode: 0 = EOF, 1 = '}', 2 = نهاية/end, 3 = else/وإلا/والا or نهاية/end, 4 = catch/امسك */
    while (p->t.k != K_EOF && !p->err->message[0]) {
        if (mode == 1 && p->t.k == K_RB) break;
        if (mode == 2 && is_end_kw(p)) break;
        if (mode == 3 && (is_else_kw(p) || is_end_kw(p))) break;
        if (mode == 4 && (is_catch_kw(p) || is_end_kw(p))) break;
        if (p->t.k == K_NL) {
            next_tok(p);
            continue;
        }
        SwAstStmt *s = parse_statement(p);
        if (!s || !append_stmt(arr, count, s)) {
            if (s) stmt_free(s);
            if (!p->err->message[0]) {
                p_error(p, p->t.line, p->t.col, "Out of memory building AST");
            }
            return 0;
        }
        int at_term = (p->t.k == K_NL || p->t.k == K_EOF ||
                       (mode == 1 && p->t.k == K_RB) ||
                       (mode >= 2 && is_end_kw(p)) ||
                       (mode == 3 && is_else_kw(p)) ||
                       (mode == 4 && is_catch_kw(p)));
        if (!at_term) {
            p_error(p, p->t.line, p->t.col, "Expected end of statement");
            return 0;
        }
        skip_newlines(p);
    }
    return !p->err->message[0];
}

static int parse_body(Parser *p, SwAstStmt ***arr, size_t *count) {
    skip_newlines(p);
    if (p->block_depth >= SW_AST_BLOCK_DEPTH_LIMIT) {
        p_error(p, p->t.line, p->t.col, "Block nesting exceeds AST depth limit");
        return 0;
    }
    p->block_depth++;
    int ok = 0;
    if (eat(p, K_LB)) {
        skip_newlines(p);
        ok = parse_stmt_list_until(p, arr, count, 1);
        if (ok) ok = expect(p, K_RB, "Expected closing '}'");
    } else {
        ok = parse_stmt_list_until(p, arr, count, 2);
        if (ok && is_end_kw(p)) {
            next_tok(p);
        } else if (ok) {
            p_error(p, p->t.line, p->t.col, "Expected 'نهاية' or 'end' to close block");
            ok = 0;
        }
    }
    p->block_depth--;
    return ok;
}

static int parse_if_body(Parser *p, SwAstStmt ***arr, size_t *count, int *saw_else) {
    *saw_else = 0;
    skip_newlines(p);
    if (p->block_depth >= SW_AST_BLOCK_DEPTH_LIMIT) {
        p_error(p, p->t.line, p->t.col, "Block nesting exceeds AST depth limit");
        return 0;
    }
    p->block_depth++;
    int ok = 0;
    if (eat(p, K_LB)) {
        skip_newlines(p);
        ok = parse_stmt_list_until(p, arr, count, 1);
        if (ok) ok = expect(p, K_RB, "Expected closing '}'");
        p->block_depth--;
        if (ok) {
            Parser snap = *p;
            skip_newlines(p);
            if (is_else_kw(p)) {
                *saw_else = 1;
                next_tok(p);
            } else {
                *p = snap;
            }
        }
        return ok;
    }
    ok = parse_stmt_list_until(p, arr, count, 3);
    p->block_depth--;
    if (!ok) return 0;
    if (is_else_kw(p)) {
        *saw_else = 1;
        next_tok(p);
        return 1;
    }
    if (is_end_kw(p)) {
        next_tok(p);
        return 1;
    }
    p_error(p, p->t.line, p->t.col, "Expected 'والا' or 'نهاية' to close if block");
    return 0;
}

static SwAstStmt *parse_statement(Parser *p) {
    Tok t = p->t;
    SwAstStmt *s = (SwAstStmt *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->line = t.line;
    s->column = t.col;

    /* let / دع / ثابت / var / متغير */
    if (is_word3(p, "let", "دع", "ثابت") || is_word2(p, "var", "متغير")) {
        s->kind = is_word3(p, "let", "دع", "ثابت") ? SW_AST_LET : SW_AST_VAR;
        next_tok(p);
        if (p->t.k != K_ID) {
            p_error(p, p->t.line, p->t.col, "Expected variable name");
            stmt_free(s);
            return NULL;
        }
        s->name = dupstr(p->t.s);
        next_tok(p);
        if (!expect(p, K_EQ, "Expected '=' after variable name")) {
            stmt_free(s);
            return NULL;
        }
        s->expr = parse_expr(p, 1);
        if (!s->expr) { stmt_free(s); return NULL; }
        return s;
    }

    /* print / اطبع (paren-free by default; parens still accepted) */
    if (is_word2(p, "print", "اطبع")) {
        s->kind = SW_AST_PRINT;
        next_tok(p);
        s->expr = parse_expr(p, 1);
        if (!s->expr) { stmt_free(s); return NULL; }
        return s;
    }

    /* throw / ارمِ / ارمي */
    if (is_word3(p, "throw", "ارمِ", "ارمي") || is_id(p, "ارم")) {
        s->kind = SW_AST_THROW;
        next_tok(p);
        s->expr = parse_expr(p, 1);
        if (!s->expr) { stmt_free(s); return NULL; }
        return s;
    }

    /* try / جرب ... catch / امسك [name] ... نهاية/end (or { }) */
    if (is_word2(p, "try", "جرب")) {
        s->kind = SW_AST_TRY;
        next_tok(p);
        skip_newlines(p);
        if (p->block_depth >= SW_AST_BLOCK_DEPTH_LIMIT) {
            p_error(p, p->t.line, p->t.col, "Block nesting exceeds AST depth limit");
            stmt_free(s); return NULL;
        }
        p->block_depth++;
        int braced = 0;
        if (eat(p, K_LB)) {
            braced = 1;
            skip_newlines(p);
            if (!parse_stmt_list_until(p, &s->then_items, &s->then_count, 1) ||
                !expect(p, K_RB, "Expected '}' to close try/جرب block")) {
                p->block_depth--; stmt_free(s); return NULL;
            }
        } else {
            if (!parse_stmt_list_until(p, &s->then_items, &s->then_count, 4)) {
                p->block_depth--; stmt_free(s); return NULL;
            }
        }
        skip_newlines(p);
        if (!is_catch_kw(p)) {
            p->block_depth--;
            p_error(p, p->t.line, p->t.col, "Expected 'امسك' or 'catch' after try/جرب block");
            stmt_free(s); return NULL;
        }
        next_tok(p);
        if (p->t.k == K_ID && !is_end_kw(p)) {
            s->name = dupstr(p->t.s);
            next_tok(p);
        } else if (eat(p, K_LP)) {
            if (p->t.k == K_ID) {
                s->name = dupstr(p->t.s);
                next_tok(p);
            }
            if (!expect(p, K_RP, "Expected ')' after catch variable")) {
                p->block_depth--; stmt_free(s); return NULL;
            }
        }
        skip_newlines(p);
        int shadows = s->name && (!strcmp(s->name, "خطأ") || !strcmp(s->name, "خطا"));
        if (shadows) p->catch_err_depth++;
        if (braced || p->t.k == K_LB) {
            if (!expect(p, K_LB, "Expected '{' to open catch/امسك block") ||
                !parse_stmt_list_until(p, &s->else_items, &s->else_count, 1) ||
                !expect(p, K_RB, "Expected '}' to close catch/امسك block")) {
                p->block_depth--; stmt_free(s); return NULL;
            }
        } else {
            if (!parse_stmt_list_until(p, &s->else_items, &s->else_count, 2)) {
                p->block_depth--; stmt_free(s); return NULL;
            }
            if (!is_end_kw(p)) {
                p->block_depth--;
                p_error(p, p->t.line, p->t.col, "Expected 'نهاية' or 'end' to close catch/امسك block");
                stmt_free(s); return NULL;
            }
            next_tok(p);
        }
        if (shadows) p->catch_err_depth--;
        p->block_depth--;
        return s;
    }

    /* if / اذا ... [والا/وإلا/else ...] نهاية/end (or { }) */
    if (is_word2(p, "if", "اذا")) {
        s->kind = SW_AST_IF;
        next_tok(p);
        s->expr = parse_expr(p, 1);
        if (!s->expr) { stmt_free(s); return NULL; }
        int saw_else = 0;
        if (!parse_if_body(p, &s->then_items, &s->then_count, &saw_else)) {
            stmt_free(s);
            return NULL;
        }
        if (saw_else) {
            if (is_word2(p, "if", "اذا")) {
                SwAstStmt *elif_stmt = parse_statement(p);
                if (!elif_stmt || !append_stmt(&s->else_items, &s->else_count, elif_stmt)) {
                    stmt_free(elif_stmt);
                    stmt_free(s);
                    return NULL;
                }
            } else if (!parse_body(p, &s->else_items, &s->else_count)) {
                stmt_free(s);
                return NULL;
            }
        }
        return s;
    }

    /* while / بينما */
    if (is_word3(p, "while", "بينما", "طالما")) {
        s->kind = SW_AST_WHILE;
        next_tok(p);
        s->expr = parse_expr(p, 1);
        if (!s->expr || !parse_body(p, &s->then_items, &s->then_count)) {
            stmt_free(s);
            return NULL;
        }
        return s;
    }

    /* for / لكل : either (i في iterable) or (i من start إلى/الى end) */
    if (is_word2(p, "for", "لكل")) {
        next_tok(p);
        if (p->t.k != K_ID) {
            p_error(p, p->t.line, p->t.col, "Expected loop variable name");
            stmt_free(s);
            return NULL;
        }
        s->name = dupstr(p->t.s);
        next_tok(p);
        if (is_word2(p, "in", "في")) {
            s->kind = SW_AST_FOR_IN;
            next_tok(p);
            s->expr = parse_expr(p, 1);
            if (!s->expr || !parse_body(p, &s->then_items, &s->then_count)) {
                stmt_free(s);
                return NULL;
            }
            return s;
        }
        if (is_word2(p, "from", "من")) {
            s->kind = SW_AST_FOR_RANGE;
            next_tok(p);
            s->expr = parse_expr(p, 1);
            if (!s->expr) { stmt_free(s); return NULL; }
            if (!is_word3(p, "to", "إلى", "الى")) {
                p_error(p, p->t.line, p->t.col, "Expected 'إلى' or 'to' in range loop");
                stmt_free(s);
                return NULL;
            }
            next_tok(p);
            s->range_end = parse_expr(p, 1);
            if (!s->range_end || !parse_body(p, &s->then_items, &s->then_count)) {
                stmt_free(s);
                return NULL;
            }
            return s;
        }
        p_error(p, p->t.line, p->t.col, "Expected 'في'/'in' or 'من'/'from' after loop variable");
        stmt_free(s);
        return NULL;
    }

    /* break / توقف / اكسر */
    if (is_word3(p, "break", "توقف", "اكسر")) {
        s->kind = SW_AST_BREAK;
        next_tok(p);
        return s;
    }

    /* continue / تابع / اكمل */
    if (is_word3(p, "continue", "تابع", "اكمل") || is_id(p, "استمر")) {
        s->kind = SW_AST_CONTINUE;
        next_tok(p);
        return s;
    }

    /* struct / record / سجل declaration -> constructor function returning tagged dict */
    if (is_word3(p, "struct", "سجل", "record")) {
        s->kind = SW_AST_FUNCTION;
        next_tok(p);
        if (p->t.k != K_ID) {
            p_error(p, p->t.line, p->t.col, "Expected struct / سجل name");
            stmt_free(s);
            return NULL;
        }
        s->name = dupstr(p->t.s);
        next_tok(p);
        if (eat(p, K_LP)) {
            if (p->t.k != K_RP) {
                do {
                    if (p->t.k != K_ID) {
                        p_error(p, p->t.line, p->t.col, "Expected field name in struct / سجل");
                        stmt_free(s);
                        return NULL;
                    }
                    char *fname = dupstr(p->t.s);
                    if (!fname || !append_str(&s->params, &s->param_count, fname)) {
                        free(fname); stmt_free(s); return NULL;
                    }
                    next_tok(p);
                } while (eat(p, K_COMMA));
            }
            if (!expect(p, K_RP, "Expected ')' after struct fields")) {
                stmt_free(s); return NULL;
            }
        } else if (p->t.k == K_ID) {
            do {
                if (p->t.k != K_ID) {
                    p_error(p, p->t.line, p->t.col, "Expected field name in struct / سجل");
                    stmt_free(s);
                    return NULL;
                }
                char *fname = dupstr(p->t.s);
                if (!fname || !append_str(&s->params, &s->param_count, fname)) {
                    free(fname); stmt_free(s); return NULL;
                }
                next_tok(p);
            } while (eat(p, K_COMMA));
        }
        for (size_t i = 0; i < s->param_count; i++) {
            for (size_t j = i + 1; j < s->param_count; j++) {
                if (strcmp(s->params[i], s->params[j]) == 0) {
                    p_error(p, t.line, t.col, "Duplicate field name in struct / حقل مكرر في السجل");
                    stmt_free(s);
                    return NULL;
                }
            }
        }
        SwAstExpr *dict = expr_new(SW_AST_DICT, t);
        SwAstStmt *ret = (SwAstStmt *)calloc(1, sizeof(*ret));
        if (!dict || !ret) { expr_free(dict); free(ret); stmt_free(s); return NULL; }
        /* Tag dictionary with "__type__": struct_name */
        SwAstExpr *tk = expr_new(SW_AST_STRING, t);
        SwAstExpr *tv = expr_new(SW_AST_STRING, t);
        if (!tk || !tv) { expr_free(tk); expr_free(tv); expr_free(dict); free(ret); stmt_free(s); return NULL; }
        tk->text = dupstr("__type__");
        tv->text = dupstr(s->name);
        size_t vc = 0;
        if (!append_expr(&dict->items, &dict->item_count, tk) ||
            !append_expr(&dict->values, &vc, tv)) {
            expr_free(tk); expr_free(tv); expr_free(dict); free(ret); stmt_free(s); return NULL;
        }
        for (size_t i = 0; i < s->param_count; i++) {
            SwAstExpr *fk = expr_new(SW_AST_STRING, t);
            SwAstExpr *fv = expr_new(SW_AST_NAME, t);
            if (!fk || !fv) { expr_free(fk); expr_free(fv); expr_free(dict); free(ret); stmt_free(s); return NULL; }
            fk->text = dupstr(s->params[i]);
            fv->text = dupstr(s->params[i]);
            if (!append_expr(&dict->items, &dict->item_count, fk) ||
                !append_expr(&dict->values, &vc, fv)) {
                expr_free(fk); expr_free(fv); expr_free(dict); free(ret); stmt_free(s); return NULL;
            }
        }
        ret->kind = SW_AST_RETURN;
        ret->line = t.line;
        ret->column = t.col;
        ret->expr = dict;
        if (!append_stmt(&s->then_items, &s->then_count, ret)) {
            stmt_free(ret); stmt_free(s); return NULL;
        }
        return s;
    }

    /* function / دالة / fn */
    if (is_word3(p, "function", "دالة", "fn") || is_id(p, "func")) {
        s->kind = SW_AST_FUNCTION;
        next_tok(p);
        if (p->t.k != K_ID) {
            p_error(p, p->t.line, p->t.col, "Expected function name");
            stmt_free(s);
            return NULL;
        }
        s->name = dupstr(p->t.s);
        next_tok(p);
        if (eat(p, K_LP)) {
            if (p->t.k != K_RP) {
                do {
                    if (p->t.k != K_ID) {
                        p_error(p, p->t.line, p->t.col, "Expected parameter name");
                        stmt_free(s);
                        return NULL;
                    }
                    char *pname = dupstr(p->t.s);
                    if (!pname || !append_str(&s->params, &s->param_count, pname)) {
                        free(pname);
                        stmt_free(s);
                        return NULL;
                    }
                    next_tok(p);
                } while (eat(p, K_COMMA));
            }
            if (!expect(p, K_RP, "Expected ')' after parameter list")) {
                stmt_free(s);
                return NULL;
            }
        } else if (p->t.k == K_ID) {
            /* Paren-free parameter list: دالة اسم معامل1, معامل2 */
            do {
                if (p->t.k != K_ID) {
                    p_error(p, p->t.line, p->t.col, "Expected parameter name");
                    stmt_free(s);
                    return NULL;
                }
                char *pname = dupstr(p->t.s);
                if (!pname || !append_str(&s->params, &s->param_count, pname)) {
                    free(pname);
                    stmt_free(s);
                    return NULL;
                }
                next_tok(p);
            } while (eat(p, K_COMMA));
        }
        if (!parse_body(p, &s->then_items, &s->then_count)) {
            stmt_free(s);
            return NULL;
        }
        return s;
    }

    /* return / أرجع / ارجع */
    if (is_word3(p, "return", "أرجع", "ارجع")) {
        s->kind = SW_AST_RETURN;
        next_tok(p);
        if (p->t.k != K_NL && p->t.k != K_EOF && p->t.k != K_RB && !is_end_kw(p) && !is_else_kw(p)) {
            s->expr = parse_expr(p, 1);
            if (!s->expr) { stmt_free(s); return NULL; }
        }
        return s;
    }

    /* Assignment, index assignment, or standalone call/expr statement */
    if (p->t.k == K_ID) {
        SwAstExpr *lhs = parse_expr(p, 1);
        if (!lhs) { stmt_free(s); return NULL; }
        if (eat(p, K_EQ)) {
            SwAstExpr *rhs = parse_expr(p, 1);
            if (!rhs) {
                expr_free(lhs);
                stmt_free(s);
                return NULL;
            }
            if (lhs->kind == SW_AST_NAME) {
                s->kind = SW_AST_ASSIGN;
                s->name = dupstr(lhs->text);
                expr_free(lhs);
                s->expr = rhs;
                return s;
            }
            if (lhs->kind == SW_AST_INDEX) {
                s->kind = SW_AST_INDEX_ASSIGN;
                s->target = lhs;
                s->expr = rhs;
                return s;
            }
            expr_free(lhs);
            expr_free(rhs);
            p_error(p, t.line, t.col, "Invalid assignment target");
            stmt_free(s);
            return NULL;
        }
        if (lhs->kind != SW_AST_CALL) {
            p_error(p, t.line, t.col, "Statement has no effect");
            expr_free(lhs);
            stmt_free(s);
            return NULL;
        }
        s->kind = SW_AST_EXPR_STMT;
        s->expr = lhs;
        return s;
    }

    p_error(p, t.line, t.col, "Unsupported statement in AST frontend");
    stmt_free(s);
    return NULL;
}

int sw_ast_parse(const char *src, SwAstProgram *out, SwAstError *err) {
    if (!src || !out || !err) return 0;
    memset(out, 0, sizeof(*out));
    memset(err, 0, sizeof(*err));

    Parser p;
    memset(&p, 0, sizeof(p));
    p.src = (const unsigned char *)src;
    p.len = strlen(src);
    p.line = 1;
    p.col = 1;
    p.err = err;

    next_tok(&p);
    int ok = parse_stmt_list_until(&p, &out->items, &out->count, 0);
    if (ok && p.t.k != K_EOF) {
        p_error(&p, p.t.line, p.t.col, "Unexpected trailing token");
        ok = 0;
    }
    if (!ok) sw_ast_program_free(out);
    return ok;
}

void sw_ast_program_free(SwAstProgram *program) {
    if (!program) return;
    for (size_t i = 0; i < program->count; i++) {
        stmt_free(program->items[i]);
    }
    free(program->items);
    program->items = NULL;
    program->count = 0;
}

/* ---------- Static Name Resolver & Type Checker (sw_ast_check) ---------- */

typedef enum {
    TY_UNKNOWN = 0,
    TY_INT,
    TY_FLOAT,
    TY_STRING,
    TY_BOOL,
    TY_NULL,
    TY_LIST,
    TY_DICT,
    TY_VOID
} SwType;

typedef struct {
    const char *name;
    int is_const;
    SwType type;
    size_t depth;
    int struct_func_idx;
} CheckSym;

typedef struct {
    const char *name;
    size_t arity;
    SwType ret_type;
    int has_ret;
    int is_struct;
    char **fields;
    size_t field_count;
} CheckFunc;

typedef struct {
    CheckSym syms[SW_AST_MAX_SYMBOLS];
    size_t sym_count;
    size_t sym_base; /* first symbol visible in the current function */
    CheckFunc funcs[SW_AST_MAX_FUNCS];
    size_t func_count;
    size_t scope_depth;
    size_t loop_depth;
    size_t func_depth;
    int cur_func_idx;
    SwAstError *err;
} Checker;

static int ty_is_num(SwType t) {
    return t == TY_INT || t == TY_FLOAT;
}

static int ty_compatible(SwType target, SwType value) {
    if (target == TY_UNKNOWN || value == TY_UNKNOWN) return 1;
    if (target == value) return 1;
    if (ty_is_num(target) && ty_is_num(value)) return 1;
    if (target == TY_NULL || value == TY_NULL) return 1;
    return 0;
}

static int chk_define(Checker *c, const char *name, int is_const, SwType type, int line, int col) {
    static const char *const reserved[] = {
        "time", "وقت", "time_ms", "وقت_مللي", "input", "اقرا", "اقرأ",
        "true", "false", "صح", "null", "فارغ"
    };
    for (size_t i = 0; i < sizeof reserved / sizeof reserved[0]; i++) {
        if (strcmp(name, reserved[i]) == 0) {
            char msg[200];
            snprintf(msg, sizeof msg, "'%s' is reserved / اسم محجوز، اختر اسم ثاني", name);
            set_error(c->err, line, col, msg);
            return 0;
        }
    }
    for (size_t i = c->sym_count; i > c->sym_base; i--) {
        if (strcmp(c->syms[i - 1].name, name) == 0) {
            set_error(c->err, line, col, "Variable already declared in this scope");
            return 0;
        }
    }
    if (c->sym_count >= SW_AST_MAX_SYMBOLS) {
        set_error(c->err, line, col, "Too many symbols in scope checker");
        return 0;
    }
    c->syms[c->sym_count].name = name;
    c->syms[c->sym_count].is_const = is_const;
    c->syms[c->sym_count].type = type;
    c->syms[c->sym_count].depth = c->scope_depth;
    c->syms[c->sym_count].struct_func_idx = -1;
    c->sym_count++;
    return 1;
}

static int chk_lookup(const Checker *c, const char *name, int *is_const, SwType *type) {
    for (size_t i = c->sym_count; i > c->sym_base; i--) {
        if (strcmp(c->syms[i - 1].name, name) == 0) {
            if (is_const) *is_const = c->syms[i - 1].is_const;
            if (type) *type = c->syms[i - 1].type;
            return 1;
        }
    }
    return 0;
}

static int chk_lookup_func(const Checker *c, const char *name, size_t *arity, int *out_idx) {
    for (size_t i = 0; i < c->func_count; i++) {
        if (strcmp(c->funcs[i].name, name) == 0) {
            if (arity) *arity = c->funcs[i].arity;
            if (out_idx) *out_idx = (int)i;
            return 1;
        }
    }
    return 0;
}

static int chk_expr(Checker *c, const SwAstExpr *e, SwType *out_type) {
    if (out_type) *out_type = TY_UNKNOWN;
    if (!e) return 1;

    switch (e->kind) {
        case SW_AST_NUMBER:
            if (out_type) *out_type = e->is_float ? TY_FLOAT : TY_INT;
            return 1;
        case SW_AST_STRING:
            if (out_type) *out_type = TY_STRING;
            return 1;
        case SW_AST_BOOL:
            if (out_type) *out_type = TY_BOOL;
            return 1;
        case SW_AST_NULL:
            if (out_type) *out_type = TY_NULL;
            return 1;
        case SW_AST_INPUT:
            if (out_type) *out_type = TY_STRING;
            return 1;
        case SW_AST_TIME:
            if (out_type) *out_type = TY_INT;
            return 1;
        case SW_AST_NAME: {
            SwType t = TY_UNKNOWN;
            if (!chk_lookup(c, e->text, NULL, &t)) {
                set_error(c->err, e->line, e->column, "Undefined variable");
                return 0;
            }
            if (out_type) *out_type = t;
            return 1;
        }
        case SW_AST_LIST:
            for (size_t i = 0; i < e->item_count; i++) {
                if (!chk_expr(c, e->items[i], NULL)) return 0;
            }
            if (out_type) *out_type = TY_LIST;
            return 1;
        case SW_AST_DICT:
            for (size_t i = 0; i < e->item_count; i++) {
                if (!chk_expr(c, e->items[i], NULL)) return 0;
                if (!chk_expr(c, e->values[i], NULL)) return 0;
            }
            if (out_type) *out_type = TY_DICT;
            return 1;
        case SW_AST_INDEX: {
            SwType base_t = TY_UNKNOWN, idx_t = TY_UNKNOWN;
            if (!chk_expr(c, e->left, &base_t) || !chk_expr(c, e->right, &idx_t)) return 0;
            if (base_t != TY_UNKNOWN && base_t != TY_LIST && base_t != TY_DICT) {
                set_error(c->err, e->line, e->column, "Value is not indexable");
                return 0;
            }
            if (e->left->kind == SW_AST_NAME && e->right->kind == SW_AST_STRING && e->right->text) {
                for (size_t i = c->sym_count; i > 0; i--) {
                    const CheckSym *sym = &c->syms[i - 1];
                    if (strcmp(sym->name, e->left->text) == 0) {
                        if (sym->struct_func_idx >= 0) {
                            const CheckFunc *cf = &c->funcs[sym->struct_func_idx];
                            int ok_field = (strcmp(e->right->text, "__type__") == 0);
                            for (size_t k = 0; !ok_field && k < cf->field_count; k++) {
                                if (strcmp(cf->fields[k], e->right->text) == 0) ok_field = 1;
                            }
                            if (!ok_field) {
                                set_error(c->err, e->line, e->column, "Unknown struct field / حقل غير معرّف في السجل");
                                return 0;
                            }
                        }
                        break;
                    }
                }
            }
            if (base_t == TY_LIST && idx_t != TY_UNKNOWN && idx_t != TY_INT) {
                set_error(c->err, e->right->line, e->right->column, "List index must be an integer");
                return 0;
            }
            if (out_type) *out_type = TY_UNKNOWN;
            return 1;
        }
        case SW_AST_UNARY: {
            SwType rt = TY_UNKNOWN;
            if (!chk_expr(c, e->right, &rt)) return 0;
            if (e->op == SW_AST_OP_BNOT) {
                if (rt != TY_UNKNOWN && rt != TY_INT) {
                    set_error(c->err, e->line, e->column, "Bitwise '~' expects an integer");
                    return 0;
                }
                if (out_type) *out_type = TY_INT;
                return 1;
            }
            if (e->op == SW_AST_OP_NEGATE) {
                if (rt != TY_UNKNOWN && !ty_is_num(rt)) {
                    set_error(c->err, e->line, e->column, "Unary '-' requires a number");
                    return 0;
                }
                if (out_type) *out_type = rt;
            } else {
                if (rt != TY_UNKNOWN && rt != TY_BOOL) {
                    set_error(c->err, e->line, e->column, "Logical 'not' / 'ليس' requires a boolean");
                    return 0;
                }
                if (out_type) *out_type = TY_BOOL;
            }
            return 1;
        }
        case SW_AST_BINARY: {
            SwType lt = TY_UNKNOWN, rt = TY_UNKNOWN;
            if (!chk_expr(c, e->left, &lt) || !chk_expr(c, e->right, &rt)) return 0;
            if (e->op == SW_AST_OP_AND || e->op == SW_AST_OP_OR) {
                if ((lt != TY_UNKNOWN && lt != TY_BOOL) || (rt != TY_UNKNOWN && rt != TY_BOOL)) {
                    set_error(c->err, e->line, e->column, "Logical operators require boolean operands");
                    return 0;
                }
                if (out_type) *out_type = TY_BOOL;
                return 1;
            }
            if (e->op == SW_AST_OP_EQUAL || e->op == SW_AST_OP_NOT_EQUAL) {
                if (!ty_compatible(lt, rt)) {
                    set_error(c->err, e->line, e->column, "Equality operands have incompatible types");
                    return 0;
                }
                if (out_type) *out_type = TY_BOOL;
                return 1;
            }
            if (e->op == SW_AST_OP_LESS || e->op == SW_AST_OP_GREATER ||
                e->op == SW_AST_OP_LESS_EQUAL || e->op == SW_AST_OP_GREATER_EQUAL) {
                int ok_num = (ty_is_num(lt) || lt == TY_UNKNOWN) && (ty_is_num(rt) || rt == TY_UNKNOWN);
                int ok_str = (lt == TY_STRING || lt == TY_UNKNOWN) && (rt == TY_STRING || rt == TY_UNKNOWN);
                if (!ok_num && !ok_str) {
                    set_error(c->err, e->line, e->column, "Ordered comparison requires two numbers or two strings");
                    return 0;
                }
                if (out_type) *out_type = TY_BOOL;
                return 1;
            }
            if (e->op == SW_AST_OP_BAND || e->op == SW_AST_OP_BOR ||
                e->op == SW_AST_OP_BXOR || e->op == SW_AST_OP_SHL ||
                e->op == SW_AST_OP_SHR) {
                if ((lt != TY_UNKNOWN && lt != TY_INT) || (rt != TY_UNKNOWN && rt != TY_INT)) {
                    set_error(c->err, e->line, e->column, "Bitwise operators expect integers");
                    return 0;
                }
                if (out_type) *out_type = TY_INT;
                return 1;
            }
            if (e->op == SW_AST_OP_ADD) {
                if (lt == TY_STRING || rt == TY_STRING) {
                    if (out_type) *out_type = TY_STRING;
                    return 1;
                }
                if ((lt != TY_UNKNOWN && !ty_is_num(lt)) || (rt != TY_UNKNOWN && !ty_is_num(rt))) {
                    set_error(c->err, e->line, e->column, "Operator '+' requires numbers or a string");
                    return 0;
                }
                if (out_type) *out_type = (lt == TY_FLOAT || rt == TY_FLOAT) ? TY_FLOAT :
                                          ((lt == TY_INT && rt == TY_INT) ? TY_INT : TY_UNKNOWN);
                return 1;
            }
            /* -, *, /, % */
            if ((lt != TY_UNKNOWN && !ty_is_num(lt)) || (rt != TY_UNKNOWN && !ty_is_num(rt))) {
                set_error(c->err, e->line, e->column, "Arithmetic operator requires numeric operands");
                return 0;
            }
            if (out_type) *out_type = (lt == TY_FLOAT || rt == TY_FLOAT || e->op == SW_AST_OP_DIVIDE) ? TY_FLOAT :
                                      ((lt == TY_INT && rt == TY_INT) ? TY_INT : TY_UNKNOWN);
            return 1;
        }
        case SW_AST_CALL: {
            if (strcmp(e->text, "time_ms") == 0 || strcmp(e->text, "وقت_مللي") == 0) {
                if (e->item_count != 0) {
                    set_error(c->err, e->line, e->column, "time_ms / وقت_مللي expects 0 arguments");
                    return 0;
                }
                if (out_type) *out_type = TY_INT;
                return 1;
            }
            if (is_unary_builtin(e->text)) {
                if (e->item_count != 1) {
                    set_error(c->err, e->line, e->column, "Builtin expects 1 argument");
                    return 0;
                }
                SwType at = TY_UNKNOWN;
                if (!chk_expr(c, e->items[0], &at)) return 0;
                if (strcmp(e->text, "طول_بايت") == 0 || strcmp(e->text, "byte_len") == 0) {
                    if (at != TY_UNKNOWN && at != TY_STRING) {
                        set_error(c->err, e->line, e->column, "byte_len / طول_بايت expects a string");
                        return 0;
                    }
                    if (out_type) *out_type = TY_INT;
                } else if (strcmp(e->text, "طول") == 0 || strcmp(e->text, "len") == 0) {
                    if (at != TY_UNKNOWN && at != TY_LIST && at != TY_DICT && at != TY_STRING) {
                        set_error(c->err, e->line, e->column, "len / طول expects a list, dict, or string");
                        return 0;
                    }
                    if (out_type) *out_type = TY_INT;
                } else if (strcmp(e->text, "احذف") == 0 || strcmp(e->text, "pop") == 0) {
                    if (at != TY_UNKNOWN && at != TY_LIST) {
                        set_error(c->err, e->line, e->column, "pop / احذف expects a list");
                        return 0;
                    }
                    if (out_type) *out_type = TY_UNKNOWN;
                } else if (strcmp(e->text, "اقرأ_ملف") == 0 || strcmp(e->text, "اقرا_ملف") == 0 || strcmp(e->text, "read_file") == 0) {
                    if (at != TY_UNKNOWN && at != TY_STRING) {
                        set_error(c->err, e->line, e->column, "read_file / اقرأ_ملف expects a string path");
                        return 0;
                    }
                    if (out_type) *out_type = TY_UNKNOWN;
                } else if (strcmp(e->text, "عشوائي") == 0 || strcmp(e->text, "random") == 0) {
                    if (at != TY_UNKNOWN && at != TY_INT) {
                        set_error(c->err, e->line, e->column, "random / عشوائي expects an integer max");
                        return 0;
                    }
                    if (out_type) *out_type = TY_INT;
                } else if (strcmp(e->text, "رقم") == 0 || strcmp(e->text, "num") == 0 ||
                           strcmp(e->text, "فك_json") == 0 || strcmp(e->text, "json_decode") == 0 ||
                           strcmp(e->text, "مطلق") == 0 || strcmp(e->text, "abs") == 0) {
                    if (out_type) *out_type = TY_UNKNOWN;
                } else if (strcmp(e->text, "جذر") == 0 || strcmp(e->text, "sqrt") == 0) {
                    if (out_type) *out_type = TY_FLOAT;
                } else if (strcmp(e->text, "تقريب") == 0 || strcmp(e->text, "round") == 0 ||
                           strcmp(e->text, "نفذ") == 0 || strcmp(e->text, "exec") == 0 ||
                           strcmp(e->text, "استماع_tcp") == 0 || strcmp(e->text, "tcp_listen") == 0 ||
                           strcmp(e->text, "قبول_tcp") == 0 || strcmp(e->text, "tcp_accept") == 0 ||
                           strcmp(e->text, "تحميل_مكتبة") == 0 || strcmp(e->text, "dl_open") == 0) {
                    if (out_type) *out_type = TY_INT;
                } else if (strcmp(e->text, "موجود") == 0 || strcmp(e->text, "exists") == 0 ||
                           strcmp(e->text, "حذف_ملف") == 0 || strcmp(e->text, "remove_file") == 0 ||
                           strcmp(e->text, "انشئ_مجلد") == 0 || strcmp(e->text, "mkdir") == 0 ||
                           strcmp(e->text, "اغلاق_tcp") == 0 || strcmp(e->text, "tcp_close") == 0 ||
                           strcmp(e->text, "انتظر") == 0 || strcmp(e->text, "sleep_ms") == 0 ||
                           strcmp(e->text, "اغلاق_مكتبة") == 0 || strcmp(e->text, "dl_close") == 0) {
                    if (out_type) *out_type = TY_BOOL;
                } else if (strcmp(e->text, "قائمة_مجلد") == 0 || strcmp(e->text, "list_dir") == 0) {
                    if (out_type) *out_type = TY_LIST;
                } else if (strcmp(e->text, "بيئة") == 0 || strcmp(e->text, "env") == 0) {
                    if (out_type) *out_type = TY_UNKNOWN;
                } else {
                    /* نوع / type, نص / str, نص_json / json_encode, قص / trim */
                    if (out_type) *out_type = TY_STRING;
                }
                return 1;
            }
            if (is_ternary_builtin(e->text)) {
                int is_fn = (strcmp(e->text, "نداء_c_رقم") == 0 || strcmp(e->text, "ffi_call_num") == 0);
                int is_fi = (strcmp(e->text, "نداء_c_صحيح") == 0 || strcmp(e->text, "ffi_call_int") == 0);
                int is_fs = (strcmp(e->text, "نداء_c_نص") == 0 || strcmp(e->text, "ffi_call_str") == 0);
                if (e->item_count != 3) {
                    set_error(c->err, e->line, e->column,
                              is_fn ? "ffi_call_num / نداء_c_رقم expects 3 arguments" :
                              is_fi ? "ffi_call_int / نداء_c_صحيح expects 3 arguments" :
                              is_fs ? "ffi_call_str / نداء_c_نص expects 3 arguments" :
                                      "replace / استبدال expects 3 arguments");
                    return 0;
                }
                for (size_t i = 0; i < 3; i++) {
                    if (!chk_expr(c, e->items[i], NULL)) return 0;
                }
                if (out_type) *out_type = is_fn ? TY_FLOAT : is_fi ? TY_INT : TY_STRING;
                return 1;
            }
            if (is_push_builtin(e->text)) {
                int is_wf = (strcmp(e->text, "اكتب_ملف") == 0 || strcmp(e->text, "write_file") == 0);
                int is_sp = (strcmp(e->text, "تقسيم") == 0 || strcmp(e->text, "split") == 0);
                int is_ct = (strcmp(e->text, "يحتوي") == 0 || strcmp(e->text, "contains") == 0);
                int is_jn = (strcmp(e->text, "دمج") == 0 || strcmp(e->text, "join") == 0);
                int is_pw = (strcmp(e->text, "قوة") == 0 || strcmp(e->text, "pow") == 0);
                int is_tc = (strcmp(e->text, "اتصال_tcp") == 0 || strcmp(e->text, "tcp_connect") == 0);
                int is_ts = (strcmp(e->text, "ارسال_tcp") == 0 || strcmp(e->text, "tcp_send") == 0);
                int is_tr = (strcmp(e->text, "استقبال_tcp") == 0 || strcmp(e->text, "tcp_recv") == 0);
                int is_tt = (strcmp(e->text, "مؤقت_tcp") == 0 || strcmp(e->text, "tcp_set_timeout") == 0);
                if (e->item_count != 2) {
                    set_error(c->err, e->line, e->column,
                              is_wf ? "write_file / اكتب_ملف expects 2 arguments" :
                              is_sp ? "split / تقسيم expects 2 arguments" :
                              is_ct ? "contains / يحتوي expects 2 arguments" :
                              is_jn ? "join / دمج expects 2 arguments" :
                              is_pw ? "pow / قوة expects 2 arguments" :
                                      "push / أضف expects 2 arguments");
                    return 0;
                }
                SwType first_t = TY_UNKNOWN;
                if (!chk_expr(c, e->items[0], &first_t) || !chk_expr(c, e->items[1], NULL)) return 0;
                if (is_wf || is_sp || is_ct) {
                    if (first_t != TY_UNKNOWN && first_t != TY_STRING) {
                        set_error(c->err, e->line, e->column, "String builtin expects a string as first argument");
                        return 0;
                    }
                    if (out_type) *out_type = is_sp ? TY_LIST : is_ct ? TY_BOOL : (is_jn || is_tr) ? TY_STRING : is_pw ? TY_FLOAT : (is_tc || is_ts) ? TY_INT : TY_BOOL;
                } else if (is_pw) {
                    if (out_type) *out_type = TY_FLOAT;
                } else if (is_tc || is_ts) {
                    if (out_type) *out_type = TY_INT;
                } else if (is_tr) {
                    if (out_type) *out_type = TY_STRING;
                } else if (is_tt) {
                    if (out_type) *out_type = TY_BOOL;
                } else if (is_jn) {
                    if (first_t != TY_UNKNOWN && first_t != TY_LIST) {
                        set_error(c->err, e->line, e->column, "join / دمج expects a list as first argument");
                        return 0;
                    }
                    if (out_type) *out_type = TY_STRING;
                } else {
                    if (first_t != TY_UNKNOWN && first_t != TY_LIST) {
                        set_error(c->err, e->line, e->column, "push / أضف expects a list as first argument");
                        return 0;
                    }
                    if (out_type) *out_type = TY_INT;
                }
                return 1;
            }
            if (strcmp(e->text, "اطبع") == 0 || strcmp(e->text, "print") == 0) {
                for (size_t i = 0; i < e->item_count; i++) {
                    if (!chk_expr(c, e->items[i], NULL)) return 0;
                }
                if (out_type) *out_type = TY_VOID;
                return 1;
            }
            size_t arity = 0;
            int fidx = -1;
            if (!chk_lookup_func(c, e->text, &arity, &fidx)) {
                set_error(c->err, e->line, e->column, "Undefined function");
                return 0;
            }
            if (e->item_count != arity) {
                set_error(c->err, e->line, e->column, "Function call argument count mismatch");
                return 0;
            }
            for (size_t i = 0; i < e->item_count; i++) {
                if (!chk_expr(c, e->items[i], NULL)) return 0;
            }
            if (out_type && fidx >= 0) *out_type = c->funcs[fidx].ret_type;
            return 1;
        }
    }
    return 1;
}

static int chk_stmts(Checker *c, SwAstStmt *const *items, size_t count);

static int chk_stmt(Checker *c, const SwAstStmt *s) {
    if (!s) return 1;
    switch (s->kind) {
        case SW_AST_LET:
        case SW_AST_VAR: {
            SwType et = TY_UNKNOWN;
            if (!chk_expr(c, s->expr, &et)) return 0;
            if (!chk_define(c, s->name, s->kind == SW_AST_LET, et, s->line, s->column)) return 0;
            if (s->expr && s->expr->kind == SW_AST_CALL && s->expr->text) {
                int fidx = -1;
                if (chk_lookup_func(c, s->expr->text, NULL, &fidx) && fidx >= 0 && c->funcs[fidx].is_struct) {
                    c->syms[c->sym_count - 1].struct_func_idx = fidx;
                }
            }
            return 1;
        }
        case SW_AST_ASSIGN: {
            int is_const = 0;
            SwType vt = TY_UNKNOWN, et = TY_UNKNOWN;
            if (!chk_lookup(c, s->name, &is_const, &vt)) {
                set_error(c->err, s->line, s->column, "Cannot assign to undefined variable");
                return 0;
            }
            if (is_const) {
                set_error(c->err, s->line, s->column, "Cannot reassign constant variable");
                return 0;
            }
            if (!chk_expr(c, s->expr, &et)) return 0;
            if (!ty_compatible(vt, et)) {
                set_error(c->err, s->line, s->column, "Type mismatch in assignment");
                return 0;
            }
            return 1;
        }
        case SW_AST_INDEX_ASSIGN: {
            if (!chk_expr(c, s->target, NULL) || !chk_expr(c, s->expr, NULL)) return 0;
            if (s->target && s->target->kind == SW_AST_INDEX &&
                s->target->left && s->target->left->kind == SW_AST_NAME &&
                s->target->right && s->target->right->kind == SW_AST_STRING && s->target->right->text) {
                for (size_t i = c->sym_count; i > 0; i--) {
                    const CheckSym *sym = &c->syms[i - 1];
                    if (strcmp(sym->name, s->target->left->text) == 0) {
                        if (sym->struct_func_idx >= 0) {
                            if (strcmp(s->target->right->text, "__type__") == 0) {
                                set_error(c->err, s->target->line, s->target->column, "Cannot modify struct __type__ tag / لا يمكن تعديل نوع السجل");
                                return 0;
                            }
                        }
                        break;
                    }
                }
            }
            return 1;
        }
        case SW_AST_PRINT:
        case SW_AST_THROW:
        case SW_AST_EXPR_STMT:
            return chk_expr(c, s->expr, NULL);
        case SW_AST_TRY: {
            size_t saved = c->sym_count;
            c->scope_depth++;
            int ok = chk_stmts(c, s->then_items, s->then_count);
            c->scope_depth--;
            c->sym_count = saved;
            if (!ok) return 0;
            saved = c->sym_count;
            c->scope_depth++;
            if (s->name && !chk_define(c, s->name, TY_STRING, 1, s->line, s->column)) {
                c->scope_depth--; c->sym_count = saved; return 0;
            }
            ok = chk_stmts(c, s->else_items, s->else_count);
            c->scope_depth--;
            c->sym_count = saved;
            return ok;
        }
        case SW_AST_IF: {
            SwType ct = TY_UNKNOWN;
            if (!chk_expr(c, s->expr, &ct)) return 0;
            if (ct != TY_UNKNOWN && ct != TY_BOOL) {
                set_error(c->err, s->expr->line, s->expr->column, "If condition must be a boolean");
                return 0;
            }
            size_t saved = c->sym_count;
            c->scope_depth++;
            int ok = chk_stmts(c, s->then_items, s->then_count);
            c->scope_depth--;
            c->sym_count = saved;
            if (!ok) return 0;
            if (s->else_count > 0) {
                saved = c->sym_count;
                c->scope_depth++;
                ok = chk_stmts(c, s->else_items, s->else_count);
                c->scope_depth--;
                c->sym_count = saved;
                if (!ok) return 0;
            }
            return 1;
        }
        case SW_AST_WHILE: {
            SwType ct = TY_UNKNOWN;
            if (!chk_expr(c, s->expr, &ct)) return 0;
            if (ct != TY_UNKNOWN && ct != TY_BOOL) {
                set_error(c->err, s->expr->line, s->expr->column, "While condition must be a boolean");
                return 0;
            }
            size_t saved = c->sym_count;
            c->scope_depth++;
            c->loop_depth++;
            int ok = chk_stmts(c, s->then_items, s->then_count);
            c->loop_depth--;
            c->scope_depth--;
            c->sym_count = saved;
            return ok;
        }
        case SW_AST_FOR_IN: {
            SwType it_t = TY_UNKNOWN;
            if (!chk_expr(c, s->expr, &it_t)) return 0;
            if (it_t != TY_UNKNOWN && it_t != TY_LIST && it_t != TY_DICT) {
                set_error(c->err, s->expr->line, s->expr->column, "for-in expects a list or dictionary");
                return 0;
            }
            size_t saved = c->sym_count;
            c->scope_depth++;
            c->loop_depth++;
            SwType elem_t = (it_t == TY_DICT) ? TY_STRING : TY_UNKNOWN;
            int ok = chk_define(c, s->name, 1, elem_t, s->line, s->column) &&
                     chk_stmts(c, s->then_items, s->then_count);
            c->loop_depth--;
            c->scope_depth--;
            c->sym_count = saved;
            return ok;
        }
        case SW_AST_FOR_RANGE: {
            SwType st = TY_UNKNOWN, en = TY_UNKNOWN;
            if (!chk_expr(c, s->expr, &st) || !chk_expr(c, s->range_end, &en)) return 0;
            if ((st != TY_UNKNOWN && !ty_is_num(st)) || (en != TY_UNKNOWN && !ty_is_num(en))) {
                set_error(c->err, s->line, s->column, "Range loop bounds must be numbers");
                return 0;
            }
            size_t saved = c->sym_count;
            c->scope_depth++;
            c->loop_depth++;
            int ok = chk_define(c, s->name, 1, TY_INT, s->line, s->column) &&
                     chk_stmts(c, s->then_items, s->then_count);
            c->loop_depth--;
            c->scope_depth--;
            c->sym_count = saved;
            return ok;
        }
        case SW_AST_BREAK:
            if (c->loop_depth == 0) {
                set_error(c->err, s->line, s->column, "break / توقف is only valid inside a loop");
                return 0;
            }
            return 1;
        case SW_AST_CONTINUE:
            if (c->loop_depth == 0) {
                set_error(c->err, s->line, s->column, "continue / تابع is only valid inside a loop");
                return 0;
            }
            return 1;
        case SW_AST_RETURN: {
            if (c->func_depth == 0 || c->cur_func_idx < 0) {
                set_error(c->err, s->line, s->column, "return / أرجع is only valid inside a function");
                return 0;
            }
            SwType rt = TY_VOID;
            if (s->expr && !chk_expr(c, s->expr, &rt)) return 0;
            CheckFunc *fn = &c->funcs[c->cur_func_idx];
            if (!fn->has_ret) {
                fn->ret_type = rt;
                fn->has_ret = 1;
            } else if (!ty_compatible(fn->ret_type, rt)) {
                set_error(c->err, s->line, s->column, "Inconsistent return type in function");
                return 0;
            }
            return 1;
        }
        case SW_AST_FUNCTION: {
            if (c->scope_depth > 0 || c->func_depth > 0) {
                set_error(c->err, s->line, s->column, "Functions can only be declared at top level");
                return 0;
            }
            int fidx = -1;
            (void)chk_lookup_func(c, s->name, NULL, &fidx);
            size_t saved = c->sym_count;
            c->scope_depth++;
            c->func_depth++;
            size_t saved_base = c->sym_base;
            c->sym_base = c->sym_count;
            c->cur_func_idx = fidx;
            int ok = 1;
            for (size_t i = 0; i < s->param_count; i++) {
                if (!chk_define(c, s->params[i], 0, TY_UNKNOWN, s->line, s->column)) { ok = 0; break; }
            }
            if (ok) ok = chk_stmts(c, s->then_items, s->then_count);
            c->cur_func_idx = -1;
            c->func_depth--;
            c->scope_depth--;
            c->sym_count = saved;
            c->sym_base = saved_base;
            return ok;
        }
    }
    return 1;
}

static int chk_stmts(Checker *c, SwAstStmt *const *items, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (!chk_stmt(c, items[i])) return 0;
    }
    return 1;
}

int sw_ast_check(const SwAstProgram *program, SwAstError *error) {
    if (!program || !error) return 0;
    memset(error, 0, sizeof(*error));

    Checker c;
    memset(&c, 0, sizeof(c));
    c.cur_func_idx = -1;
    c.err = error;

    /* Pass 1: register top-level functions (allows forward calls) */
    for (size_t i = 0; i < program->count; i++) {
        const SwAstStmt *s = program->items[i];
        if (s->kind == SW_AST_FUNCTION) {
            if (chk_lookup_func(&c, s->name, NULL, NULL)) {
                set_error(error, s->line, s->column, "Duplicate function declaration");
                return 0;
            }
            if (c.func_count >= SW_AST_MAX_FUNCS) {
                set_error(error, s->line, s->column, "Too many function declarations");
                return 0;
            }
            c.funcs[c.func_count].name = s->name;
            c.funcs[c.func_count].arity = s->param_count;
            c.funcs[c.func_count].ret_type = TY_UNKNOWN;
            c.funcs[c.func_count].has_ret = 0;
            c.funcs[c.func_count].is_struct = 0;
            c.funcs[c.func_count].fields = NULL;
            c.funcs[c.func_count].field_count = 0;
            if (s->then_count == 1 && s->then_items[0]->kind == SW_AST_RETURN &&
                s->then_items[0]->expr && s->then_items[0]->expr->kind == SW_AST_DICT &&
                s->then_items[0]->expr->item_count > 0 &&
                s->then_items[0]->expr->items[0]->kind == SW_AST_STRING &&
                strcmp(s->then_items[0]->expr->items[0]->text, "__type__") == 0) {
                c.funcs[c.func_count].is_struct = 1;
                c.funcs[c.func_count].ret_type = TY_DICT;
                c.funcs[c.func_count].fields = s->params;
                c.funcs[c.func_count].field_count = s->param_count;
            }
            c.func_count++;
        }
    }

    /* Pass 2: check all statements, scopes, and types */
    return chk_stmts(&c, program->items, program->count);
}
