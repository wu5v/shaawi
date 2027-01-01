#include "ir.h"

#include <stdlib.h>
#include <string.h>

#define IR_MAX_LOCALS 1024u
#define IR_MAX_LOOPS 128u

typedef struct {
    const char *name;
    uint32_t slot;
    size_t depth;
} IrLocal;

typedef struct {
    size_t *breaks;
    size_t break_count;
    size_t break_cap;
    size_t *continues;
    size_t cont_count;
    size_t cont_cap;
    size_t cont_target;
    int cont_known;
} IrLoop;

typedef struct {
    SwIrModule *mod;
    SwIrFunc *fn;
    SwAstError *err;
    IrLocal locals[IR_MAX_LOCALS];
    size_t local_len;
    size_t scope_depth;
    IrLoop loops[IR_MAX_LOOPS];
    size_t loop_depth;
    /* عدد كتل جرب المفتوحة، وعددها عند بداية كل حلقة */
    size_t try_depth;
    size_t loop_try_base[IR_MAX_LOOPS];
} Lowerer;

static char *ir_dup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void ir_err(SwAstError *err, int line, const char *msg) {
    if (err && !err->message[0]) {
        err->line = line;
        err->column = 1;
        (void)snprintf(err->message, sizeof(err->message), "%s", msg);
    }
}

static size_t emit(Lowerer *l, SwIrOp op, int line) {
    SwIrFunc *f = l->fn;
    if (f->code_count == f->code_cap) {
        size_t next = f->code_cap ? f->code_cap * 2 : 32;
        SwIrInstr *grown = (SwIrInstr *)realloc(f->code, next * sizeof(*grown));
        if (!grown) {
            ir_err(l->err, line, "Out of memory emitting IR");
            return 0;
        }
        f->code = grown;
        f->code_cap = next;
    }
    size_t idx = f->code_count++;
    memset(&f->code[idx], 0, sizeof(f->code[idx]));
    f->code[idx].op = op;
    f->code[idx].line = line;
    return idx;
}

static int find_func(const SwIrModule *mod, const char *name, uint32_t *out_idx) {
    for (size_t i = 0; i < mod->func_count; i++) {
        if (strcmp(mod->funcs[i].name, name) == 0) {
            if (out_idx) *out_idx = (uint32_t)i;
            return 1;
        }
    }
    return 0;
}

static uint32_t add_local(Lowerer *l, const char *name, int line) {
    if (l->local_len >= IR_MAX_LOCALS || l->fn->local_count >= UINT16_MAX) {
        ir_err(l->err, line, "Too many local variables in IR function");
        return 0;
    }
    uint32_t slot = l->fn->local_count++;
    l->locals[l->local_len].name = name;
    l->locals[l->local_len].slot = slot;
    l->locals[l->local_len].depth = l->scope_depth;
    l->local_len++;
    return slot;
}

static int lookup_local(const Lowerer *l, const char *name, uint32_t *out_slot) {
    for (size_t i = l->local_len; i > 0; i--) {
        if (strcmp(l->locals[i - 1].name, name) == 0) {
            if (out_slot) *out_slot = l->locals[i - 1].slot;
            return 1;
        }
    }
    return 0;
}

static int loop_push_site(size_t **arr, size_t *count, size_t *cap, size_t site) {
    if (*count == *cap) {
        size_t next = *cap ? *cap * 2 : 8;
        size_t *grown = (size_t *)realloc(*arr, next * sizeof(*grown));
        if (!grown) return 0;
        *arr = grown;
        *cap = next;
    }
    (*arr)[(*count)++] = site;
    return 1;
}

static int lower_expr(Lowerer *l, const SwAstExpr *e);

