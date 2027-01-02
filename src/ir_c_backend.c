#include "ir_c_backend.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void c_err(SwAstError *err, int line, const char *msg) {
    if (err && !err->message[0]) {
        err->line = line;
        err->column = 1;
        (void)snprintf(err->message, sizeof(err->message), "%s", msg);
    }
}

static void emit_c_string_literal(FILE *fp, const char *s) {
    fputc('"', fp);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char ch = *p;
            if (ch == '\\') fputs("\\\\", fp);
            else if (ch == '"') fputs("\\\"", fp);
            else if (ch == '\n') fputs("\\n", fp);
            else if (ch == '\r') fputs("\\r", fp);
            else if (ch == '\t') fputs("\\t", fp);
            else if (ch < 0x20u || ch == 0x7fu) fprintf(fp, "\\x%02x", (unsigned)ch);
            else fputc((int)ch, fp);
        }
    }
    fputc('"', fp);
}

#include "sw_rt_embedded.h"

static int emit_runtime(FILE *fp, SwAstError *err) {
    if (fwrite(SW_RT_BYTES, 1u, SW_RT_LEN, fp) != SW_RT_LEN) {
        c_err(err, 0, "Failed writing embedded runtime header");
        return 0;
    }
    fputc('\n', fp);
    return 1;
}

void (*sw_c_location)(int line, char *buf, size_t cap) = NULL;

static void emit_location(FILE *fp, int line) {
    char where[1100];
    if (!sw_c_location || line <= 0) return;
    sw_c_location(line, where, sizeof where);
    fputs("    sw_loc = \"", fp);
    for (const unsigned char *p = (const unsigned char *)where; *p; p++) {
        if (*p == '"' || *p == '\\') fprintf(fp, "\\%c", *p);
        else if (*p < 32 || *p == '?') fprintf(fp, "\\%03o", *p);
        else fputc(*p, fp);
    }
    fputs("\";\n", fp);
}

