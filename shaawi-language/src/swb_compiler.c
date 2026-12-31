#include "keywords.h"
#include "swb_compiler.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOURCE_LIMIT (1024u * 1024u)
#define OUTPUT_LIMIT (16u * 1024u * 1024u)
#define TOKEN_CAP 4096u
#define NAME_CAP 128u
#define SYMBOL_LIMIT 2048u
#define FUNCTION_LIMIT 1024u
#define LOOP_DEPTH_LIMIT 128u
#define EXPR_DEPTH_LIMIT 256u
#define BLOCK_DEPTH_LIMIT 128u
#define ERROR_CAP 512u
#define SWB_HEADER_SIZE 28u
#define FUNCTION_SIZE 18u

enum { T_EOF, T_NEWLINE, T_IDENT, T_NUMBER, T_STRING, T_LBRACE, T_RBRACE,
       T_LPAREN, T_RPAREN, T_LBRACKET, T_RBRACKET, T_COMMA, T_COLON, T_END, T_ASSIGN, T_PLUS, T_MINUS, T_STAR, T_SLASH,
       T_PERCENT, T_EQ, T_NE, T_LT, T_GT, T_LE, T_GE, T_AND, T_OR, T_NOT, T_BAD };
enum { OP_CONST=0x01, OP_LOAD_LOCAL=0x02, OP_STORE_LOCAL=0x03, OP_POP=0x04, OP_ADD=0x10,
       OP_SUB=0x11, OP_MUL=0x12, OP_DIV=0x13, OP_MOD=0x14, OP_NEG=0x15,
       OP_NOT=0x16, OP_EQ=0x20, OP_NE=0x21, OP_LT=0x22, OP_LE=0x23,
       OP_GT=0x24, OP_GE=0x25, OP_AND=0x28, OP_OR=0x29, OP_JUMP=0x30,
       OP_JUMP_IF_FALSE=0x31, OP_MAKE_LIST=0x40, OP_GET_INDEX=0x41, OP_SET_INDEX=0x42,
       OP_MAKE_DICT=0x43, OP_GET_ITEM=0x44, OP_SET_ITEM=0x45,
       OP_ITER_INIT=0x46, OP_ITER_NEXT=0x47, OP_LEN=0x48, OP_PUSH=0x49, OP_POP_ITEM=0x4a, OP_TYPEOF=0x4b,
       OP_CALL=0x50, OP_RETURN=0x51, OP_PRINT=0x60, OP_HALT=0xff };
enum { C_INT=0x01, C_FLOAT=0x02, C_STRING=0x03, C_BOOL=0x04 };
typedef enum { V_NUMBER, V_STRING, V_BOOL, V_LIST, V_DICT, V_ANY } ValueType;

typedef struct { int kind; char text[TOKEN_CAP]; size_t length; double number; int line, column; } Token;
typedef struct {
    const unsigned char *source; size_t length, offset; int line, column;
    Token current; char error[ERROR_CAP]; int error_line, error_column;
} Parser;
typedef struct { unsigned char *data; size_t length, capacity; } Buffer;
typedef struct { char name[NAME_CAP]; ValueType type; int mutable; uint16_t slot; int line; } Symbol;
typedef struct { char name[NAME_CAP]; uint32_t name_id; uint16_t argc, locals; int line; uint32_t start, length; Buffer code; } FunctionInfo;
typedef struct { uint16_t owner; size_t operand; char name[NAME_CAP]; uint8_t argc; int line; } PendingCall;
typedef struct { size_t *breaks, *continues; size_t break_count, continue_count, break_cap, continue_cap; size_t continue_target; int target_known; } LoopContext;

static Parser p;
static Buffer code, constants;
static Symbol symbols[SYMBOL_LIMIT];
static Symbol saved_main_symbols[SYMBOL_LIMIT];
static size_t symbol_count;
static uint32_t constant_count;
static uint16_t local_count;
static FunctionInfo functions[FUNCTION_LIMIT];
static size_t function_count;
static PendingCall *pending_calls;
static size_t pending_count, pending_capacity;
static uint16_t current_function;
static unsigned block_depth;
static unsigned expr_depth;
static LoopContext loop_stack[LOOP_DEPTH_LIMIT];
static size_t loop_depth;

static void fail_at(int line, int column, const char *message) {
    if (p.error[0]) return;
    (void)snprintf(p.error, sizeof(p.error), "%s", message);
    p.error_line = line; p.error_column = column;
}
static void fail_token(const char *message) { fail_at(p.current.line, p.current.column, message); }

static int reserve(Buffer *b, size_t extra) {
    if (extra > OUTPUT_LIMIT || b->length > OUTPUT_LIMIT - extra) { fail_token("Compiled output exceeds the 16 MiB limit"); return 0; }
    size_t need = b->length + extra;
    if (need <= b->capacity) return 1;
    size_t cap = b->capacity ? b->capacity : 256;
    while (cap < need) {
        if (cap > OUTPUT_LIMIT / 2) { cap = OUTPUT_LIMIT; break; }
        cap *= 2;
    }
    unsigned char *next = (unsigned char *)realloc(b->data, cap);
    if (!next) { fail_token("Out of memory while generating SWB"); return 0; }
    b->data = next; b->capacity = cap; return 1;
}
static int append(Buffer *b, const void *data, size_t n) {
    if (!reserve(b, n)) return 0;
    if (n) memcpy(b->data + b->length, data, n);
    b->length += n; return 1;
}
static int emit_byte(unsigned char x) { return append(&code, &x, 1); }
static int emit_u16(unsigned x) { unsigned char a[2]={(unsigned char)x,(unsigned char)(x>>8)}; return append(&code,a,2); }
static int emit_u32(unsigned char *dst, uint32_t x) { dst[0]=(unsigned char)x; dst[1]=(unsigned char)(x>>8); dst[2]=(unsigned char)(x>>16); dst[3]=(unsigned char)(x>>24); return 1; }
static int emit_code_u32(uint32_t x) { unsigned char a[4]; emit_u32(a,x); return append(&code,a,4); }
static void put16(unsigned char *dst, uint16_t x) { dst[0]=(unsigned char)x; dst[1]=(unsigned char)(x>>8); }
static void put32(unsigned char *dst, uint32_t x) { (void)emit_u32(dst,x); }
static void put64(unsigned char *dst, uint64_t x) { put32(dst,(uint32_t)x); put32(dst+4,(uint32_t)(x>>32)); }

static int is_ident_start(unsigned c) { return c=='_' || (c<0x80 && isalpha((int)c)) || c>=0x80; }
static int is_ident_part(unsigned c) { return c=='_' || (c<0x80 && isalnum((int)c)) || c>=0x80; }
static int peek(size_t ahead) { return p.offset+ahead < p.length ? p.source[p.offset+ahead] : -1; }
/* Numeric literals accept ASCII digits and Arabic-Indic U+0660..U+0669.
   Persian digits U+06F0..U+06F9 are deliberately rejected. */
