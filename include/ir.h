#ifndef SHAAWI_IR_H
#define SHAAWI_IR_H

#include "ast_frontend.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
    IR_CONST_INT,
    IR_CONST_FLOAT,
    IR_CONST_STR,
    IR_CONST_BOOL,
    IR_CONST_NULL,
    IR_LOAD,
    IR_STORE,
    IR_ADD,
    IR_SUB,
    IR_MUL,
    IR_DIV,
    IR_MOD,
    IR_BAND,
    IR_BOR,
    IR_BXOR,
    IR_SHL,
    IR_SHR,
    IR_BNOT,
    IR_NEG,
    IR_NOT,
    IR_EQ,
    IR_NE,
    IR_LT,
    IR_LE,
    IR_GT,
    IR_GE,
    IR_JMP,
    IR_JZ,
    IR_CALL,
    IR_RET,
    IR_RET_VOID,
    IR_MAKE_LIST,
    IR_MAKE_DICT,
    IR_GET_ITEM,
    IR_SET_ITEM,
    IR_ITER_INIT,
    IR_ITER_NEXT,
    IR_LEN,
    IR_PUSH,
    IR_POP_ITEM,
    IR_TYPEOF,
    IR_PRINT,
    IR_INPUT,
    IR_READ_FILE,
    IR_WRITE_FILE,
    IR_TIME,
    IR_RANDOM,
    IR_TO_STR,
    IR_TO_NUM,
    IR_JSON_DECODE,
    IR_JSON_ENCODE,
    IR_STR_SPLIT,
    IR_STR_CONTAINS,
    IR_STR_REPLACE,
    IR_STR_TRIM,
    IR_LIST_JOIN,
    IR_BYTE_LEN,
    IR_MATH_SQRT,
    IR_MATH_ABS,
    IR_MATH_ROUND,
    IR_MATH_POW,
    IR_FS_EXISTS,
    IR_FS_REMOVE,
    IR_FS_MKDIR,
    IR_FS_LIST_DIR,
    IR_OS_ENV,
    IR_OS_EXEC,
    IR_TCP_CONNECT,
    IR_TCP_SEND,
    IR_TCP_RECV,
    IR_TCP_CLOSE,
    IR_TCP_LISTEN,
    IR_TCP_ACCEPT,
    IR_SLEEP_MS,
    IR_TIME_MS,
    IR_TCP_TIMEOUT,
    IR_DL_OPEN,
    IR_DL_CLOSE,
    IR_FFI_CALL_NUM,
    IR_FFI_CALL_INT,
    IR_FFI_CALL_STR,
    IR_TRY_PUSH,
    IR_TRY_POP,
    IR_THROW,
    IR_POP,
    IR_HALT
} SwIrOp;

typedef struct {
    SwIrOp op;
    int line;
    int64_t i64;
    double f64;
    uint32_t arg1;
    uint32_t arg2;
    char *str;
} SwIrInstr;

typedef struct {
    char *name;
    uint32_t arity;
    uint32_t local_count;
    SwIrInstr *code;
    size_t code_count;
    size_t code_cap;
} SwIrFunc;

typedef struct {
    SwIrFunc *funcs;
    size_t func_count;
    size_t func_cap;
} SwIrModule;

int sw_ir_lower(const SwAstProgram *program, SwIrModule *out, SwAstError *error);
int sw_ir_verify(const SwIrModule *mod, SwAstError *error);
void sw_ir_dump(const SwIrModule *mod, FILE *out);
void sw_ir_module_free(SwIrModule *mod);

#endif