static int lower_expr(Lowerer *l, const SwAstExpr *e) {
    if (!e || l->err->message[0]) return 0;
    switch (e->kind) {
        case SW_AST_NUMBER:
            if (e->is_float) {
                size_t i = emit(l, IR_CONST_FLOAT, e->line);
                if (l->err->message[0]) return 0;
                l->fn->code[i].f64 = e->number;
            } else {
                size_t i = emit(l, IR_CONST_INT, e->line);
                if (l->err->message[0]) return 0;
                l->fn->code[i].i64 = e->int_value;
            }
            return 1;
        case SW_AST_STRING: {
            size_t i = emit(l, IR_CONST_STR, e->line);
            if (l->err->message[0]) return 0;
            l->fn->code[i].str = ir_dup(e->text ? e->text : "");
            if (!l->fn->code[i].str) {
                ir_err(l->err, e->line, "Out of memory duplicating IR string");
                return 0;
            }
            return 1;
        }
        case SW_AST_BOOL: {
            size_t i = emit(l, IR_CONST_BOOL, e->line);
            if (l->err->message[0]) return 0;
            l->fn->code[i].arg1 = e->boolean ? 1u : 0u;
            return 1;
        }
        case SW_AST_NULL:
            (void)emit(l, IR_CONST_NULL, e->line);
            return !l->err->message[0];
        case SW_AST_INPUT:
            (void)emit(l, IR_INPUT, e->line);
            return !l->err->message[0];
        case SW_AST_TIME:
            (void)emit(l, IR_TIME, e->line);
            return !l->err->message[0];
        case SW_AST_NAME: {
            uint32_t slot = 0;
            if (!lookup_local(l, e->text, &slot)) {
                ir_err(l->err, e->line, "IR lowering: unknown local variable");
                return 0;
            }
            size_t i = emit(l, IR_LOAD, e->line);
            if (l->err->message[0]) return 0;
            l->fn->code[i].arg1 = slot;
            return 1;
        }
        case SW_AST_UNARY:
            if (!lower_expr(l, e->right)) return 0;
            (void)emit(l, e->op == SW_AST_OP_NEGATE ? IR_NEG : (e->op == SW_AST_OP_BNOT ? IR_BNOT : IR_NOT), e->line);
            return !l->err->message[0];
        case SW_AST_BINARY: {
            if (e->op == SW_AST_OP_AND) {
                if (!lower_expr(l, e->left)) return 0;
                size_t jz = emit(l, IR_JZ, e->line);
                if (!lower_expr(l, e->right)) return 0;
                size_t jmp = emit(l, IR_JMP, e->line);
                l->fn->code[jz].arg1 = (uint32_t)l->fn->code_count;
                size_t f = emit(l, IR_CONST_BOOL, e->line);
                l->fn->code[f].arg1 = 0u;
                l->fn->code[jmp].arg1 = (uint32_t)l->fn->code_count;
                return !l->err->message[0];
            }
            if (e->op == SW_AST_OP_OR) {
                if (!lower_expr(l, e->left)) return 0;
                (void)emit(l, IR_NOT, e->line);
                size_t jz = emit(l, IR_JZ, e->line);
                if (!lower_expr(l, e->right)) return 0;
                size_t jmp = emit(l, IR_JMP, e->line);
                l->fn->code[jz].arg1 = (uint32_t)l->fn->code_count;
                size_t t = emit(l, IR_CONST_BOOL, e->line);
                l->fn->code[t].arg1 = 1u;
                l->fn->code[jmp].arg1 = (uint32_t)l->fn->code_count;
                return !l->err->message[0];
            }
            if (!lower_expr(l, e->left) || !lower_expr(l, e->right)) return 0;
            SwIrOp op = IR_ADD;
            switch (e->op) {
                case SW_AST_OP_ADD: op = IR_ADD; break;
                case SW_AST_OP_SUBTRACT: op = IR_SUB; break;
                case SW_AST_OP_MULTIPLY: op = IR_MUL; break;
                case SW_AST_OP_DIVIDE: op = IR_DIV; break;
                case SW_AST_OP_REMAINDER: op = IR_MOD; break;
                case SW_AST_OP_BAND: op = IR_BAND; break;
                case SW_AST_OP_BOR: op = IR_BOR; break;
                case SW_AST_OP_BXOR: op = IR_BXOR; break;
                case SW_AST_OP_SHL: op = IR_SHL; break;
                case SW_AST_OP_SHR: op = IR_SHR; break;
                case SW_AST_OP_EQUAL: op = IR_EQ; break;
                case SW_AST_OP_NOT_EQUAL: op = IR_NE; break;
                case SW_AST_OP_LESS: op = IR_LT; break;
                case SW_AST_OP_LESS_EQUAL: op = IR_LE; break;
                case SW_AST_OP_GREATER: op = IR_GT; break;
                case SW_AST_OP_GREATER_EQUAL: op = IR_GE; break;
                default:
                    ir_err(l->err, e->line, "IR lowering: unsupported binary operator");
                    return 0;
            }
            (void)emit(l, op, e->line);
            return !l->err->message[0];
        }
        case SW_AST_CALL: {
            if (strcmp(e->text, "طول") == 0 || strcmp(e->text, "len") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_LEN, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "أضف") == 0 || strcmp(e->text, "اضف") == 0 || strcmp(e->text, "push") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_PUSH, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "احذف") == 0 || strcmp(e->text, "pop") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_POP_ITEM, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "نوع") == 0 || strcmp(e->text, "type") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_TYPEOF, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "اقرأ_ملف") == 0 || strcmp(e->text, "اقرا_ملف") == 0 || strcmp(e->text, "read_file") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_READ_FILE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "اكتب_ملف") == 0 || strcmp(e->text, "write_file") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_WRITE_FILE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "عشوائي") == 0 || strcmp(e->text, "random") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_RANDOM, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "نص") == 0 || strcmp(e->text, "str") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_TO_STR, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "رقم") == 0 || strcmp(e->text, "num") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_TO_NUM, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "فك_json") == 0 || strcmp(e->text, "json_decode") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_JSON_DECODE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "نص_json") == 0 || strcmp(e->text, "json_encode") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_JSON_ENCODE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "تقسيم") == 0 || strcmp(e->text, "split") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_STR_SPLIT, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "يحتوي") == 0 || strcmp(e->text, "contains") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_STR_CONTAINS, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "استبدال") == 0 || strcmp(e->text, "replace") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1]) || !lower_expr(l, e->items[2])) return 0;
                (void)emit(l, IR_STR_REPLACE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "قص") == 0 || strcmp(e->text, "trim") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_STR_TRIM, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "دمج") == 0 || strcmp(e->text, "join") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_LIST_JOIN, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "طول_بايت") == 0 || strcmp(e->text, "byte_len") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_BYTE_LEN, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "جذر") == 0 || strcmp(e->text, "sqrt") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_MATH_SQRT, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "مطلق") == 0 || strcmp(e->text, "abs") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_MATH_ABS, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "تقريب") == 0 || strcmp(e->text, "round") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_MATH_ROUND, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "قوة") == 0 || strcmp(e->text, "pow") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_MATH_POW, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "موجود") == 0 || strcmp(e->text, "exists") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_FS_EXISTS, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "حذف_ملف") == 0 || strcmp(e->text, "remove_file") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_FS_REMOVE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "انشئ_مجلد") == 0 || strcmp(e->text, "mkdir") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_FS_MKDIR, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "قائمة_مجلد") == 0 || strcmp(e->text, "list_dir") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_FS_LIST_DIR, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "بيئة") == 0 || strcmp(e->text, "env") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_OS_ENV, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "نفذ") == 0 || strcmp(e->text, "exec") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_OS_EXEC, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "اتصال_tcp") == 0 || strcmp(e->text, "tcp_connect") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_TCP_CONNECT, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "ارسال_tcp") == 0 || strcmp(e->text, "tcp_send") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_TCP_SEND, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "استقبال_tcp") == 0 || strcmp(e->text, "tcp_recv") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_TCP_RECV, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "اغلاق_tcp") == 0 || strcmp(e->text, "tcp_close") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_TCP_CLOSE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "استماع_tcp") == 0 || strcmp(e->text, "tcp_listen") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_TCP_LISTEN, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "قبول_tcp") == 0 || strcmp(e->text, "tcp_accept") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_TCP_ACCEPT, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "انتظر") == 0 || strcmp(e->text, "sleep_ms") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_SLEEP_MS, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "وقت_مللي") == 0 || strcmp(e->text, "time_ms") == 0) {
                (void)emit(l, IR_TIME_MS, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "مؤقت_tcp") == 0 || strcmp(e->text, "tcp_set_timeout") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1])) return 0;
                (void)emit(l, IR_TCP_TIMEOUT, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "تحميل_مكتبة") == 0 || strcmp(e->text, "dl_open") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_DL_OPEN, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "اغلاق_مكتبة") == 0 || strcmp(e->text, "dl_close") == 0) {
                if (!lower_expr(l, e->items[0])) return 0;
                (void)emit(l, IR_DL_CLOSE, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "نداء_c_رقم") == 0 || strcmp(e->text, "ffi_call_num") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1]) || !lower_expr(l, e->items[2])) return 0;
                (void)emit(l, IR_FFI_CALL_NUM, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "نداء_c_صحيح") == 0 || strcmp(e->text, "ffi_call_int") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1]) || !lower_expr(l, e->items[2])) return 0;
                (void)emit(l, IR_FFI_CALL_INT, e->line);
                return !l->err->message[0];
            }
            if (strcmp(e->text, "نداء_c_نص") == 0 || strcmp(e->text, "ffi_call_str") == 0) {
                if (!lower_expr(l, e->items[0]) || !lower_expr(l, e->items[1]) || !lower_expr(l, e->items[2])) return 0;
                (void)emit(l, IR_FFI_CALL_STR, e->line);
                return !l->err->message[0];
            }
            uint32_t fidx = 0;
            if (!find_func(l->mod, e->text, &fidx)) {
                ir_err(l->err, e->line, "IR lowering: unknown function call");
                return 0;
            }
            if (e->item_count > UINT8_MAX) {
                ir_err(l->err, e->line, "A function call supports at most 255 arguments");
                return 0;
            }
            for (size_t i = 0; i < e->item_count; i++) {
                if (!lower_expr(l, e->items[i])) return 0;
            }
            size_t ci = emit(l, IR_CALL, e->line);
            if (l->err->message[0]) return 0;
            l->fn->code[ci].arg1 = fidx;
            l->fn->code[ci].arg2 = (uint32_t)e->item_count;
            return 1;
        }
        case SW_AST_LIST: {
            if (e->item_count > UINT16_MAX) {
                ir_err(l->err, e->line, "List literal exceeds 65535 items");
                return 0;
            }
            for (size_t i = 0; i < e->item_count; i++) {
                if (!lower_expr(l, e->items[i])) return 0;
            }
            size_t mi = emit(l, IR_MAKE_LIST, e->line);
            l->fn->code[mi].arg1 = (uint32_t)e->item_count;
            return !l->err->message[0];
        }
        case SW_AST_DICT: {
            if (e->item_count > UINT16_MAX) {
                ir_err(l->err, e->line, "Dictionary literal exceeds 65535 entries");
                return 0;
            }
            for (size_t i = 0; i < e->item_count; i++) {
                const SwAstExpr *k = e->items[i];
                if (!lower_expr(l, k)) return 0;
                if (!lower_expr(l, e->values[i])) return 0;
            }
            size_t md = emit(l, IR_MAKE_DICT, e->line);
            l->fn->code[md].arg1 = (uint32_t)e->item_count;
            return !l->err->message[0];
        }
        case SW_AST_INDEX:
            if (!lower_expr(l, e->left) || !lower_expr(l, e->right)) return 0;
            (void)emit(l, IR_GET_ITEM, e->line);
            return !l->err->message[0];
    }
    return 0;
}

