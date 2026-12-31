#ifndef SHAAWI_AST_FRONTEND_H
#define SHAAWI_AST_FRONTEND_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    SW_AST_NUMBER,
    SW_AST_STRING,
    SW_AST_BOOL,
    SW_AST_NULL,
    SW_AST_INPUT,
    SW_AST_TIME,
    SW_AST_NAME,
    SW_AST_LIST,
    SW_AST_DICT,
    SW_AST_INDEX,
    SW_AST_CALL,
    SW_AST_UNARY,
    SW_AST_BINARY
} SwAstExprKind;

typedef enum {
    SW_AST_LET,
    SW_AST_VAR,
    SW_AST_PRINT,
    SW_AST_IF,
    SW_AST_TRY,
    SW_AST_THROW,
    SW_AST_WHILE,
    SW_AST_FOR_IN,
    SW_AST_FOR_RANGE,
    SW_AST_BREAK,
    SW_AST_CONTINUE,
    SW_AST_FUNCTION,
    SW_AST_RETURN,
    SW_AST_ASSIGN,
    SW_AST_INDEX_ASSIGN,
    SW_AST_EXPR_STMT
} SwAstStmtKind;

typedef enum {
    SW_AST_OP_NONE,
    SW_AST_OP_NEGATE,
    SW_AST_OP_NOT,
    SW_AST_OP_ADD,
    SW_AST_OP_SUBTRACT,
    SW_AST_OP_MULTIPLY,
    SW_AST_OP_DIVIDE,
    SW_AST_OP_REMAINDER,
    SW_AST_OP_EQUAL,
    SW_AST_OP_NOT_EQUAL,
    SW_AST_OP_LESS,
    SW_AST_OP_GREATER,
    SW_AST_OP_LESS_EQUAL,
    SW_AST_OP_GREATER_EQUAL,
    SW_AST_OP_AND,
    SW_AST_OP_OR,
    SW_AST_OP_BAND,
    SW_AST_OP_BOR,
    SW_AST_OP_BXOR,
    SW_AST_OP_SHL,
    SW_AST_OP_SHR,
    SW_AST_OP_BNOT
} SwAstOperator;

typedef struct SwAstExpr SwAstExpr;
typedef struct SwAstStmt SwAstStmt;

struct SwAstExpr {
    SwAstExprKind kind;
    int line;
    int column;
    char *text;
    int is_float;
    int64_t int_value;
    double number;
    int boolean;
    int op;
    SwAstExpr *left;
    SwAstExpr *right;
    SwAstExpr **items;
    SwAstExpr **values;
    size_t item_count;
};

struct SwAstStmt {
    SwAstStmtKind kind;
    int line;
    int column;
    char *name;
    SwAstExpr *target;
    SwAstExpr *expr;
    SwAstExpr *range_end;
    char **params;
    size_t param_count;
    SwAstStmt **then_items;
    SwAstStmt **else_items;
    size_t then_count;
    size_t else_count;
};

typedef struct {
    SwAstStmt **items;
    size_t count;
} SwAstProgram;

typedef struct {
    int line;
    int column;
    char message[256];
} SwAstError;

int sw_ast_parse(const char *source, SwAstProgram *out, SwAstError *error);
int sw_ast_check(const SwAstProgram *program, SwAstError *error);
void sw_ast_program_free(SwAstProgram *program);

#endif