static int source_digit(size_t offset, int *value, size_t *bytes) {
    if (offset >= p.length) return 0;
    unsigned char a = p.source[offset];
    if (a >= '0' && a <= '9') { *value = a - '0'; *bytes = 1; return 1; }
    if (offset + 1 < p.length) {
        unsigned char b = p.source[offset + 1];
        if (a == 0xD9 && b >= 0xA0 && b <= 0xA9) { *value = b - 0xA0; *bytes = 2; return 1; }
        if (a == 0xDB && b >= 0xB0 && b <= 0xB9) { *value = -1; *bytes = 2; return 2; }
    }
    return 0;
}
static int take(void) {
    if (p.offset >= p.length) return -1;
    int c=p.source[p.offset++];
    if (c=='\n') { p.line++; p.column=1; } else p.column++;
    return c;
}
static Token token(int kind, int line, int column) {
    Token t; memset(&t,0,sizeof(t)); t.kind=kind; t.line=line; t.column=column; return t;
}
static Token scan(void) {
    while (peek(0)==' ' || peek(0)=='\t' || peek(0)=='\r') (void)take();
    int line=p.line, column=p.column, c=peek(0);
    if (c<0) return token(T_EOF,line,column);
    if (c=='\n') { (void)take(); return token(T_NEWLINE,line,column); }
    if (c=='#') { while (peek(0)>=0 && peek(0)!='\n') (void)take(); return scan(); }
    if (c=='"' || c=='\'') {
        int quote=take(); Token t=token(T_STRING,line,column);
        while (peek(0)>=0 && peek(0)!=quote && peek(0)!='\n') {
            int ch=take();
            if (ch=='\\') {
                int esc=peek(0); if (esc<0) break; (void)take();
                ch=esc=='n'?'\n':esc=='t'?'\t':esc;
            }
            if (t.length+1>=sizeof(t.text)) { fail_at(line,column,"String literal exceeds the 4095-byte compiler limit"); return token(T_BAD,line,column); }
            t.text[t.length++]=(char)ch;
        }
        if (peek(0)!=quote) { fail_at(line,column,"Unclosed string literal / نص غير مغلق"); return token(T_BAD,line,column); }
        (void)take(); t.text[t.length]=0; return t;
    }
    int digit_value = 0; size_t digit_bytes = 0;
    int digit_kind = source_digit(p.offset, &digit_value, &digit_bytes);
    if (digit_kind == 2) { fail_at(line,column,"Persian digits U+06F0..U+06F9 are not supported; use 0-9 or ٠-٩"); return token(T_BAD,line,column); }
    if (digit_kind == 1) {
        Token t=token(T_NUMBER,line,column); int dot=0;
        for (;;) {
            int value = 0; size_t bytes = 0;
            int kind = source_digit(p.offset, &value, &bytes);
            if (kind == 2) { fail_at(p.line,p.column,"Persian digits U+06F0..U+06F9 are not supported; use 0-9 or ٠-٩"); return token(T_BAD,line,column); }
            if (kind == 1) {
                (void)take(); if (bytes == 2) (void)take();
                if (t.length+1>=sizeof(t.text)) { fail_at(line,column,"Numeric literal is too long"); return token(T_BAD,line,column); }
                t.text[t.length++]=(char)('0'+value); continue;
            }
            if (!dot && peek(0)=='.') { (void)take(); dot=1; if (t.length+1>=sizeof(t.text)) { fail_at(line,column,"Numeric literal is too long"); return token(T_BAD,line,column); } t.text[t.length++]='.'; continue; }
            break;
        }
        t.text[t.length]=0; t.number=strtod(t.text,NULL); return t;
    }
    if (is_ident_start((unsigned)c)) {
        Token t=token(T_IDENT,line,column);
        while (peek(0)>=0 && is_ident_part((unsigned)peek(0))) {
            int iv = 0; size_t ib = 0;
            if (source_digit(p.offset, &iv, &ib) == 2) { fail_at(p.line,p.column,"Persian digits U+06F0..U+06F9 are not supported; use 0-9 or ٠-٩"); return token(T_BAD,line,column); }
            int ch=take();
            if (t.length+1>=sizeof(t.text)) { fail_at(line,column,"Identifier is too long"); return token(T_BAD,line,column); }
            t.text[t.length++]=(char)ch;
        }
        t.text[t.length]=0; sw_fold_keyword(t.text); return t;
    }
    (void)take(); Token t=token(T_BAD,line,column); t.text[0]=(char)c; t.length=1;
    switch (c) {
        case '{': t.kind=T_LBRACE; break; case '}': t.kind=T_RBRACE; break;
        case '(': t.kind=T_LPAREN; break; case ')': t.kind=T_RPAREN; break;
        case '[': t.kind=T_LBRACKET; break; case ']': t.kind=T_RBRACKET; break;
        case ':': t.kind=T_COLON; break;
        case ',': t.kind=T_COMMA; break;
        case '+': t.kind=T_PLUS; break; case '-': t.kind=T_MINUS; break;
        case '*': t.kind=T_STAR; break; case '/': t.kind=T_SLASH; break; case '%': t.kind=T_PERCENT; break;
        case '=': if (peek(0)=='=') { (void)take(); t.kind=T_EQ; strcpy(t.text,"=="); t.length=2; } else t.kind=T_ASSIGN; break;
        case '!': if (peek(0)=='=') { (void)take(); t.kind=T_NE; strcpy(t.text,"!="); t.length=2; } else t.kind=T_NOT; break;
        case '<': if (peek(0)=='=') { (void)take(); t.kind=T_LE; strcpy(t.text,"<="); t.length=2; } else t.kind=T_LT; break;
        case '>': if (peek(0)=='=') { (void)take(); t.kind=T_GE; strcpy(t.text,">="); t.length=2; } else t.kind=T_GT; break;
        case '&': if (peek(0)=='&') { (void)take(); t.kind=T_AND; strcpy(t.text,"&&"); t.length=2; } break;
        case '|': if (peek(0)=='|') { (void)take(); t.kind=T_OR; strcpy(t.text,"||"); t.length=2; } break;
    }
    if (t.kind==T_BAD) fail_at(line,column,"Unknown character / رمز غير معروف");
    return t;
}
static void advance(void) { p.current=scan(); }
static int word(const char *s) { return p.current.kind==T_IDENT && strcmp(p.current.text,s)==0; }
static int match_word(const char *a,const char *b) { if (word(a)||word(b)) { advance(); return 1; } return 0; }
static int match(int kind) { if (p.current.kind!=kind) return 0; advance(); return 1; }
static int expect(int kind,const char *message) { if (!match(kind)) { fail_token(message); return 0; } return 1; }
static void skip_newlines(void) { while (p.current.kind==T_NEWLINE) advance(); }
static int lookup(const char *name) { for (size_t i=0;i<symbol_count;i++) if (!strcmp(symbols[i].name,name)) return (int)i; return -1; }
static int function_lookup(const char *name) { for (size_t i=0;i<function_count;i++) if (!strcmp(functions[i].name,name)) return (int)i; return -1; }
static void add_pending_call(uint16_t owner,size_t operand,const char *name,unsigned argc,int line) {
    if (pending_count==pending_capacity) {
        size_t next= pending_capacity ? pending_capacity*2 : 32;
        if (next>65536 || next>SIZE_MAX/sizeof(*pending_calls)) { fail_token("Too many function calls in source"); return; }
        PendingCall *pnext=(PendingCall *)realloc(pending_calls,next*sizeof(*pending_calls));
        if (!pnext) { fail_token("Out of memory recording function calls"); return; }
        pending_calls=pnext; pending_capacity=next;
    }
    PendingCall *call=&pending_calls[pending_count++]; call->owner=owner; call->operand=operand;
    (void)snprintf(call->name,sizeof(call->name),"%s",name); call->argc=(uint8_t)argc; call->line=line;
}