static int lower_stmts(Lowerer *l, SwAstStmt *const *items, size_t count);

static int lower_stmt(Lowerer *l, const SwAstStmt *s) {
    if (!s || l->err->message[0]) return 0;
    switch (s->kind) {
        case SW_AST_LET:
        case SW_AST_VAR: {
            if (!lower_expr(l, s->expr)) return 0;
            uint32_t slot = add_local(l, s->name, s->line);
            if (l->err->message[0]) return 0;
            size_t i = emit(l, IR_STORE, s->line);
            l->fn->code[i].arg1 = slot;
            return !l->err->message[0];
        }
        case SW_AST_ASSIGN: {
            uint32_t slot = 0;
            if (!lookup_local(l, s->name, &slot)) {
                ir_err(l->err, s->line, "IR lowering: unknown assignment target");
                return 0;
            }
            if (!lower_expr(l, s->expr)) return 0;
            size_t i = emit(l, IR_STORE, s->line);
            l->fn->code[i].arg1 = slot;
            return !l->err->message[0];
        }
        case SW_AST_PRINT:
            if (!lower_expr(l, s->expr)) return 0;
            (void)emit(l, IR_PRINT, s->line);
            return !l->err->message[0];
        case SW_AST_THROW:
            if (!lower_expr(l, s->expr)) return 0;
            (void)emit(l, IR_THROW, s->line);
            return !l->err->message[0];
        case SW_AST_EXPR_STMT:
            if (!lower_expr(l, s->expr)) return 0;
            (void)emit(l, IR_POP, s->line);
            return !l->err->message[0];
        case SW_AST_TRY: {
            size_t tp = emit(l, IR_TRY_PUSH, s->line);
            size_t saved = l->local_len;
            l->scope_depth++;
            l->try_depth++;
            if (!lower_stmts(l, s->then_items, s->then_count)) return 0;
            l->try_depth--;
            l->scope_depth--;
            l->local_len = saved;
            (void)emit(l, IR_TRY_POP, s->line);
            size_t jmp = emit(l, IR_JMP, s->line);
            l->fn->code[tp].arg1 = (uint32_t)l->fn->code_count;
            saved = l->local_len;
            l->scope_depth++;
            if (s->name) {
                uint32_t slot = add_local(l, s->name, s->line);
                if (l->err->message[0]) return 0;
                size_t si = emit(l, IR_STORE, s->line);
                l->fn->code[si].arg1 = slot;
            } else {
                (void)emit(l, IR_POP, s->line);
            }
            if (!lower_stmts(l, s->else_items, s->else_count)) return 0;
            l->scope_depth--;
            l->local_len = saved;
            l->fn->code[jmp].arg1 = (uint32_t)l->fn->code_count;
            return !l->err->message[0];
        }
        case SW_AST_IF: {
            if (!lower_expr(l, s->expr)) return 0;
            size_t jz = emit(l, IR_JZ, s->line);
            size_t saved = l->local_len;
            l->scope_depth++;
            if (!lower_stmts(l, s->then_items, s->then_count)) return 0;
            l->scope_depth--;
            l->local_len = saved;
            if (s->else_count > 0) {
                size_t jmp = emit(l, IR_JMP, s->line);
                l->fn->code[jz].arg1 = (uint32_t)l->fn->code_count;
                saved = l->local_len;
                l->scope_depth++;
                if (!lower_stmts(l, s->else_items, s->else_count)) return 0;
                l->scope_depth--;
                l->local_len = saved;
                l->fn->code[jmp].arg1 = (uint32_t)l->fn->code_count;
            } else {
                l->fn->code[jz].arg1 = (uint32_t)l->fn->code_count;
            }
            return 1;
        }
        case SW_AST_WHILE: {
            if (l->loop_depth >= IR_MAX_LOOPS) {
                ir_err(l->err, s->line, "Loop nesting exceeds IR limit");
                return 0;
            }
            size_t start = l->fn->code_count;
            if (!lower_expr(l, s->expr)) return 0;
            size_t jz = emit(l, IR_JZ, s->line);
            l->loop_try_base[l->loop_depth] = l->try_depth;
            IrLoop *lp = &l->loops[l->loop_depth++];
            memset(lp, 0, sizeof(*lp));
            lp->cont_known = 1;
            lp->cont_target = start;

            size_t saved = l->local_len;
            l->scope_depth++;
            int ok = lower_stmts(l, s->then_items, s->then_count);
            l->scope_depth--;
            l->local_len = saved;
            if (ok) {
                size_t back = emit(l, IR_JMP, s->line);
                l->fn->code[back].arg1 = (uint32_t)start;
            }
            size_t end = l->fn->code_count;
            l->fn->code[jz].arg1 = (uint32_t)end;
            for (size_t i = 0; i < lp->break_count; i++) l->fn->code[lp->breaks[i]].arg1 = (uint32_t)end;
            for (size_t i = 0; i < lp->cont_count; i++) l->fn->code[lp->continues[i]].arg1 = (uint32_t)start;
            free(lp->breaks);
            free(lp->continues);
            l->loop_depth--;
            return ok;
        }
        case SW_AST_FOR_RANGE: {
            if (l->loop_depth >= IR_MAX_LOOPS) {
                ir_err(l->err, s->line, "Loop nesting exceeds IR limit");
                return 0;
            }
            size_t saved = l->local_len;
            l->scope_depth++;
            if (!lower_expr(l, s->expr) || !lower_expr(l, s->range_end)) return 0;
            uint32_t i_slot = add_local(l, s->name, s->line);
            uint32_t end_slot = add_local(l, "$end", s->line);
            size_t ste = emit(l, IR_STORE, s->line);
            l->fn->code[ste].arg1 = end_slot;
            size_t st = emit(l, IR_STORE, s->line);
            l->fn->code[st].arg1 = i_slot;

            size_t cond = l->fn->code_count;
            size_t li = emit(l, IR_LOAD, s->line);
            l->fn->code[li].arg1 = i_slot;
            size_t le = emit(l, IR_LOAD, s->line);
            l->fn->code[le].arg1 = end_slot;
            (void)emit(l, IR_LE, s->line);
            size_t jz = emit(l, IR_JZ, s->line);

            l->loop_try_base[l->loop_depth] = l->try_depth;
            IrLoop *lp = &l->loops[l->loop_depth++];
            memset(lp, 0, sizeof(*lp));
            lp->cont_known = 0;

            int ok = lower_stmts(l, s->then_items, s->then_count);
            size_t step = l->fn->code_count;
            size_t exit_step = 0;
            if (ok) {
                size_t lt_i = emit(l, IR_LOAD, s->line);
                l->fn->code[lt_i].arg1 = i_slot;
                size_t lt_e = emit(l, IR_LOAD, s->line);
                l->fn->code[lt_e].arg1 = end_slot;
                (void)emit(l, IR_LT, s->line);
                exit_step = emit(l, IR_JZ, s->line);
                size_t l2 = emit(l, IR_LOAD, s->line);
                l->fn->code[l2].arg1 = i_slot;
                size_t c1 = emit(l, IR_CONST_INT, s->line);
                l->fn->code[c1].i64 = 1;
                (void)emit(l, IR_ADD, s->line);
                size_t si = emit(l, IR_STORE, s->line);
                l->fn->code[si].arg1 = i_slot;
                size_t back = emit(l, IR_JMP, s->line);
                l->fn->code[back].arg1 = (uint32_t)cond;
            }
            size_t end = l->fn->code_count;
            l->fn->code[jz].arg1 = (uint32_t)end;
            if (ok) l->fn->code[exit_step].arg1 = (uint32_t)end;
            for (size_t i = 0; i < lp->break_count; i++) l->fn->code[lp->breaks[i]].arg1 = (uint32_t)end;
            for (size_t i = 0; i < lp->cont_count; i++) l->fn->code[lp->continues[i]].arg1 = (uint32_t)step;
            free(lp->breaks);
            free(lp->continues);
            l->loop_depth--;
            l->scope_depth--;
            l->local_len = saved;
            return ok;
        }
        case SW_AST_BREAK: {
            if (l->loop_depth == 0) {
                ir_err(l->err, s->line, "IR lowering: break outside loop");
                return 0;
            }
            for (size_t t = l->loop_try_base[l->loop_depth - 1]; t < l->try_depth; t++)
                (void)emit(l, IR_TRY_POP, s->line);
            size_t j = emit(l, IR_JMP, s->line);
            IrLoop *lp = &l->loops[l->loop_depth - 1];
            if (!loop_push_site(&lp->breaks, &lp->break_count, &lp->break_cap, j)) {
                ir_err(l->err, s->line, "Out of memory recording break target");
                return 0;
            }
            return 1;
        }
        case SW_AST_CONTINUE: {
            if (l->loop_depth == 0) {
                ir_err(l->err, s->line, "IR lowering: continue outside loop");
                return 0;
            }
            for (size_t t = l->loop_try_base[l->loop_depth - 1]; t < l->try_depth; t++)
                (void)emit(l, IR_TRY_POP, s->line);
            size_t j = emit(l, IR_JMP, s->line);
            IrLoop *lp = &l->loops[l->loop_depth - 1];
            if (!loop_push_site(&lp->continues, &lp->cont_count, &lp->cont_cap, j)) {
                ir_err(l->err, s->line, "Out of memory recording continue target");
                return 0;
            }
            return 1;
        }
        case SW_AST_RETURN:
            if (s->expr) {
                if (!lower_expr(l, s->expr)) return 0;
                for (size_t t = 0; t < l->try_depth; t++) (void)emit(l, IR_TRY_POP, s->line);
                (void)emit(l, IR_RET, s->line);
            } else {
                for (size_t t = 0; t < l->try_depth; t++) (void)emit(l, IR_TRY_POP, s->line);
                (void)emit(l, IR_RET_VOID, s->line);
            }
            return !l->err->message[0];
        case SW_AST_FUNCTION:
            /* Lowered in its own pass */
            return 1;
        case SW_AST_INDEX_ASSIGN:
            if (!s->target || s->target->kind != SW_AST_INDEX) {
                ir_err(l->err, s->line, "IR lowering: invalid index assignment target");
                return 0;
            }
            if (!lower_expr(l, s->target->left) ||
                !lower_expr(l, s->target->right) ||
                !lower_expr(l, s->expr)) return 0;
            (void)emit(l, IR_SET_ITEM, s->line);
            return !l->err->message[0];
        case SW_AST_FOR_IN: {
            if (l->loop_depth >= IR_MAX_LOOPS) {
                ir_err(l->err, s->line, "Loop nesting exceeds IR limit");
                return 0;
            }
            size_t saved = l->local_len;
            l->scope_depth++;
            if (!lower_expr(l, s->expr)) return 0;
            uint32_t iter_slot = add_local(l, "$iter", s->line);
            size_t ii = emit(l, IR_ITER_INIT, s->line);
            l->fn->code[ii].arg1 = iter_slot;

            uint32_t elem_slot = add_local(l, s->name, s->line);
            size_t head = l->fn->code_count;
            size_t nxt = emit(l, IR_ITER_NEXT, s->line);
            l->fn->code[nxt].arg1 = iter_slot;
            size_t st = emit(l, IR_STORE, s->line);
            l->fn->code[st].arg1 = elem_slot;

            l->loop_try_base[l->loop_depth] = l->try_depth;
            IrLoop *lp = &l->loops[l->loop_depth++];
            memset(lp, 0, sizeof(*lp));
            lp->cont_known = 1;
            lp->cont_target = head;

            int ok = lower_stmts(l, s->then_items, s->then_count);
            if (ok) {
                size_t back = emit(l, IR_JMP, s->line);
                l->fn->code[back].arg1 = (uint32_t)head;
            }
            size_t end = l->fn->code_count;
            l->fn->code[nxt].arg2 = (uint32_t)end;
            for (size_t i = 0; i < lp->break_count; i++) l->fn->code[lp->breaks[i]].arg1 = (uint32_t)end;
            for (size_t i = 0; i < lp->cont_count; i++) l->fn->code[lp->continues[i]].arg1 = (uint32_t)head;
            free(lp->breaks);
            free(lp->continues);
            l->loop_depth--;
            l->scope_depth--;
            l->local_len = saved;
            return ok;
        }
    }
    return 0;
}

