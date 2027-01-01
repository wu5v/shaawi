#include "ir_backend.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SWB_HEADER_SIZE 28u
#define SWB_FUNC_SIZE 18u

enum {
    SW_OP_CONST = 0x01,
    SW_OP_LOAD_LOCAL = 0x02,
    SW_OP_STORE_LOCAL = 0x03,
    SW_OP_POP = 0x04,
    SW_OP_ADD = 0x10,
    SW_OP_SUB = 0x11,
    SW_OP_MUL = 0x12,
    SW_OP_DIV = 0x13,
    SW_OP_MOD = 0x14,
    SW_OP_BAND = 0x17,
    SW_OP_BOR = 0x18,
    SW_OP_BXOR = 0x19,
    SW_OP_SHL = 0x1A,
    SW_OP_SHR = 0x1B,
    SW_OP_BNOT = 0x1C,
    SW_OP_NEG = 0x15,
    SW_OP_NOT = 0x16,
    SW_OP_EQ = 0x20,
    SW_OP_NE = 0x21,
    SW_OP_LT = 0x22,
    SW_OP_LE = 0x23,
    SW_OP_GT = 0x24,
    SW_OP_GE = 0x25,
    SW_OP_JUMP = 0x30,
    SW_OP_JUMP_IF_FALSE = 0x31,
    SW_OP_MAKE_LIST = 0x40,
    SW_OP_MAKE_DICT = 0x43,
    SW_OP_GET_ITEM = 0x44,
    SW_OP_SET_ITEM = 0x45,
    SW_OP_ITER_INIT = 0x46,
    SW_OP_ITER_NEXT = 0x47,
    SW_OP_LEN = 0x48,
    SW_OP_PUSH = 0x49,
    SW_OP_POP_ITEM = 0x4a,
    SW_OP_TYPEOF = 0x4b,
    SW_OP_CALL = 0x50,
    SW_OP_RETURN = 0x51,
    SW_OP_PRINT = 0x60,
    SW_OP_INPUT = 0x61,
    SW_OP_SYS = 0x62,
    SW_OP_TRY_PUSH = 0x63,
    SW_OP_TRY_POP = 0x64,
    SW_OP_THROW = 0x65,
    SW_OP_HALT = 0xff
};

enum {
    SW_C_INT = 0x01,
    SW_C_FLOAT = 0x02,
    SW_C_STRING = 0x03,
    SW_C_BOOL = 0x04,
    SW_C_NULL = 0x05
};

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} Buf;

typedef struct {
    size_t patch_pos;
    uint32_t target_ir;
} JumpFix;

typedef struct {
    uint32_t offset;
    uint32_t line;
} LineEnt;

static void b_err(SwAstError *err, int line, const char *msg) {
    if (err && !err->message[0]) {
        err->line = line;
        err->column = 1;
        (void)snprintf(err->message, sizeof(err->message), "%s", msg);
    }
}

static void put16(unsigned char *d, uint16_t v) {
    d[0] = (unsigned char)(v & 0xffu);
    d[1] = (unsigned char)((v >> 8) & 0xffu);
}

static void put32(unsigned char *d, uint32_t v) {
    d[0] = (unsigned char)(v & 0xffu);
    d[1] = (unsigned char)((v >> 8) & 0xffu);
    d[2] = (unsigned char)((v >> 16) & 0xffu);
    d[3] = (unsigned char)((v >> 24) & 0xffu);
}

static void put64(unsigned char *d, uint64_t v) {
    for (int i = 0; i < 8; i++) {
        d[i] = (unsigned char)((v >> (i * 8)) & 0xffu);
    }
}