int sw_ir_emit_c(const SwIrModule *mod, const char *output_path, SwAstError *error) {
    if (!mod || !output_path || !error) return 0;
    memset(error, 0, sizeof(*error));
    if (!sw_ir_verify(mod, error)) return 0;

    FILE *fp = fopen(output_path, "wb");
    if (!fp) {
        c_err(error, 0, "Failed opening C output file");
        return 0;
    }

    if (!emit_runtime(fp, error)) { fclose(fp); return 0; }

    /* Forward declarations */
    for (size_t f = 0; f < mod->func_count; f++) {
        fprintf(fp, "static SwVal sw_fn_%zu(", f);
        if (mod->funcs[f].arity == 0u) {
            fputs("void", fp);
        } else {
            for (uint32_t a = 0; a < mod->funcs[f].arity; a++) {
                if (a) fputs(", ", fp);
                fprintf(fp, "SwVal p%u", a);
            }
        }
        fputs(");\n", fp);
    }
    fputc('\n', fp);

    /* Function definitions */
    for (size_t f = 0; f < mod->func_count; f++) {
        const SwIrFunc *fn = &mod->funcs[f];
        uint32_t lcount = fn->local_count > fn->arity ? fn->local_count : fn->arity;
        if (lcount == 0u) lcount = 1u;

        unsigned char *is_target = (unsigned char *)calloc(fn->code_count + 1u, 1u);
        if (!is_target) { fclose(fp); c_err(error, 0, "Out of memory"); return 0; }
        for (size_t i = 0; i < fn->code_count; i++) {
            const SwIrInstr *ins = &fn->code[i];
            if ((ins->op == IR_JMP || ins->op == IR_JZ || ins->op == IR_TRY_PUSH) && ins->arg1 <= fn->code_count)
                is_target[ins->arg1] = 1u;
            else if (ins->op == IR_ITER_NEXT && ins->arg2 <= fn->code_count)
                is_target[ins->arg2] = 1u;
        }

        fprintf(fp, "static SwVal sw_fn_%zu(", f);
        if (fn->arity == 0u) fputs("void", fp);
        else {
            for (uint32_t a = 0; a < fn->arity; a++) {
                if (a) fputs(", ", fp);
                fprintf(fp, "SwVal p%u", a);
            }
        }
        fputs(") {\n", fp);
        fputs("    if (++sw_call_depth > SW_CALL_DEPTH_LIMIT) sw_fail(\"Call depth limit (400) exceeded\");\n", fp);
        fprintf(fp, "    SwVal locals[%u];\n", lcount);
        fprintf(fp, "    size_t sw_base = sw_vsp;\n");
        fprintf(fp, "    SwVal *st = sw_vstack + sw_base;\n");
        fprintf(fp, "    size_t sp = 0u;\n");
        fprintf(fp, "    for (size_t k = 0u; k < %uu; k++) locals[k] = sw_null();\n", lcount);
        fprintf(fp, "    SwGcFrame sw_gcf = { sw_gc_frames, locals, %uu, st, &sp };\n", lcount);
        fprintf(fp, "    sw_gc_frames = &sw_gcf;\n");
        for (uint32_t a = 0; a < fn->arity; a++) {
            fprintf(fp, "    locals[%u] = p%u;\n", a, a);
        }
        fputs("    sw_gc_safepoint();\n", fp);

        for (size_t i = 0; i < fn->code_count; i++) {
            const SwIrInstr *ins = &fn->code[i];
            if (is_target[i]) fprintf(fp, "L_%zu:\n", i);
            emit_location(fp, ins->line);
            switch (ins->op) {
                case IR_CONST_INT:
                    if (ins->i64 == INT64_MIN)
                        fprintf(fp, "    st[sp++] = sw_int((int64_t)INT64_MIN);\n");
                    else
                        fprintf(fp, "    st[sp++] = sw_int((int64_t)%lldLL);\n", (long long)ins->i64);
                    break;
                case IR_CONST_FLOAT:
                    fprintf(fp, "    st[sp++] = sw_float(%.17g);\n", ins->f64);
                    break;
                case IR_CONST_STR:
                    fputs("    st[sp++] = sw_str(", fp);
                    emit_c_string_literal(fp, ins->str);
                    fputs(");\n", fp);
                    break;
                case IR_CONST_BOOL:
                    fprintf(fp, "    st[sp++] = sw_bool(%d);\n", ins->arg1 ? 1 : 0);
                    break;
                case IR_CONST_NULL:
                    fputs("    st[sp++] = sw_null();\n", fp);
                    break;
                case IR_LOAD:
                    fprintf(fp, "    st[sp++] = locals[%u];\n", ins->arg1);
                    break;
                case IR_STORE:
                    fprintf(fp, "    locals[%u] = st[--sp];\n", ins->arg1);
                    break;
                case IR_ADD:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_add(a, b); }\n", fp);
                    break;
                case IR_SUB:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_sub(a, b); }\n", fp);
                    break;
                case IR_MUL:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_mul(a, b); }\n", fp);
                    break;
                case IR_DIV:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_div(a, b); }\n", fp);
                    break;
                case IR_MOD:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_mod(a, b); }\n", fp);
                    break;
                case IR_BAND:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_band(a, b); }\n", fp);
                    break;
                case IR_BOR:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bor(a, b); }\n", fp);
                    break;
                case IR_BXOR:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bxor(a, b); }\n", fp);
                    break;
                case IR_SHL:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_shl(a, b); }\n", fp);
                    break;
                case IR_SHR:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_shr(a, b); }\n", fp);
                    break;
                case IR_BNOT:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_bnot(a); }\n", fp);
                    break;
                case IR_NEG:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_neg(a); }\n", fp);
                    break;
                case IR_NOT:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_bool(!sw_is_truthy(a)); }\n", fp);
                    break;
                case IR_EQ:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bool(sw_eq_raw(a, b)); }\n", fp);
                    break;
                case IR_NE:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bool(!sw_eq_raw(a, b)); }\n", fp);
                    break;
                case IR_LT:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bool(sw_cmp_raw(a, b) < 0); }\n", fp);
                    break;
                case IR_LE:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bool(sw_cmp_raw(a, b) <= 0); }\n", fp);
                    break;
                case IR_GT:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bool(sw_cmp_raw(a, b) > 0); }\n", fp);
                    break;
                case IR_GE:
                    fputs("    { SwVal b = st[--sp]; SwVal a = st[--sp]; st[sp++] = sw_bool(sw_cmp_raw(a, b) >= 0); }\n", fp);
                    break;
                case IR_JMP:
                    if (ins->arg1 <= i) fputs("    sw_gc_safepoint();\n", fp);
                    fprintf(fp, "    goto L_%u;\n", ins->arg1);
                    break;
                case IR_JZ:
                    fprintf(fp, "    if (!sw_is_truthy(st[--sp])) goto L_%u;\n", ins->arg1);
                    break;
                case IR_MAKE_LIST:
                    fprintf(fp, "    { sp -= %uu; st[sp] = sw_make_list(&st[sp], %uu); sp++; }\n", ins->arg1, ins->arg1);
                    break;
                case IR_MAKE_DICT:
                    fprintf(fp, "    { sp -= %uu; st[sp] = sw_make_dict(&st[sp], %uu); sp++; }\n", ins->arg1 * 2u, ins->arg1);
                    break;
                case IR_GET_ITEM:
                    fputs("    { SwVal k = st[--sp]; SwVal c = st[--sp]; st[sp++] = sw_get_item(c, k); }\n", fp);
                    break;
                case IR_SET_ITEM:
                    fputs("    { SwVal v = st[--sp]; SwVal k = st[--sp]; SwVal c = st[--sp]; sw_set_item(c, k, v); }\n", fp);
                    break;
                case IR_ITER_INIT:
                    fprintf(fp, "    locals[%u] = sw_iter_init(st[--sp]);\n", ins->arg1);
                    break;
                case IR_ITER_NEXT: {
                    if (i + 1 >= fn->code_count || fn->code[i + 1].op != IR_STORE) {
                        free(is_target); fclose(fp);
                        c_err(error, ins->line, "C backend: IR_ITER_NEXT must be followed by IR_STORE");
                        return 0;
                    }
                    uint32_t val_slot = fn->code[i + 1].arg1;
                    fprintf(fp, "    if (!sw_iter_next(locals[%u], &locals[%u])) goto L_%u;\n",
                            ins->arg1, val_slot, ins->arg2);
                    i++; /* consumed following IR_STORE */
                    break;
                }
                case IR_LEN:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_len(a); }\n", fp);
                    break;
                case IR_PUSH:
                    fputs("    { SwVal item = st[--sp]; SwVal lst = st[--sp]; st[sp++] = sw_push_item(lst, item); }\n", fp);
                    break;
                case IR_POP_ITEM:
                    fputs("    { SwVal lst = st[--sp]; st[sp++] = sw_pop_item(lst); }\n", fp);
                    break;
                case IR_TYPEOF:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_typeof(a); }\n", fp);
                    break;
                case IR_CALL:
                    fprintf(fp, "    { sp -= %uu; sw_vsp = sw_base + sp + %uu; st[sp] = sw_fn_%u(", ins->arg2, ins->arg2, ins->arg1);
                    for (uint32_t a = 0; a < ins->arg2; a++) {
                        if (a) fputs(", ", fp);
                        fprintf(fp, "st[sp + %uu]", a);
                    }
                    fputs("); sw_vsp = sw_base + sp + 1u; sp++; }\n", fp);
                    break;
                case IR_RET:
                    fputs("    { SwVal rv = st[--sp]; sw_gc_frames = sw_gcf.prev; sw_vsp = sw_base; sw_call_depth--; return rv; }\n", fp);
                    break;
                case IR_RET_VOID:
                    fputs("    sw_gc_frames = sw_gcf.prev; sw_vsp = sw_base; sw_call_depth--; return sw_null();\n", fp);
                    break;
                case IR_PRINT:
                    fputs("    sw_print_val(st[--sp], stdout, 0);\n", fp);
                    break;
                case IR_INPUT:
                    fputs("    st[sp++] = sw_input();\n", fp);
                    break;
                case IR_READ_FILE:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_read_file(a); }\n", fp);
                    break;
                case IR_WRITE_FILE:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_write_file(a, b); }\n", fp);
                    break;
                case IR_TIME:
                    fputs("    st[sp++] = sw_time();\n", fp);
                    break;
                case IR_RANDOM:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_random(a); }\n", fp);
                    break;
                case IR_TO_STR:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_to_str(a); }\n", fp);
                    break;
                case IR_TO_NUM:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_to_num(a); }\n", fp);
                    break;
                case IR_JSON_DECODE:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_json_decode(a); }\n", fp);
                    break;
                case IR_JSON_ENCODE:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_json_encode(a); }\n", fp);
                    break;
                case IR_STR_SPLIT:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_str_split(a, b); }\n", fp);
                    break;
                case IR_STR_CONTAINS:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_str_contains(a, b); }\n", fp);
                    break;
                case IR_STR_REPLACE:
                    fputs("    { SwVal c = st[--sp], b = st[--sp], a = st[--sp]; st[sp++] = sw_str_replace(a, b, c); }\n", fp);
                    break;
                case IR_STR_TRIM:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_str_trim(a); }\n", fp);
                    break;
                case IR_LIST_JOIN:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_list_join(a, b); }\n", fp);
                    break;
                case IR_BYTE_LEN:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_byte_len(a); }\n", fp);
                    break;
                case IR_MATH_SQRT:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_math_sqrt(a); }\n", fp);
                    break;
                case IR_MATH_ABS:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_math_abs(a); }\n", fp);
                    break;
                case IR_MATH_ROUND:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_math_round(a); }\n", fp);
                    break;
                case IR_MATH_POW:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_math_pow(a, b); }\n", fp);
                    break;
                case IR_FS_EXISTS:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_fs_exists(a); }\n", fp);
                    break;
                case IR_FS_REMOVE:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_fs_remove(a); }\n", fp);
                    break;
                case IR_FS_MKDIR:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_fs_mkdir(a); }\n", fp);
                    break;
                case IR_FS_LIST_DIR:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_fs_list_dir(a); }\n", fp);
                    break;
                case IR_OS_ENV:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_os_env(a); }\n", fp);
                    break;
                case IR_OS_EXEC:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_os_exec(a); }\n", fp);
                    break;
                case IR_TCP_CONNECT:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_tcp_connect(a, b); }\n", fp);
                    break;
                case IR_TCP_SEND:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_tcp_send(a, b); }\n", fp);
                    break;
                case IR_TCP_RECV:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_tcp_recv(a, b); }\n", fp);
                    break;
                case IR_TCP_CLOSE:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_tcp_close(a); }\n", fp);
                    break;
                case IR_TCP_LISTEN:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_tcp_listen(a); }\n", fp);
                    break;
                case IR_TCP_ACCEPT:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_tcp_accept(a); }\n", fp);
                    break;
                case IR_SLEEP_MS:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_sleep_ms(a); }\n", fp);
                    break;
                case IR_TIME_MS:
                    fputs("    st[sp++] = sw_time_ms();\n", fp);
                    break;
                case IR_TCP_TIMEOUT:
                    fputs("    { SwVal b = st[--sp], a = st[--sp]; st[sp++] = sw_tcp_timeout(a, b); }\n", fp);
                    break;
                case IR_DL_OPEN:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_dl_open(a); }\n", fp);
                    break;
                case IR_DL_CLOSE:
                    fputs("    { SwVal a = st[--sp]; st[sp++] = sw_dl_close(a); }\n", fp);
                    break;
                case IR_FFI_CALL_NUM:
                    fputs("    { SwVal c = st[--sp], b = st[--sp], a = st[--sp]; st[sp++] = sw_ffi_call_num(a, b, c); }\n", fp);
                    break;
                case IR_FFI_CALL_INT:
                    fputs("    { SwVal c = st[--sp], b = st[--sp], a = st[--sp]; st[sp++] = sw_ffi_call_int(a, b, c); }\n", fp);
                    break;
                case IR_FFI_CALL_STR:
                    fputs("    { SwVal c = st[--sp], b = st[--sp], a = st[--sp]; st[sp++] = sw_ffi_call_str(a, b, c); }\n", fp);
                    break;
                case IR_TRY_PUSH:
                    fprintf(fp,
                        "    if (sw_try_sp >= SW_TRY_CAP) sw_fail(\"Try nesting limit exceeded\");\n"
                        "    sw_try_vsp[sw_try_sp] = sw_vsp;\n"
                        "    sw_try_depth[sw_try_sp] = sw_call_depth; sw_try_gcf[sw_try_sp] = sw_gc_frames;\n"
                        "    sw_try_sp_local[sw_try_sp] = sp;\n"
                        "    if (setjmp(sw_try_buf[sw_try_sp]) == 0) { sw_try_sp++; }\n"
                        "    else { sp = sw_try_sp_local[sw_try_sp]; st[sp++] = sw_str(sw_last_err ? sw_last_err : \"runtime error\"); goto L_%u; }\n",
                        ins->arg1);
                    break;
                case IR_TRY_POP:
                    fputs("    if (sw_try_sp > 0u) sw_try_sp--;\n", fp);
                    break;
                case IR_THROW:
                    fputs("    { SwVal ev = sw_to_str(st[--sp]); char *eb = (char *)sw_xmalloc(ev.as.s->len + 1u); if (ev.as.s->len) memcpy(eb, ev.as.s->data, ev.as.s->len); eb[ev.as.s->len] = '\\0'; sw_fail(eb); }\n", fp);
                    break;
                case IR_POP:
                    fputs("    sp--;\n", fp);
                    break;
                case IR_HALT:
                    fputs("    sw_gc_frames = sw_gcf.prev; sw_vsp = sw_base; sw_call_depth--; return sw_null();\n", fp);
                    break;
            }
        }
        if (is_target[fn->code_count]) fprintf(fp, "L_%zu:\n", fn->code_count);
        fputs("    (void)sp; (void)st; (void)locals;\n", fp);
        fputs("    sw_gc_frames = sw_gcf.prev; sw_call_depth--; return sw_null();\n}\n\n", fp);
        free(is_target);
    }

    fputs("int main(void) {\n", fp);
    if (mod->func_count > 0u) fputs("    (void)sw_fn_0();\n", fp);
    fputs("    sw_free_all();\n    return 0;\n}\n", fp);

    int io_err = fclose(fp) != 0;
    if (io_err) {
        c_err(error, 0, "Failed closing C output file");
        return 0;
    }
    return 1;
}