static int lower_stmts(Lowerer *l, SwAstStmt *const *items, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (!lower_stmt(l, items[i])) return 0;
    }
    return 1;
}

static SwIrFunc *add_func(SwIrModule *mod, const char *name, uint32_t arity, SwAstError *err) {
    if (mod->func_count == mod->func_cap) {
        size_t next = mod->func_cap ? mod->func_cap * 2 : 8;
        SwIrFunc *grown = (SwIrFunc *)realloc(mod->funcs, next * sizeof(*grown));
        if (!grown) {
            ir_err(err, 1, "Out of memory creating IR function");
            return NULL;
        }
        mod->funcs = grown;
        mod->func_cap = next;
    }
    SwIrFunc *f = &mod->funcs[mod->func_count++];
    memset(f, 0, sizeof(*f));
    f->name = ir_dup(name);
    f->arity = arity;
    if (!f->name) {
        ir_err(err, 1, "Out of memory naming IR function");
        return NULL;
    }
    return f;
}

int sw_ir_lower(const SwAstProgram *program, SwIrModule *out, SwAstError *error) {
    if (!program || !out || !error) return 0;
    memset(out, 0, sizeof(*out));
    memset(error, 0, sizeof(*error));

    /* Enforce semantic & type checks before lowering to IR */
    if (!sw_ast_check(program, error)) return 0;

    /* Index 0 is always main */
    if (!add_func(out, "main", 0u, error)) {
        sw_ir_module_free(out);
        return 0;
    }
    /* Register all top-level functions (enables forward calls) */
    for (size_t i = 0; i < program->count; i++) {
        const SwAstStmt *s = program->items[i];
        if (s->kind == SW_AST_FUNCTION) {
            if (s->param_count > UINT8_MAX) {
                ir_err(error, s->line, "A function may have at most 255 parameters");
                sw_ir_module_free(out);
                return 0;
            }
            if (!add_func(out, s->name, (uint32_t)s->param_count, error)) {
                sw_ir_module_free(out);
                return 0;
            }
        }
    }

    /* Lower main */
    Lowerer l;
    memset(&l, 0, sizeof(l));
    l.mod = out;
    l.fn = &out->funcs[0];
    l.err = error;
    if (!lower_stmts(&l, program->items, program->count)) {
        sw_ir_module_free(out);
        return 0;
    }
    (void)emit(&l, IR_HALT, 0);

    /* Lower declared functions */
    size_t fidx = 1;
    for (size_t i = 0; i < program->count; i++) {
        const SwAstStmt *s = program->items[i];
        if (s->kind != SW_AST_FUNCTION) continue;
        memset(&l, 0, sizeof(l));
        l.mod = out;
        l.fn = &out->funcs[fidx++];
        l.err = error;
        for (size_t p = 0; p < s->param_count; p++) {
            (void)add_local(&l, s->params[p], s->line);
        }
        if (!lower_stmts(&l, s->then_items, s->then_count)) {
            sw_ir_module_free(out);
            return 0;
        }
        (void)emit(&l, IR_RET_VOID, s->line);
    }

    if (!sw_ir_verify(out, error)) {
        sw_ir_module_free(out);
        return 0;
    }
    return 1;
}