static int buf_append(Buf *b, const void *src, size_t n) {
    if (n == 0) return 1;
    if (b->len + n > b->cap) {
        size_t next = b->cap ? b->cap * 2 : 64;
        while (next < b->len + n) next *= 2;
        unsigned char *g = (unsigned char *)realloc(b->data, next);
        if (!g) return 0;
        b->data = g;
        b->cap = next;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 1;
}

static int emit_u8(Buf *b, unsigned char v) {
    return buf_append(b, &v, 1);
}

static int emit_u16(Buf *b, uint16_t v) {
    unsigned char raw[2];
    put16(raw, v);
    return buf_append(b, raw, 2);
}

static int emit_u32(Buf *b, uint32_t v) {
    unsigned char raw[4];
    put32(raw, v);
    return buf_append(b, raw, 4);
}

static int add_const(Buf *consts, uint32_t *const_count, unsigned char tag,
                     const void *data, size_t n, uint32_t *out_id) {
    *out_id = (*const_count)++;
    if (!emit_u8(consts, tag)) return 0;
    if (tag == SW_C_STRING) {
        if (!emit_u32(consts, (uint32_t)n)) return 0;
    }
    return buf_append(consts, data, n);
}

static int emit_const_op(Buf *code, uint32_t id) {
    return emit_u8(code, SW_OP_CONST) && emit_u32(code, id);
}

int sw_ir_emit_swb_mem(const SwIrModule *mod, unsigned char **out_bytes, size_t *out_len, SwAstError *error) {
    if (!mod || !out_bytes || !out_len || !error) return 0;
    *out_bytes = NULL; *out_len = 0;
    memset(error, 0, sizeof(*error));
    if (!sw_ir_verify(mod, error)) return 0;

    Buf consts = {0};
    Buf all_code = {0};
    LineEnt *lines = NULL;
    size_t line_count = 0, line_cap = 0;
    uint32_t last_line = 0;
    uint32_t const_count = 0;
    uint32_t *name_ids = (uint32_t *)calloc(mod->func_count, sizeof(uint32_t));
    uint32_t *fn_starts = (uint32_t *)calloc(mod->func_count, sizeof(uint32_t));
    uint32_t *fn_lens = (uint32_t *)calloc(mod->func_count, sizeof(uint32_t));
    if (!name_ids || !fn_starts || !fn_lens) {
        free(name_ids); free(fn_starts); free(fn_lens);
        b_err(error, 0, "Out of memory allocating SWBC tables");
        return 0;
    }

    int ok = 1;
    for (size_t f = 0; f < mod->func_count && ok; f++) {
        const SwIrFunc *fn = &mod->funcs[f];
        size_t nlen = strlen(fn->name);
        if (!add_const(&consts, &const_count, SW_C_STRING, fn->name, nlen, &name_ids[f])) {
            b_err(error, 0, "Out of memory writing function name constant");
            ok = 0;
            break;
        }

        Buf fcode = {0};
        size_t *ir_off = (size_t *)calloc(fn->code_count + 1, sizeof(size_t));
        JumpFix *fixes = NULL;
        size_t fix_count = 0, fix_cap = 0;
        if (!ir_off) {
            b_err(error, 0, "Out of memory allocating IR offset table");
            ok = 0;
            break;
        }

        for (size_t i = 0; i < fn->code_count && ok; i++) {
            const SwIrInstr *ins = &fn->code[i];
            ir_off[i] = fcode.len;
            if (ins->line > 0 && (uint32_t)ins->line != last_line) {
                if (line_count == line_cap) {
                    size_t nx = line_cap ? line_cap * 2 : 32;
                    LineEnt *g = (LineEnt *)realloc(lines, nx * sizeof(*g));
                    if (!g) { ok = 0; break; }
                    lines = g; line_cap = nx;
                }
                lines[line_count].offset = (uint32_t)(all_code.len + fcode.len);
                lines[line_count].line = (uint32_t)ins->line;
                line_count++;
                last_line = (uint32_t)ins->line;
            }
            switch (ins->op) {
                case IR_CONST_INT: {
                    unsigned char raw[8]; uint32_t id;
                    put64(raw, (uint64_t)ins->i64);
                    ok = add_const(&consts, &const_count, SW_C_INT, raw, 8, &id) && emit_const_op(&fcode, id);
                    break;
                }
                case IR_CONST_FLOAT: {
                    uint64_t bits = 0; unsigned char raw[8]; uint32_t id;
                    memcpy(&bits, &ins->f64, 8);
                    put64(raw, bits);
                    ok = add_const(&consts, &const_count, SW_C_FLOAT, raw, 8, &id) && emit_const_op(&fcode, id);
                    break;
                }
                case IR_CONST_STR: {
                    const char *s = ins->str ? ins->str : "";
                    uint32_t id;
                    ok = add_const(&consts, &const_count, SW_C_STRING, s, strlen(s), &id) && emit_const_op(&fcode, id);
                    break;
                }
                case IR_CONST_BOOL: {
                    unsigned char raw = ins->arg1 ? 1u : 0u;
                    uint32_t id;
                    ok = add_const(&consts, &const_count, SW_C_BOOL, &raw, 1, &id) && emit_const_op(&fcode, id);
                    break;
                }
                case IR_CONST_NULL: {
                    uint32_t id;
                    ok = add_const(&consts, &const_count, SW_C_NULL, NULL, 0, &id) && emit_const_op(&fcode, id);
                    break;
                }
                case IR_LOAD:
                    ok = emit_u8(&fcode, SW_OP_LOAD_LOCAL) && emit_u16(&fcode, (uint16_t)ins->arg1);
                    break;
                case IR_STORE:
                    ok = emit_u8(&fcode, SW_OP_STORE_LOCAL) && emit_u16(&fcode, (uint16_t)ins->arg1);
                    break;
                case IR_ADD: ok = emit_u8(&fcode, SW_OP_ADD); break;
                case IR_SUB: ok = emit_u8(&fcode, SW_OP_SUB); break;
                case IR_MUL: ok = emit_u8(&fcode, SW_OP_MUL); break;
                case IR_DIV: ok = emit_u8(&fcode, SW_OP_DIV); break;
                case IR_MOD: ok = emit_u8(&fcode, SW_OP_MOD); break;
                case IR_BAND: ok = emit_u8(&fcode, SW_OP_BAND); break;
                case IR_BOR: ok = emit_u8(&fcode, SW_OP_BOR); break;
                case IR_BXOR: ok = emit_u8(&fcode, SW_OP_BXOR); break;
                case IR_SHL: ok = emit_u8(&fcode, SW_OP_SHL); break;
                case IR_SHR: ok = emit_u8(&fcode, SW_OP_SHR); break;
                case IR_BNOT: ok = emit_u8(&fcode, SW_OP_BNOT); break;
                case IR_NEG: ok = emit_u8(&fcode, SW_OP_NEG); break;
                case IR_NOT: ok = emit_u8(&fcode, SW_OP_NOT); break;
                case IR_EQ: ok = emit_u8(&fcode, SW_OP_EQ); break;
                case IR_NE: ok = emit_u8(&fcode, SW_OP_NE); break;
                case IR_LT: ok = emit_u8(&fcode, SW_OP_LT); break;
                case IR_LE: ok = emit_u8(&fcode, SW_OP_LE); break;
                case IR_GT: ok = emit_u8(&fcode, SW_OP_GT); break;
                case IR_GE: ok = emit_u8(&fcode, SW_OP_GE); break;
                case IR_LEN: ok = emit_u8(&fcode, SW_OP_LEN); break;
                case IR_PUSH: ok = emit_u8(&fcode, SW_OP_PUSH); break;
                case IR_POP_ITEM: ok = emit_u8(&fcode, SW_OP_POP_ITEM); break;
                case IR_TYPEOF: ok = emit_u8(&fcode, SW_OP_TYPEOF); break;
                case IR_GET_ITEM: ok = emit_u8(&fcode, SW_OP_GET_ITEM); break;
                case IR_SET_ITEM: ok = emit_u8(&fcode, SW_OP_SET_ITEM) && emit_u8(&fcode, SW_OP_POP); break;
                case IR_MAKE_LIST:
                    ok = emit_u8(&fcode, SW_OP_MAKE_LIST) && emit_u16(&fcode, (uint16_t)ins->arg1);
                    break;
                case IR_MAKE_DICT:
                    ok = emit_u8(&fcode, SW_OP_MAKE_DICT) && emit_u16(&fcode, (uint16_t)ins->arg1);
                    break;
                case IR_ITER_INIT:
                    ok = emit_u8(&fcode, SW_OP_ITER_INIT) &&
                         emit_u8(&fcode, SW_OP_STORE_LOCAL) &&
                         emit_u16(&fcode, (uint16_t)ins->arg1);
                    break;
                case IR_ITER_NEXT: {
                    if (i + 1 >= fn->code_count || fn->code[i + 1].op != IR_STORE) {
                        b_err(error, ins->line, "SWBC backend: IR_ITER_NEXT must be followed by IR_STORE");
                        ok = 0;
                        break;
                    }
                    uint16_t val_slot = (uint16_t)fn->code[i + 1].arg1;
                    ok = emit_u8(&fcode, SW_OP_LOAD_LOCAL) &&
                         emit_u16(&fcode, (uint16_t)ins->arg1) &&
                         emit_u8(&fcode, SW_OP_ITER_NEXT) &&
                         emit_u8(&fcode, SW_OP_STORE_LOCAL) &&
                         emit_u16(&fcode, val_slot) &&
                         emit_u8(&fcode, SW_OP_JUMP_IF_FALSE);
                    if (ok) {
                        if (fix_count == fix_cap) {
                            size_t next = fix_cap ? fix_cap * 2 : 16;
                            JumpFix *g = (JumpFix *)realloc(fixes, next * sizeof(*g));
                            if (!g) { ok = 0; break; }
                            fixes = g;
                            fix_cap = next;
                        }
                        fixes[fix_count].patch_pos = fcode.len;
                        fixes[fix_count].target_ir = ins->arg2;
                        fix_count++;
                        ok = emit_u32(&fcode, 0);
                    }
                    ir_off[i + 1] = fcode.len;
                    i++; /* consumed following IR_STORE */
                    break;
                }
                case IR_TRY_POP: ok = emit_u8(&fcode, SW_OP_TRY_POP); break;
                case IR_THROW: ok = emit_u8(&fcode, SW_OP_THROW); break;
                case IR_JMP:
                case IR_JZ:
                case IR_TRY_PUSH:
                    ok = emit_u8(&fcode, ins->op == IR_JMP ? SW_OP_JUMP :
                                         (ins->op == IR_JZ ? SW_OP_JUMP_IF_FALSE : SW_OP_TRY_PUSH));
                    if (ok) {
                        if (fix_count == fix_cap) {
                            size_t next = fix_cap ? fix_cap * 2 : 16;
                            JumpFix *g = (JumpFix *)realloc(fixes, next * sizeof(*g));
                            if (!g) { ok = 0; break; }
                            fixes = g;
                            fix_cap = next;
                        }
                        fixes[fix_count].patch_pos = fcode.len;
                        fixes[fix_count].target_ir = ins->arg1;
                        fix_count++;
                        ok = emit_u32(&fcode, 0);
                    }
                    break;
                case IR_CALL:
                    ok = emit_u8(&fcode, SW_OP_CALL) &&
                         emit_u16(&fcode, (uint16_t)ins->arg1) &&
                         emit_u8(&fcode, (unsigned char)ins->arg2);
                    break;
                case IR_RET:
                    ok = emit_u8(&fcode, SW_OP_RETURN);
                    break;
                case IR_RET_VOID: {
                    uint32_t id;
                    ok = add_const(&consts, &const_count, SW_C_NULL, NULL, 0, &id) &&
                         emit_const_op(&fcode, id) &&
                         emit_u8(&fcode, SW_OP_RETURN);
                    break;
                }
                case IR_PRINT: ok = emit_u8(&fcode, SW_OP_PRINT); break;
                case IR_INPUT: ok = emit_u8(&fcode, SW_OP_INPUT); break;
                case IR_READ_FILE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 0u); break;
                case IR_WRITE_FILE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 1u); break;
                case IR_TIME: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 2u); break;
                case IR_RANDOM: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 3u); break;
                case IR_TO_STR: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 4u); break;
                case IR_TO_NUM: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 5u); break;
                case IR_JSON_DECODE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 6u); break;
                case IR_JSON_ENCODE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 7u); break;
                case IR_STR_SPLIT: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 8u); break;
                case IR_STR_CONTAINS: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 9u); break;
                case IR_STR_REPLACE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 10u); break;
                case IR_STR_TRIM: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 11u); break;
                case IR_LIST_JOIN: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 12u); break;
                case IR_BYTE_LEN: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 37u); break;
                case IR_MATH_SQRT: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 13u); break;
                case IR_MATH_ABS: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 14u); break;
                case IR_MATH_ROUND: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 15u); break;
                case IR_MATH_POW: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 16u); break;
                case IR_FS_EXISTS: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 17u); break;
                case IR_FS_REMOVE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 18u); break;
                case IR_FS_MKDIR: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 19u); break;
                case IR_FS_LIST_DIR: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 20u); break;
                case IR_OS_ENV: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 21u); break;
                case IR_OS_EXEC: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 22u); break;
                case IR_TCP_CONNECT: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 23u); break;
                case IR_TCP_SEND: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 24u); break;
                case IR_TCP_RECV: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 25u); break;
                case IR_TCP_CLOSE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 26u); break;
                case IR_TCP_LISTEN: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 27u); break;
                case IR_TCP_ACCEPT: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 28u); break;
                case IR_SLEEP_MS: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 29u); break;
                case IR_TIME_MS: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 30u); break;
                case IR_TCP_TIMEOUT: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 31u); break;
                case IR_DL_OPEN: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 32u); break;
                case IR_DL_CLOSE: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 33u); break;
                case IR_FFI_CALL_NUM: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 34u); break;
                case IR_FFI_CALL_INT: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 35u); break;
                case IR_FFI_CALL_STR: ok = emit_u8(&fcode, SW_OP_SYS) && emit_u8(&fcode, 36u); break;
                case IR_POP: ok = emit_u8(&fcode, SW_OP_POP); break;
                case IR_HALT: ok = emit_u8(&fcode, SW_OP_HALT); break;
            }
        }
        ir_off[fn->code_count] = fcode.len;

        if (ok) {
            for (size_t k = 0; k < fix_count; k++) {
                size_t ppos = fixes[k].patch_pos;
                size_t target = ir_off[fixes[k].target_ir];
                int64_t rel = (int64_t)target - (int64_t)(ppos + 4);
                put32(fcode.data + ppos, (uint32_t)(int32_t)rel);
            }
            fn_starts[f] = (uint32_t)all_code.len;
            fn_lens[f] = (uint32_t)fcode.len;
            ok = buf_append(&all_code, fcode.data, fcode.len);
        }

        free(fixes);
        free(ir_off);
        free(fcode.data);
        if (!ok && !error->message[0]) b_err(error, 0, "Failed emitting SWBC function body");
    }

    if (ok) {
        size_t debug_bytes = line_count ? (8u + line_count * 8u) : 0u;
        size_t table_bytes = mod->func_count * SWB_FUNC_SIZE;
        size_t total = SWB_HEADER_SIZE + consts.len + table_bytes + all_code.len + debug_bytes;
        unsigned char *file = (unsigned char *)calloc(total, 1);
        if (!file) {
            b_err(error, 0, "Out of memory assembling SWBC file");
            ok = 0;
        } else {
            memcpy(file, "SWBC", 4);
            put16(file + 4, 1);
            put16(file + 6, 1);
            put32(file + 8, 0);
            put32(file + 12, (uint32_t)consts.len);
            put32(file + 16, (uint32_t)mod->func_count);
            put32(file + 20, (uint32_t)all_code.len);
            put32(file + 24, (uint32_t)debug_bytes);
            if (consts.len) memcpy(file + SWB_HEADER_SIZE, consts.data, consts.len);
            unsigned char *table = file + SWB_HEADER_SIZE + consts.len;
            for (size_t f = 0; f < mod->func_count; f++) {
                unsigned char *rec = table + f * SWB_FUNC_SIZE;
                put32(rec, name_ids[f]);
                put16(rec + 4, (uint16_t)mod->funcs[f].arity);
                put16(rec + 6, (uint16_t)mod->funcs[f].local_count);
                put32(rec + 8, fn_starts[f]);
                put32(rec + 12, fn_lens[f]);
                put16(rec + 16, 0);
            }
            if (all_code.len) memcpy(table + table_bytes, all_code.data, all_code.len);
            if (debug_bytes) {
                unsigned char *dbg = table + table_bytes + all_code.len;
                memcpy(dbg, "SWL1", 4);
                put32(dbg + 4, (uint32_t)line_count);
                for (size_t li = 0; li < line_count; li++) {
                    put32(dbg + 8 + li * 8, lines[li].offset);
                    put32(dbg + 8 + li * 8 + 4, lines[li].line);
                }
            }
            *out_bytes = file;
            *out_len = total;
        }
    }

    free(name_ids);
    free(fn_starts);
    free(fn_lens);
    free(consts.data);
    free(all_code.data);
    free(lines);
    return ok;
}

int sw_ir_emit_swb(const SwIrModule *mod, const char *output_path, SwAstError *error) {
    if (!mod || !output_path || !error) return 0;
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (!sw_ir_emit_swb_mem(mod, &bytes, &len, error)) return 0;
    FILE *fp = fopen(output_path, "wb");
    int ok = (fp && fwrite(bytes, 1, len, fp) == len && fclose(fp) == 0);
    if (!ok) b_err(error, 0, "Failed writing SWBC output file");
    free(bytes);
    return ok;
}