static int valid_utf8(const unsigned char *s,size_t n) {
    size_t i=0;
    while (i<n) {
        unsigned c=s[i++]; if (c<0x80) continue;
        unsigned cp; size_t more;
        if (c>=0xc2 && c<=0xdf) { cp=c&0x1f; more=1; }
        else if (c>=0xe0 && c<=0xef) { cp=c&0x0f; more=2; }
        else if (c>=0xf0 && c<=0xf4) { cp=c&0x07; more=3; }
        else return 0;
        if (i+more>n) return 0;
        for (size_t j=0;j<more;j++) { unsigned d=s[i++]; if ((d&0xc0)!=0x80) return 0; cp=(cp<<6)|(d&0x3f); }
        if ((more==1&&cp<0x80)||(more==2&&cp<0x800)||(more==3&&cp<0x10000)||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff)) return 0;
    }
    return 1;
}
static int add_constant(unsigned tag,const void *value,size_t n,uint32_t *id) {
    if (constant_count==UINT32_MAX) { fail_token("Constant table exceeds SWBC limits"); return 0; }
    *id=constant_count++;
    if (!append(&constants,&tag,1)) return 0;
    if (tag==C_STRING) { if (n>UINT32_MAX) { fail_token("String literal exceeds SWBC limits"); return 0; } unsigned char len[4]; put32(len,(uint32_t)n); return append(&constants,len,4)&&append(&constants,value,n); }
    return append(&constants,value,n);
}
static int emit_constant(uint32_t id) { return emit_byte(OP_CONST)&&emit_code_u32(id); }
static int emit_bool_constant(int value) {
    unsigned char raw=(unsigned char)(value!=0); uint32_t id;
    return add_constant(C_BOOL,&raw,1,&id)&&emit_constant(id);
}
static int emit_int_constant(int64_t value) {
    unsigned char raw[8]; uint32_t id; put64(raw,(uint64_t)value);
    return add_constant(C_INT,raw,8,&id)&&emit_constant(id);
}
static int emit_null_constant(void) {
    uint32_t id; return add_constant(0x05,NULL,0,&id)&&emit_constant(id);
}
static int emit_string_constant(const char *s,size_t n) {
    if (!valid_utf8((const unsigned char *)s,n)) { fail_token("String literal is not valid UTF-8"); return 0; }
    uint32_t id; return add_constant(C_STRING,s,n,&id)&&emit_constant(id);
}
static int emit_number(const Token *t) {
    if (strchr(t->text,'.')) {
        errno=0; char *end=NULL; double d=strtod(t->text,&end);
        if (errno==ERANGE || !end || *end || !isfinite(d)) { fail_at(t->line,t->column,"Floating-point literal is out of range"); return 0; }
        uint64_t bits; unsigned char raw[8]; memcpy(&bits,&d,8); put64(raw,bits);
        uint32_t id; return add_constant(C_FLOAT,raw,8,&id)&&emit_constant(id);
    }
    errno=0; char *end=NULL; long long value=strtoll(t->text,&end,10);
    if (errno==ERANGE || !end || *end) { fail_at(t->line,t->column,"Integer literal is outside the signed 64-bit range"); return 0; }
    unsigned char raw[8]; put64(raw,(uint64_t)(int64_t)value);
    uint32_t id; return add_constant(C_INT,raw,8,&id)&&emit_constant(id);
}
static int precedence(int kind) {
    switch (kind) { case T_OR: return 1; case T_AND: return 2;
        case T_EQ: case T_NE: case T_LT: case T_GT: case T_LE: case T_GE: return 3;
        case T_PLUS: case T_MINUS: return 4; case T_STAR: case T_SLASH: case T_PERCENT: return 5; default: return 0; }
}
static int current_operator(void) {
    if (word("and")) return T_AND;
    if (word("or")) return T_OR;
    return p.current.kind;
}
static unsigned opcode_for(int op) {
    switch (op) { case T_PLUS:return OP_ADD; case T_MINUS:return OP_SUB; case T_STAR:return OP_MUL; case T_SLASH:return OP_DIV; case T_PERCENT:return OP_MOD; case T_EQ:return OP_EQ; case T_NE:return OP_NE; case T_LT:return OP_LT; case T_LE:return OP_LE; case T_GT:return OP_GT; case T_GE:return OP_GE; case T_AND:return OP_AND; case T_OR:return OP_OR; default:return 0; }
}
static int compatible_order(ValueType a,ValueType b) { return (a==V_ANY||b==V_ANY)||(a==V_NUMBER&&b==V_NUMBER)||(a==V_STRING&&b==V_STRING); }
static ValueType parse_expression(int min_prec);
static ValueType parse_primary(void);
static size_t emit_jump(unsigned char op);
static void patch_jump(size_t operand,size_t target);
static ValueType parse_primary(void) {
    Token t=p.current;
    if (match(T_NUMBER)) { (void)emit_number(&t); return V_NUMBER; }
    if (match(T_STRING)) { (void)emit_string_constant(t.text,t.length); return V_STRING; }
    if (match(T_LPAREN)) { ValueType type=parse_expression(1); (void)expect(T_RPAREN,"Expected ) / توقعت قوس إغلاق"); return type; }
    if (match(T_LBRACKET)) {
        unsigned count=0;
        skip_newlines();
        if (p.current.kind!=T_RBRACKET) {
            do {
                skip_newlines();
                if (p.current.kind==T_RBRACKET) break;
                (void)parse_expression(1);
                if (++count>UINT16_MAX) { fail_at(t.line,t.column,"List literal exceeds 65535 items"); return V_LIST; }
                skip_newlines();
            } while(match(T_COMMA));
        }
        skip_newlines();
        (void)expect(T_RBRACKET,"Expected ] after list items"); (void)emit_byte(OP_MAKE_LIST); (void)emit_u16(count); return V_LIST;
    }
    if (match(T_LBRACE)) {
        unsigned count=0;
        skip_newlines();
        if (p.current.kind!=T_RBRACE) {
            do {
                skip_newlines();
                if (p.current.kind==T_RBRACE) break;
                (void)parse_expression(1);
                skip_newlines();
                (void)expect(T_COLON,"Expected : between dictionary key and value");
                skip_newlines();
                (void)parse_expression(1);
                if (++count>UINT16_MAX) { fail_at(t.line,t.column,"Dictionary literal exceeds 65535 entries"); return V_DICT; }
                skip_newlines();
            } while(match(T_COMMA));
        }
        skip_newlines();
        (void)expect(T_RBRACE,"Expected } after dictionary entries"); (void)emit_byte(OP_MAKE_DICT); (void)emit_u16(count); return V_DICT;
    }
    if (p.current.kind==T_MINUS || p.current.kind==T_NOT || word("ليس") || word("not")) {
        int op=p.current.kind; advance();
        if (op==T_MINUS && p.current.kind==T_NUMBER && strcmp(p.current.text,"9223372036854775808")==0) {
            advance(); (void)emit_int_constant(INT64_MIN);
            return V_NUMBER;
        }
        ValueType inner=parse_expression(6);
        if (op==T_MINUS) { if (inner!=V_NUMBER&&inner!=V_ANY) fail_at(t.line,t.column,"Unary minus expects a number"); (void)emit_byte(OP_NEG); return inner==V_ANY?V_ANY:V_NUMBER; }
        (void)emit_byte(OP_NOT); return V_BOOL;
    }
    if (p.current.kind==T_IDENT) {
        advance();
        if (!strcmp(t.text,"صح")||!strcmp(t.text,"true")||!strcmp(t.text,"خطأ")||!strcmp(t.text,"خطا")||!strcmp(t.text,"false")) {
            unsigned char raw=(unsigned char)(!strcmp(t.text,"صح")||!strcmp(t.text,"true")); uint32_t id;
            if (add_constant(C_BOOL,&raw,1,&id)) (void)emit_constant(id);
            return V_BOOL;
        }
        if (!strcmp(t.text,"فارغ")||!strcmp(t.text,"null")) { (void)emit_null_constant(); return V_ANY; }
        if (match(T_LPAREN)) {
            if (t.length>=NAME_CAP) { fail_at(t.line,t.column,"Function name exceeds the compiler limit"); return V_ANY; }
            unsigned argc=0;
            if (!match(T_RPAREN)) {
                do {
                    (void)parse_expression(1);
                    argc++;
                    if (argc>UINT8_MAX) { fail_at(t.line,t.column,"A function call supports at most 255 arguments"); return V_ANY; }
                } while (match(T_COMMA));
                (void)expect(T_RPAREN,"Expected ) after function arguments");
            }
            if (!strcmp(t.text,"طول")||!strcmp(t.text,"len")) {
                if (argc!=1) { fail_at(t.line,t.column,"len / طول expects 1 argument"); return V_ANY; }
                (void)emit_byte(OP_LEN); return V_NUMBER;
            }
            if (!strcmp(t.text,"أضف")||!strcmp(t.text,"اضف")||!strcmp(t.text,"push")) {
                if (argc!=2) { fail_at(t.line,t.column,"push / أضف expects 2 arguments (list, value)"); return V_ANY; }
                (void)emit_byte(OP_PUSH); return V_NUMBER;
            }
            if (!strcmp(t.text,"احذف")||!strcmp(t.text,"pop")) {
                if (argc!=1) { fail_at(t.line,t.column,"pop / احذف expects 1 argument (list)"); return V_ANY; }
                (void)emit_byte(OP_POP_ITEM); return V_ANY;
            }
            if (!strcmp(t.text,"نوع")||!strcmp(t.text,"type")) {
                if (argc!=1) { fail_at(t.line,t.column,"type / نوع expects 1 argument"); return V_ANY; }
                (void)emit_byte(OP_TYPEOF); return V_STRING;
            }
            int known=function_lookup(t.text);
            if (known==0) fail_at(t.line,t.column,"main is the program entry point and cannot be called");
            if (known>=0 && functions[known].argc!=argc) fail_at(t.line,t.column,"Function argument count does not match its declaration");
            (void)emit_byte(OP_CALL);
            size_t operand=code.length;
            (void)emit_u16(known>=0?(unsigned)known:0u); (void)emit_byte((unsigned char)argc);
            if (known<0) add_pending_call(current_function,operand,t.text,argc,t.line);
            return V_ANY;
        }
        int id=lookup(t.text);
        if (id<0) {
            if (!strcmp(t.text,"طول")||!strcmp(t.text,"len")) {
                if (expr_depth>=EXPR_DEPTH_LIMIT) { fail_token("Expression nesting exceeds the compiler limit / عمق تداخل الأقواس والتعبيرات تجاوز الحد المسموح"); return V_NUMBER; }
                expr_depth++; (void)parse_primary(); expr_depth--;
                (void)emit_byte(OP_LEN); return V_NUMBER;
            }
            if (!strcmp(t.text,"احذف")||!strcmp(t.text,"pop")) {
                if (expr_depth>=EXPR_DEPTH_LIMIT) { fail_token("Expression nesting exceeds the compiler limit / عمق تداخل الأقواس والتعبيرات تجاوز الحد المسموح"); return V_ANY; }
                expr_depth++; (void)parse_primary(); expr_depth--;
                (void)emit_byte(OP_POP_ITEM); return V_ANY;
            }
            if (!strcmp(t.text,"نوع")||!strcmp(t.text,"type")) {
                if (expr_depth>=EXPR_DEPTH_LIMIT) { fail_token("Expression nesting exceeds the compiler limit / عمق تداخل الأقواس والتعبيرات تجاوز الحد المسموح"); return V_STRING; }
                expr_depth++; (void)parse_primary(); expr_depth--;
                (void)emit_byte(OP_TYPEOF); return V_STRING;
            }
            fail_at(t.line,t.column,"Unknown variable / متغير غير معرّف"); return V_ANY;
        }
        (void)emit_byte(OP_LOAD_LOCAL); (void)emit_u16(symbols[id].slot); ValueType type=symbols[id].type;
        while (match(T_LBRACKET)) {
            ValueType it=parse_expression(1); (void)expect(T_RBRACKET,"Expected ] after index");
            (void)it; (void)emit_byte(OP_GET_ITEM); type=V_ANY;
        }
        return type;
    }
    fail_token("Expected value / توقعت قيمة أو متغيراً"); return V_NUMBER;
}
static ValueType parse_expression(int min_prec) {
    if (expr_depth>=EXPR_DEPTH_LIMIT) { fail_token("Expression nesting exceeds the compiler limit / عمق تداخل الأقواس والتعبيرات تجاوز الحد المسموح"); return V_NUMBER; }
    expr_depth++;
    ValueType left=parse_primary();
    while (!p.error[0]) {
        int op=current_operator(), prec=precedence(op);
        if (!prec || prec<min_prec) break;
        advance();
        if (op==T_AND||op==T_OR) {
            if (left!=V_BOOL&&left!=V_ANY) fail_at(p.current.line,p.current.column,"Logical operators require booleans or dynamic function results");
            if (op==T_AND) {
                size_t false_jump=emit_jump(OP_JUMP_IF_FALSE);
                ValueType right=parse_expression(prec+1);
                if (right!=V_BOOL&&right!=V_ANY) fail_at(p.current.line,p.current.column,"Logical operators require booleans or dynamic function results");
                (void)emit_byte(OP_NOT); (void)emit_byte(OP_NOT);
                size_t end_jump=emit_jump(OP_JUMP);
                patch_jump(false_jump,code.length); (void)emit_bool_constant(0); patch_jump(end_jump,code.length);
            } else {
                (void)emit_byte(OP_NOT);
                size_t true_jump=emit_jump(OP_JUMP_IF_FALSE);
                ValueType right=parse_expression(prec+1);
                if (right!=V_BOOL&&right!=V_ANY) fail_at(p.current.line,p.current.column,"Logical operators require booleans or dynamic function results");
                (void)emit_byte(OP_NOT); (void)emit_byte(OP_NOT);
                size_t end_jump=emit_jump(OP_JUMP);
                patch_jump(true_jump,code.length); (void)emit_bool_constant(1); patch_jump(end_jump,code.length);
            }
            left=V_BOOL; continue;
        }
        ValueType right=parse_expression(prec+1); ValueType result=V_NUMBER;
        if (op==T_EQ||op==T_NE) {
            if (!(left==right||left==V_ANY||right==V_ANY)) fail_at(p.current.line,p.current.column,"Equality operands must have compatible types");
            result=V_BOOL;
        } else if (op==T_LT||op==T_LE||op==T_GT||op==T_GE) {
            if (!compatible_order(left,right)) fail_at(p.current.line,p.current.column,"Ordered comparison requires two numbers or two strings");
            result=V_BOOL;
        } else if (op==T_PLUS&&(left==V_STRING||right==V_STRING)) result=V_STRING;
        else if (op==T_PLUS&&(left==V_ANY||right==V_ANY)) result=V_ANY;
        else if (left==V_ANY||right==V_ANY) result=V_ANY;
        else if (left!=V_NUMBER||right!=V_NUMBER) fail_at(p.current.line,p.current.column,"Arithmetic operators require numbers (except string +)");
        (void)emit_byte((unsigned char)opcode_for(op)); left=result;
    }
    expr_depth--;
    return left;
}
static size_t emit_jump(unsigned char op) {
    size_t operand=code.length+1; (void)emit_byte(op); (void)emit_code_u32(0); return operand;
}
static void patch_jump(size_t operand,size_t target) {
    if (operand+4>code.length) { fail_token("Internal error patching branch"); return; }
    int64_t rel=(int64_t)target-(int64_t)(operand+4);
    if (rel<INT32_MIN||rel>INT32_MAX) { fail_token("Conditional branch exceeds SWBC limits"); return; }
    uint32_t bits=(uint32_t)(int32_t)rel; put32(code.data+operand,bits);
}
static LoopContext *begin_loop(int target_known,size_t target) {
    if (loop_depth>=LOOP_DEPTH_LIMIT) { fail_token("Loop nesting exceeds the compiler limit"); return NULL; }
    LoopContext *loop=&loop_stack[loop_depth++]; memset(loop,0,sizeof(*loop)); loop->target_known=target_known; loop->continue_target=target; return loop;
}
static void loop_add_site(size_t **sites,size_t *count,size_t *capacity,size_t site) {
    if (*count==*capacity) {
        size_t next=*capacity?*capacity*2:8;
        if (next>65536 || next>SIZE_MAX/sizeof(**sites)) { fail_token("Too many break/continue statements"); return; }
        size_t *grown=(size_t *)realloc(*sites,next*sizeof(**sites));
        if (!grown) { fail_token("Out of memory recording loop branches"); return; }
        *sites=grown; *capacity=next;
    }
    (*sites)[(*count)++]=site;
}
static void finish_loop(size_t end) {
    if (!loop_depth) { fail_token("Internal loop stack error"); return; }
    LoopContext *loop=&loop_stack[--loop_depth];
    for (size_t i=0;i<loop->break_count;i++) patch_jump(loop->breaks[i],end);
    if (loop->target_known) for (size_t i=0;i<loop->continue_count;i++) patch_jump(loop->continues[i],loop->continue_target);
    free(loop->breaks); free(loop->continues); memset(loop,0,sizeof(*loop));
}
static int parse_statement(void);
static int parse_block(void) {
    if (!expect(T_LBRACE,"Expected { / أضف قوس بداية الكتلة")) return 0;
    if (block_depth>=BLOCK_DEPTH_LIMIT) { fail_token("Block nesting exceeds the compiler limit / عمق تداخل الكتل تجاوز الحد المسموح"); return 0; }
    block_depth++;
    skip_newlines();
    while (!p.error[0]&&p.current.kind!=T_EOF&&p.current.kind!=T_RBRACE) {
        if (!parse_statement()) { block_depth--; return 0; }
        if (p.current.kind!=T_NEWLINE&&p.current.kind!=T_RBRACE&&p.current.kind!=T_EOF&&!p.error[0]) { fail_token("Expected end of line / ابدأ التعليمة التالية بسطر جديد"); block_depth--; return 0; }
        skip_newlines();
    }
    int ok=expect(T_RBRACE,"Unclosed block / الكتلة تحتاج إلى }"); block_depth--; return ok;
}
static int parse_end_block(void) {
    if (block_depth>=BLOCK_DEPTH_LIMIT) { fail_token("Block nesting exceeds the compiler limit / عمق تداخل الكتل تجاوز الحد المسموح"); return 0; }
    block_depth++; skip_newlines();
    while (!p.error[0]&&p.current.kind!=T_EOF&&!word("end")&&!word("نهاية")) {
        if (!parse_statement()) { block_depth--; return 0; }
        if (p.current.kind!=T_NEWLINE&&p.current.kind!=T_EOF&&!word("end")&&!word("نهاية")&&!p.error[0]) { fail_token("Expected a new line or نهاية"); block_depth--; return 0; }
        skip_newlines();
    }
    int ok=match_word("end","نهاية");
    if (!ok) fail_token("Unclosed block / أضف نهاية أو }");
    block_depth--; return ok;
}
static int parse_control_body(void) {
    skip_newlines();
    if (p.current.kind==T_LBRACE) return parse_block();
    return parse_end_block();
}
static int parse_scoped_body(void) {
    size_t saved=symbol_count; int ok=parse_control_body(); symbol_count=saved; return ok;
}
static int parse_if_branch_body(int *saw_else) {
    *saw_else = 0;
    skip_newlines();
    if (p.current.kind==T_LBRACE) { size_t scope=symbol_count; int ok=parse_block(); symbol_count=scope; return ok; }
    size_t saved=symbol_count;
    if (block_depth>=BLOCK_DEPTH_LIMIT) { fail_token("Block nesting exceeds the compiler limit / عمق تداخل الكتل تجاوز الحد المسموح"); return 0; }
    block_depth++;
    while (!p.error[0]&&p.current.kind!=T_EOF&&!word("end")&&!word("نهاية")&&!word("وإلا")&&!word("والا")&&!word("else")) {
        if (!parse_statement()) { block_depth--; symbol_count=saved; return 0; }
        if (p.current.kind!=T_NEWLINE&&p.current.kind!=T_EOF&&!word("end")&&!word("نهاية")&&!word("وإلا")&&!word("والا")&&!word("else")&&!p.error[0]) {
            fail_token("Expected a new line, والا, or نهاية");
            block_depth--; symbol_count=saved; return 0;
        }
        skip_newlines();
    }
    block_depth--;
    symbol_count=saved;
    if (match_word("وإلا","والا")||match_word("else","else")) { *saw_else = 1; return 1; }
    if (match_word("end","نهاية")) return 1;
    fail_token("Unclosed if block / أضف نهاية أو }");
    return 0;
}
static void parse_if_after_keyword(void) {
    (void)parse_expression(1);
    size_t false_jump=emit_jump(OP_JUMP_IF_FALSE);
    int saw_else=0;
    if (!parse_if_branch_body(&saw_else)) return;
    if (saw_else) {
        size_t end_jump=emit_jump(OP_JUMP);
        patch_jump(false_jump,code.length);
        skip_newlines();
        if (match_word("اذا","إذا")||match_word("if","if")) parse_if_after_keyword();
        else (void)parse_scoped_body();
        patch_jump(end_jump,code.length);
    } else {
        Parser after_block=p;
        skip_newlines();
        if (match_word("وإلا","والا")||match_word("else","else")) {
            size_t end_jump=emit_jump(OP_JUMP);
            patch_jump(false_jump,code.length);
            skip_newlines();
            if (match_word("اذا","إذا")||match_word("if","if")) parse_if_after_keyword();
            else (void)parse_scoped_body();
            patch_jump(end_jump,code.length);
        } else { p=after_block; patch_jump(false_jump,code.length); }
    }
}
static int allocate_local(void) {
    if (local_count==UINT16_MAX) { fail_token("Too many local variables"); return -1; }
    return (int)local_count++;
}
static int parse_function_decl(void) {
    if (block_depth||current_function) { fail_token("Function declarations are allowed only at top level"); return 0; }
    if (p.current.kind!=T_IDENT) { fail_token("Expected function name after func / اكتب اسم الدالة"); return 0; }
    Token name=p.current; advance();
    if (name.length>=NAME_CAP) { fail_at(name.line,name.column,"Function name exceeds the compiler limit"); return 0; }
    if (!valid_utf8((const unsigned char *)name.text,name.length)) { fail_at(name.line,name.column,"Function name is not valid UTF-8"); return 0; }
    if (!strcmp(name.text,"main")) { fail_at(name.line,name.column,"The name main is reserved"); return 0; }
    for (size_t i=1;i<function_count;i++) if (!strcmp(functions[i].name,name.text)) { fail_at(name.line,name.column,"Function already declared / الدالة معرّفة مسبقاً"); return 0; }
    if (function_count>=FUNCTION_LIMIT) { fail_at(name.line,name.column,"Too many functions"); return 0; }
    if (!expect(T_LPAREN,"Expected ( after function name")) return 0;
    char parameters[UINT8_MAX][NAME_CAP]; uint16_t argc=0;
    if (p.current.kind!=T_RPAREN) {
        do {
            if (p.current.kind!=T_IDENT) { fail_token("Expected parameter name"); return 0; }
            Token arg=p.current; advance();
            if (arg.length>=NAME_CAP) { fail_at(arg.line,arg.column,"Parameter name exceeds the compiler limit"); return 0; }
            for (uint16_t i=0;i<argc;i++) if (!strcmp(parameters[i],arg.text)) { fail_at(arg.line,arg.column,"Duplicate parameter name"); return 0; }
            if (argc==UINT8_MAX) { fail_at(arg.line,arg.column,"A function may have at most 255 parameters"); return 0; }
            memcpy(parameters[argc],arg.text,arg.length+1); argc++;
        } while (match(T_COMMA));
    }
    if (!expect(T_RPAREN,"Expected ) after function parameters")) return 0;
    uint32_t name_id;
    if (!add_constant(C_STRING,name.text,name.length,&name_id)) return 0;
    size_t id=function_count++;
    FunctionInfo *fn=&functions[id]; memset(fn,0,sizeof(*fn));
    memcpy(fn->name,name.text,name.length+1); fn->name_id=name_id; fn->argc=argc; fn->line=name.line;
    Buffer main_code=code; code=(Buffer){0};
    memcpy(saved_main_symbols,symbols,sizeof(symbols)); size_t main_symbol_count=symbol_count; uint16_t main_local_count=local_count;
    memset(symbols,0,sizeof(symbols)); symbol_count=0; local_count=0; current_function=(uint16_t)id;
    for (uint16_t i=0;i<argc&&!p.error[0];i++) {
        Symbol *s=&symbols[symbol_count++]; memcpy(s->name,parameters[i],NAME_CAP); s->type=V_ANY; s->mutable=1; s->slot=(uint16_t)local_count++;
    }
    int ok=parse_control_body();
    if (ok&&!p.error[0]) { (void)emit_null_constant(); (void)emit_byte(OP_RETURN); }
    fn->locals=local_count; fn->code=code; code=main_code;
    memcpy(symbols,saved_main_symbols,sizeof(symbols)); symbol_count=main_symbol_count; local_count=main_local_count; current_function=0;
    return ok&&!p.error[0];
}
static int parse_while_statement(void) {
    size_t condition_start=code.length;
    (void)parse_expression(1);
    size_t exit_jump=emit_jump(OP_JUMP_IF_FALSE);
    LoopContext *loop=begin_loop(1,condition_start); if (!loop) return 0;
    if (!parse_scoped_body()) { finish_loop(code.length); return 0; }
    size_t back=emit_jump(OP_JUMP); patch_jump(back,condition_start);
    size_t end=code.length; patch_jump(exit_jump,end); finish_loop(end);
    return !p.error[0];
}
static int parse_range_for_statement(void) {
    if (p.current.kind!=T_IDENT) { fail_token("Expected loop variable after for / اكتب اسم متغير الحلقة"); return 0; }
    Token name=p.current; advance();
    if (name.length>=NAME_CAP) { fail_at(name.line,name.column,"Loop variable name exceeds the compiler limit"); return 0; }
    if (lookup(name.text)>=0) { fail_at(name.line,name.column,"Loop variable already declared in this scope"); return 0; }
    if (match_word("in","في")) {
        ValueType collection_type=parse_expression(1);
        int iterator_slot=allocate_local(), value_slot=allocate_local();
        if(iterator_slot<0||value_slot<0)return 0;
        (void)emit_byte(OP_ITER_INIT);
        (void)emit_byte(OP_STORE_LOCAL);(void)emit_u16((unsigned)iterator_slot);
        if(symbol_count>=SYMBOL_LIMIT){fail_at(name.line,name.column,"Too many local variables");return 0;}
        Symbol *item=&symbols[symbol_count++];memcpy(item->name,name.text,name.length+1);
        item->type=collection_type==V_DICT?V_STRING:V_ANY;item->mutable=1;item->slot=(uint16_t)value_slot;item->line=name.line;
        size_t next_start=code.length;
        (void)emit_byte(OP_LOAD_LOCAL);(void)emit_u16((unsigned)iterator_slot);
        (void)emit_byte(OP_ITER_NEXT);
        (void)emit_byte(OP_STORE_LOCAL);(void)emit_u16((unsigned)value_slot);
        size_t exit_jump=emit_jump(OP_JUMP_IF_FALSE);
        LoopContext *loop=begin_loop(1,next_start);
        if(!loop)return 0;
        if(!parse_scoped_body()){finish_loop(code.length);return 0;}
        size_t back=emit_jump(OP_JUMP);patch_jump(back,next_start);
        size_t end=code.length;patch_jump(exit_jump,end);finish_loop(end);
        return !p.error[0];
    }
    if (!match_word("from","من")) { fail_token("Expected from / من in range loop"); return 0; }
    ValueType start_type=parse_expression(1);
    if (start_type!=V_NUMBER&&start_type!=V_ANY) fail_token("Range start must be a number");
    if (!match_word("to","الى")&&!match_word("إلى","الى")) { fail_token("Expected to / الى in range loop"); return 0; }
    ValueType end_type=parse_expression(1);
    if (end_type!=V_NUMBER&&end_type!=V_ANY) fail_token("Range end must be a number");
    int start_slot=allocate_local(), end_slot=allocate_local(), index_slot=allocate_local();
    if (start_slot<0||end_slot<0||index_slot<0) return 0;
    (void)emit_byte(OP_STORE_LOCAL); (void)emit_u16((unsigned)end_slot);
    (void)emit_byte(OP_STORE_LOCAL); (void)emit_u16((unsigned)start_slot);
    if (symbol_count>=SYMBOL_LIMIT) { fail_token("Too many local variables"); return 0; }
    Symbol *s=&symbols[symbol_count++]; memcpy(s->name,name.text,name.length+1); s->type=V_NUMBER; s->mutable=1; s->slot=(uint16_t)index_slot; s->line=name.line;
    (void)emit_byte(OP_LOAD_LOCAL); (void)emit_u16((unsigned)start_slot);
    (void)emit_byte(OP_STORE_LOCAL); (void)emit_u16((unsigned)index_slot);
    size_t condition_start=code.length;
    (void)emit_byte(OP_LOAD_LOCAL); (void)emit_u16((unsigned)index_slot);
    (void)emit_byte(OP_LOAD_LOCAL); (void)emit_u16((unsigned)end_slot);
    (void)emit_byte(OP_LE);
    size_t exit_jump=emit_jump(OP_JUMP_IF_FALSE);
    LoopContext *loop=begin_loop(0,0); if (!loop) return 0;
    if (!parse_scoped_body()) { finish_loop(code.length); return 0; }
    size_t increment_start=code.length;
    (void)emit_byte(OP_LOAD_LOCAL); (void)emit_u16((unsigned)index_slot);
    (void)emit_byte(OP_LOAD_LOCAL); (void)emit_u16((unsigned)end_slot);
    (void)emit_byte(OP_LT);
    size_t finished_at_end=emit_jump(OP_JUMP_IF_FALSE);
    (void)emit_byte(OP_LOAD_LOCAL); (void)emit_u16((unsigned)index_slot);
    (void)emit_int_constant(1);
    (void)emit_byte(OP_ADD); (void)emit_byte(OP_STORE_LOCAL); (void)emit_u16((unsigned)index_slot);
    size_t back=emit_jump(OP_JUMP); patch_jump(back,condition_start);
    loop->continue_target=increment_start; loop->target_known=1;
    size_t end=code.length; patch_jump(finished_at_end,end); patch_jump(exit_jump,end); finish_loop(end);
    return !p.error[0];
}
static int parse_statement(void) {
    Token first=p.current;
    if (match_word("func","دالة")) return parse_function_decl();
    if (match_word("while","طالما")) return parse_while_statement();
    if (match_word("for","لكل")) return parse_range_for_statement();
    if (match_word("return","ارجع")) {
        if (!current_function) { fail_at(first.line,first.column,"return is only valid inside a function"); return 0; }
        if (p.current.kind==T_NEWLINE||p.current.kind==T_EOF||p.current.kind==T_RBRACE||word("end")||word("نهاية")) {
            (void)emit_null_constant();
        } else (void)parse_expression(1);
        (void)emit_byte(OP_RETURN); return !p.error[0];
    }
    if (match_word("break","توقف")||match_word("continue","استمر")) {
        int is_break=!strcmp(first.text,"break")||!strcmp(first.text,"توقف");
        if (!loop_depth) { fail_at(first.line,first.column,is_break?"break is only valid inside a loop":"continue is only valid inside a loop"); return 0; }
        LoopContext *loop=&loop_stack[loop_depth-1];
        if (is_break) loop_add_site(&loop->breaks,&loop->break_count,&loop->break_cap,emit_jump(OP_JUMP));
        else if (loop->target_known) loop_add_site(&loop->continues,&loop->continue_count,&loop->continue_cap,emit_jump(OP_JUMP));
        else loop_add_site(&loop->continues,&loop->continue_count,&loop->continue_cap,emit_jump(OP_JUMP));
        return !p.error[0];
    }
    if (match_word("دع","let")||match_word("متغير","var")) {
        int mutable=!strcmp(first.text,"متغير")||!strcmp(first.text,"var");
        if (p.current.kind!=T_IDENT) { fail_token("Expected variable name / اكتب اسم المتغير"); return 0; }
        Token name=p.current; advance();
        if (name.length>=NAME_CAP) { fail_at(name.line,name.column,"Variable name exceeds the compiler limit"); return 0; }
        if (lookup(name.text)>=0) { fail_at(name.line,name.column,"Variable already declared / المتغير معرّف مسبقاً"); return 0; }
        if (symbol_count>=SYMBOL_LIMIT||local_count==UINT16_MAX) { fail_token("Too many local variables"); return 0; }
        if (!expect(T_ASSIGN,"Expected = / أضف علامة =")) return 0;
        ValueType type=parse_expression(1);
        Symbol *s=&symbols[symbol_count]; memcpy(s->name,name.text,name.length+1); s->type=type; s->mutable=mutable; s->slot=local_count++; s->line=name.line; symbol_count++;
        (void)emit_byte(OP_STORE_LOCAL); (void)emit_u16(s->slot); return !p.error[0];
    }
    if (match_word("اطبع","print")) {
        if (match(T_LPAREN)) {
            (void)parse_expression(1);
            if (!expect(T_RPAREN,"Expected ) / أغلق أمر الطباعة")) return 0;
        } else {
            (void)parse_expression(1);
        }
        (void)emit_byte(OP_PRINT); return !p.error[0];
    }
    if (match_word("اذا","إذا")||match_word("if","if")) { parse_if_after_keyword(); return !p.error[0]; }
    if (p.current.kind==T_IDENT) {
        Token name=p.current; advance(); int id=lookup(name.text);
        if (p.current.kind==T_LBRACKET) {
            advance(); if(id<0){fail_at(name.line,name.column,"Unknown variable / متغير غير معرّف");return 0;}
            if(!symbols[id].mutable){fail_at(name.line,name.column,"Cannot assign through an immutable collection");return 0;}
            (void)emit_byte(OP_LOAD_LOCAL);(void)emit_u16(symbols[id].slot);
            for (;;) {
                (void)parse_expression(1);
                if(!expect(T_RBRACKET,"Expected ] after index"))return 0;
                if(match(T_LBRACKET)){(void)emit_byte(OP_GET_ITEM);continue;}
                if(!expect(T_ASSIGN,"Expected = after list index"))return 0;
                (void)parse_expression(1);(void)emit_byte(OP_SET_ITEM);(void)emit_byte(OP_POP);return !p.error[0];
            }
        }
        if (p.current.kind==T_LPAREN) {
            if (name.length>=NAME_CAP) { fail_at(name.line,name.column,"Function name exceeds the compiler limit"); return 0; }
            advance(); unsigned argc=0;
            if (!match(T_RPAREN)) {
                do { (void)parse_expression(1); argc++; if (argc>UINT8_MAX) { fail_at(name.line,name.column,"A function call supports at most 255 arguments"); return 0; } }
                while (match(T_COMMA));
                if (!expect(T_RPAREN,"Expected ) after function arguments")) return 0;
            }
            if (!strcmp(name.text,"أضف")||!strcmp(name.text,"اضف")||!strcmp(name.text,"push")) {
                if (argc!=2) { fail_at(name.line,name.column,"push / أضف expects 2 arguments (list, value)"); return 0; }
                (void)emit_byte(OP_PUSH); (void)emit_byte(OP_POP); return !p.error[0];
            }
            if (!strcmp(name.text,"احذف")||!strcmp(name.text,"pop")) {
                if (argc!=1) { fail_at(name.line,name.column,"pop / احذف expects 1 argument (list)"); return 0; }
                (void)emit_byte(OP_POP_ITEM); (void)emit_byte(OP_POP); return !p.error[0];
            }
            if (!strcmp(name.text,"طول")||!strcmp(name.text,"len")) {
                if (argc!=1) { fail_at(name.line,name.column,"len / طول expects 1 argument"); return 0; }
                (void)emit_byte(OP_LEN); (void)emit_byte(OP_POP); return !p.error[0];
            }
            if (!strcmp(name.text,"نوع")||!strcmp(name.text,"type")) {
                if (argc!=1) { fail_at(name.line,name.column,"type / نوع expects 1 argument"); return 0; }
                (void)emit_byte(OP_TYPEOF); (void)emit_byte(OP_POP); return !p.error[0];
            }
            int target=function_lookup(name.text);
            if (target==0) { fail_at(name.line,name.column,"main is the program entry point and cannot be called"); return 0; }
            if (target>=0&&functions[target].argc!=argc) { fail_at(name.line,name.column,"Function argument count does not match its declaration"); return 0; }
            (void)emit_byte(OP_CALL); size_t operand=code.length;
            (void)emit_u16(target>=0?(unsigned)target:0u); (void)emit_byte((unsigned char)argc);
            if (target<0) add_pending_call(current_function,operand,name.text,argc,name.line);
            (void)emit_byte(OP_POP); return !p.error[0];
        }
        if (id<0 && p.current.kind!=T_ASSIGN) {
            if (!strcmp(name.text,"أضف")||!strcmp(name.text,"اضف")||!strcmp(name.text,"push")) {
                (void)parse_expression(1);
                if (!expect(T_COMMA,"Expected , between list and value / أضف فاصلة , بعد اسم القائمة")) return 0;
                (void)parse_expression(1);
                (void)emit_byte(OP_PUSH); (void)emit_byte(OP_POP); return !p.error[0];
            }
            if (!strcmp(name.text,"احذف")||!strcmp(name.text,"pop")) {
                (void)parse_expression(1);
                (void)emit_byte(OP_POP_ITEM); (void)emit_byte(OP_POP); return !p.error[0];
            }
            if (!strcmp(name.text,"طول")||!strcmp(name.text,"len")) {
                (void)parse_expression(1);
                (void)emit_byte(OP_LEN); (void)emit_byte(OP_POP); return !p.error[0];
            }
            if (!strcmp(name.text,"نوع")||!strcmp(name.text,"type")) {
                (void)parse_expression(1);
                (void)emit_byte(OP_TYPEOF); (void)emit_byte(OP_POP); return !p.error[0];
            }
        }
        if (!expect(T_ASSIGN,"Expected assignment = / توقعت إسناداً بعلامة =")) return 0;
        if (id<0) { fail_at(name.line,name.column,"Unknown variable / متغير غير معرّف"); return 0; }
        if (!symbols[id].mutable) { fail_at(name.line,name.column,"Cannot assign to let constant / لا يمكن تعديل ثابت دع أو let"); return 0; }
        ValueType rhs=parse_expression(1);
        if (rhs!=V_ANY&&symbols[id].type!=V_ANY&&rhs!=symbols[id].type) fail_at(name.line,name.column,"Assignment type mismatch / نوع القيمة لا يطابق المتغير");
        (void)emit_byte(OP_STORE_LOCAL); (void)emit_u16(symbols[id].slot); return !p.error[0];
    }
    fail_token("Unsupported statement in Stage-0 / تعليمة غير مدعومة في المرحلة التأسيسية"); return 0;
}
static void free_buffers(void) {
    for (size_t i=0;i<function_count;i++) if (functions[i].code.data&&functions[i].code.data!=code.data) free(functions[i].code.data);
    for (size_t i=0;i<loop_depth;i++) { free(loop_stack[i].breaks); free(loop_stack[i].continues); }
    free(code.data); free(constants.data); free(pending_calls);
    memset(&code,0,sizeof(code)); memset(&constants,0,sizeof(constants)); memset(functions,0,sizeof(functions));
    memset(loop_stack,0,sizeof(loop_stack)); pending_calls=NULL; pending_count=0; pending_capacity=0;
    function_count=0; loop_depth=0;
}
static char *read_source(const char *path,size_t *length) {
    FILE *f=fopen(path,"rb"); if (!f) return NULL;
    if (fseek(f,0,SEEK_END)!=0) { fclose(f); return NULL; }
    long n=ftell(f); if (n<0||(unsigned long)n>SOURCE_LIMIT) { fclose(f); return NULL; }
    rewind(f); char *data=(char *)malloc((size_t)n+1); if (!data) { fclose(f); return NULL; }
    size_t got=fread(data,1,(size_t)n,f); int bad=ferror(f); fclose(f);
    if (bad||got!=(size_t)n) { free(data); return NULL; }
    if (memchr(data,0,got)) { free(data); return NULL; }
    data[got]=0; *length=got; return data;
}
static int resolve_pending_calls(void) {
    for (size_t i=0;i<pending_count;i++) {
        PendingCall *call=&pending_calls[i]; int target=function_lookup(call->name);
        if (target<0) { fail_at(call->line,1,"Call to an undeclared function"); return 0; }
        if (functions[target].argc!=call->argc) { fail_at(call->line,1,"Function argument count does not match its declaration"); return 0; }
        Buffer *owner=&functions[call->owner].code;
        if (call->operand+3>owner->length) { fail_at(call->line,1,"Internal error resolving function call"); return 0; }
        put16(owner->data+call->operand,(uint16_t)target); owner->data[call->operand+2]=call->argc;
    }
    return !p.error[0];
}
static int write_swb(const char *path) {
    Buffer all={0};
    for (size_t i=0;i<function_count;i++) {
        FunctionInfo *fn=&functions[i];
        if (all.length>UINT32_MAX||fn->code.length>UINT32_MAX-all.length) { fail_token("Program is too large for SWBC 1.0"); free(all.data); return 0; }
        fn->start=(uint32_t)all.length; fn->length=(uint32_t)fn->code.length;
        if (!append(&all,fn->code.data,fn->code.length)) { free(all.data); return 0; }
    }
    if (constants.length>UINT32_MAX||function_count>UINT32_MAX) { fail_token("SWBC table is too large"); free(all.data); return 0; }
    size_t table_bytes=function_count*FUNCTION_SIZE;
    if (constants.length>SIZE_MAX-SWB_HEADER_SIZE-table_bytes||all.length>SIZE_MAX-SWB_HEADER_SIZE-constants.length-table_bytes) { fail_token("SWB file size overflow"); free(all.data); return 0; }
    size_t total=SWB_HEADER_SIZE+constants.length+table_bytes+all.length;
    if (total>OUTPUT_LIMIT) { fail_token("SWB file exceeds the 16 MiB limit"); free(all.data); return 0; }
    unsigned char *file=(unsigned char *)calloc(total,1);
    if (!file) { fail_token("Out of memory assembling SWB file"); free(all.data); return 0; }
    memcpy(file,"SWBC",4); put16(file+4,1); put16(file+6,1); put32(file+8,0);
    put32(file+12,(uint32_t)constants.length); put32(file+16,(uint32_t)function_count); put32(file+20,(uint32_t)all.length); put32(file+24,0);
    memcpy(file+SWB_HEADER_SIZE,constants.data,constants.length);
    unsigned char *table=file+SWB_HEADER_SIZE+constants.length;
    for (size_t i=0;i<function_count;i++) {
        FunctionInfo *fn=&functions[i]; unsigned char *record=table+i*FUNCTION_SIZE;
        put32(record,fn->name_id); put16(record+4,fn->argc); put16(record+6,fn->locals);
        put32(record+8,fn->start); put32(record+12,fn->length); put16(record+16,0);
    }
    memcpy(table+table_bytes,all.data,all.length); free(all.data);
    FILE *f=fopen(path,"wb"); if (!f) { free(file); (void)snprintf(p.error,sizeof(p.error),"Cannot write %s",path); return 0; }
    size_t wrote=fwrite(file,1,total,f); int close_error=fclose(f)!=0; free(file);
    if (wrote!=total||close_error) { remove(path); (void)snprintf(p.error,sizeof(p.error),"Failed writing %s",path); return 0; }
    return 1;
}
int shaawi_compile_swb(const char *input_path,const char *output_path) {
    free_buffers(); memset(&p,0,sizeof(p)); symbol_count=0; constant_count=0; local_count=0; function_count=1; pending_count=0; pending_capacity=0; loop_depth=0; block_depth=0; expr_depth=0; current_function=0;
    memset(&functions[0],0,sizeof(functions[0]));
    size_t source_length=0; char *source=read_source(input_path,&source_length);
    if (!source) { fprintf(stderr,"shaawi: cannot read source %s (or source exceeds 1 MiB / contains NUL)\n",input_path); return 1; }
    p.source=(const unsigned char *)source; p.length=source_length; p.line=1; p.column=1;
    const char main_name[]="main"; uint32_t main_id;
    (void)add_constant(C_STRING,main_name,sizeof(main_name)-1,&main_id);
    memcpy(functions[0].name,main_name,sizeof(main_name)); functions[0].name_id=main_id;
    advance(); skip_newlines();
    while (!p.error[0]&&p.current.kind!=T_EOF) {
        if (!parse_statement()) break;
        if (p.current.kind!=T_NEWLINE&&p.current.kind!=T_EOF&&!p.error[0]) { fail_token("Expected end of line / ابدأ التعليمة التالية بسطر جديد"); break; }
        skip_newlines();
    }
    if (!p.error[0]) (void)emit_byte(OP_HALT);
    if (!p.error[0]) { functions[0].locals=local_count; functions[0].code=code; code=(Buffer){0}; (void)resolve_pending_calls(); }
    int ok=!p.error[0]&&write_swb(output_path);
    if (!ok) {
        if (p.error[0]) fprintf(stderr,"%s:%d:%d: %s\n",input_path,p.error_line?p.error_line:p.current.line,p.error_column?p.error_column:p.current.column,p.error);
    } else fprintf(stderr,"Compiled %s -> %s (SWBC 1.1)\n",input_path,output_path);
    free(source); free_buffers(); return ok?0:1;
}