int sw_ir_verify(const SwIrModule *mod, SwAstError *error) {
    if (!mod || !error) return 0;
    memset(error, 0, sizeof(*error));
    if (mod->func_count == 0) {
        ir_err(error, 0, "IR verify: module has no entry function");
        return 0;
    }
    for (size_t f = 0; f < mod->func_count; f++) {
        const SwIrFunc *fn = &mod->funcs[f];
        if (fn->code_count == 0) {
            ir_err(error, 0, "IR verify: empty function body");
            return 0;
        }
        for (size_t i = 0; i < fn->code_count; i++) {
            const SwIrInstr *ins = &fn->code[i];
            if (ins->op == IR_LOAD || ins->op == IR_STORE || ins->op == IR_ITER_INIT) {
                if (ins->arg1 >= fn->local_count) {
                    ir_err(error, ins->line, "IR verify: local slot out of bounds");
                    return 0;
                }
            } else if (ins->op == IR_ITER_NEXT) {
                if (ins->arg1 >= fn->local_count) {
                    ir_err(error, ins->line, "IR verify: iterator slot out of bounds");
                    return 0;
                }
                if (ins->arg2 > fn->code_count) {
                    ir_err(error, ins->line, "IR verify: iterator exit target out of bounds");
                    return 0;
                }
            } else if (ins->op == IR_JMP || ins->op == IR_JZ) {
                if (ins->arg1 > fn->code_count) {
                    ir_err(error, ins->line, "IR verify: jump target out of bounds");
                    return 0;
                }
            } else if (ins->op == IR_CALL) {
                if (ins->arg1 >= mod->func_count) {
                    ir_err(error, ins->line, "IR verify: call target function out of bounds");
                    return 0;
                }
                if (ins->arg2 != mod->funcs[ins->arg1].arity) {
                    ir_err(error, ins->line, "IR verify: call arity mismatch");
                    return 0;
                }
            }
        }
        SwIrOp last = fn->code[fn->code_count - 1].op;
        if (last != IR_HALT && last != IR_RET && last != IR_RET_VOID) {
            ir_err(error, 0, "IR verify: function does not end with terminator");
            return 0;
        }
    }
    return 1;
}

static const char *op_name(SwIrOp op) {
    switch (op) {
        case IR_CONST_INT: return "CONST_INT";
        case IR_CONST_FLOAT: return "CONST_FLOAT";
        case IR_CONST_STR: return "CONST_STR";
        case IR_CONST_BOOL: return "CONST_BOOL";
        case IR_CONST_NULL: return "CONST_NULL";
        case IR_LOAD: return "LOAD";
        case IR_STORE: return "STORE";
        case IR_ADD: return "ADD";
        case IR_SUB: return "SUB";
        case IR_MUL: return "MUL";
        case IR_DIV: return "DIV";
        case IR_MOD: return "MOD";
        case IR_BAND: return "BAND";
        case IR_BOR: return "BOR";
        case IR_BXOR: return "BXOR";
        case IR_SHL: return "SHL";
        case IR_SHR: return "SHR";
        case IR_BNOT: return "BNOT";
        case IR_NEG: return "NEG";
        case IR_NOT: return "NOT";
        case IR_EQ: return "EQ";
        case IR_NE: return "NE";
        case IR_LT: return "LT";
        case IR_LE: return "LE";
        case IR_GT: return "GT";
        case IR_GE: return "GE";
        case IR_JMP: return "JMP";
        case IR_JZ: return "JZ";
        case IR_CALL: return "CALL";
        case IR_RET: return "RET";
        case IR_RET_VOID: return "RET_VOID";
        case IR_MAKE_LIST: return "MAKE_LIST";
        case IR_MAKE_DICT: return "MAKE_DICT";
        case IR_GET_ITEM: return "GET_ITEM";
        case IR_SET_ITEM: return "SET_ITEM";
        case IR_ITER_INIT: return "ITER_INIT";
        case IR_ITER_NEXT: return "ITER_NEXT";
        case IR_LEN: return "LEN";
        case IR_PUSH: return "PUSH";
        case IR_POP_ITEM: return "POP_ITEM";
        case IR_TYPEOF: return "TYPEOF";
        case IR_PRINT: return "PRINT";
        case IR_INPUT: return "INPUT";
        case IR_READ_FILE: return "READ_FILE";
        case IR_WRITE_FILE: return "WRITE_FILE";
        case IR_TIME: return "TIME";
        case IR_RANDOM: return "RANDOM";
        case IR_TO_STR: return "TO_STR";
        case IR_TO_NUM: return "TO_NUM";
        case IR_JSON_DECODE: return "JSON_DECODE";
        case IR_JSON_ENCODE: return "JSON_ENCODE";
        case IR_STR_SPLIT: return "STR_SPLIT";
        case IR_STR_CONTAINS: return "STR_CONTAINS";
        case IR_STR_REPLACE: return "STR_REPLACE";
        case IR_STR_TRIM: return "STR_TRIM";
        case IR_LIST_JOIN: return "LIST_JOIN";
        case IR_BYTE_LEN: return "BYTE_LEN";
        case IR_MATH_SQRT: return "MATH_SQRT";
        case IR_MATH_ABS: return "MATH_ABS";
        case IR_MATH_ROUND: return "MATH_ROUND";
        case IR_MATH_POW: return "MATH_POW";
        case IR_FS_EXISTS: return "FS_EXISTS";
        case IR_FS_REMOVE: return "FS_REMOVE";
        case IR_FS_MKDIR: return "FS_MKDIR";
        case IR_FS_LIST_DIR: return "FS_LIST_DIR";
        case IR_OS_ENV: return "OS_ENV";
        case IR_OS_EXEC: return "OS_EXEC";
        case IR_TCP_CONNECT: return "TCP_CONNECT";
        case IR_TCP_SEND: return "TCP_SEND";
        case IR_TCP_RECV: return "TCP_RECV";
        case IR_TCP_CLOSE: return "TCP_CLOSE";
        case IR_TCP_LISTEN: return "TCP_LISTEN";
        case IR_TCP_ACCEPT: return "TCP_ACCEPT";
        case IR_SLEEP_MS: return "SLEEP_MS";
        case IR_TIME_MS: return "TIME_MS";
        case IR_TCP_TIMEOUT: return "TCP_TIMEOUT";
        case IR_DL_OPEN: return "DL_OPEN";
        case IR_DL_CLOSE: return "DL_CLOSE";
        case IR_FFI_CALL_NUM: return "FFI_CALL_NUM";
        case IR_FFI_CALL_INT: return "FFI_CALL_INT";
        case IR_FFI_CALL_STR: return "FFI_CALL_STR";
        case IR_TRY_PUSH: return "TRY_PUSH";
        case IR_TRY_POP: return "TRY_POP";
        case IR_THROW: return "THROW";
        case IR_POP: return "POP";
        case IR_HALT: return "HALT";
    }
    return "UNKNOWN";
}

void sw_ir_dump(const SwIrModule *mod, FILE *out) {
    if (!mod || !out) return;
    for (size_t f = 0; f < mod->func_count; f++) {
        const SwIrFunc *fn = &mod->funcs[f];
        fprintf(out, "func %s (arity=%u, locals=%u)\n", fn->name, fn->arity, fn->local_count);
        for (size_t i = 0; i < fn->code_count; i++) {
            const SwIrInstr *ins = &fn->code[i];
            fprintf(out, "  %04zu: %-11s", i, op_name(ins->op));
            if (ins->op == IR_CONST_INT) fprintf(out, " %lld", (long long)ins->i64);
            else if (ins->op == IR_CONST_FLOAT) fprintf(out, " %g", ins->f64);
            else if (ins->op == IR_CONST_STR) fprintf(out, " \"%s\"", ins->str ? ins->str : "");
            else if (ins->op == IR_CONST_BOOL) fprintf(out, " %s", ins->arg1 ? "true" : "false");
            else if (ins->op == IR_LOAD || ins->op == IR_STORE || ins->op == IR_JMP || ins->op == IR_JZ || ins->op == IR_MAKE_LIST || ins->op == IR_MAKE_DICT || ins->op == IR_ITER_INIT) fprintf(out, " %u", ins->arg1);
            else if (ins->op == IR_ITER_NEXT) fprintf(out, " iter=%u exit=%u", ins->arg1, ins->arg2);
            else if (ins->op == IR_CALL) fprintf(out, " fn=%u argc=%u", ins->arg1, ins->arg2);
            fputc('\n', out);
        }
    }
}

void sw_ir_module_free(SwIrModule *mod) {
    if (!mod) return;
    for (size_t f = 0; f < mod->func_count; f++) {
        SwIrFunc *fn = &mod->funcs[f];
        for (size_t i = 0; i < fn->code_count; i++) {
            free(fn->code[i].str);
        }
        free(fn->code);
        free(fn->name);
    }
    free(mod->funcs);
    mod->funcs = NULL;
    mod->func_count = 0;
    mod->func_cap = 0;
}
