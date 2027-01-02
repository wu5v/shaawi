#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "vm.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <dlfcn.h>
#endif

#define SW_DL_CAP 64
static void *sw_vm_dl_handles[SW_DL_CAP];

#define SWB_HEADER_SIZE 28u
#define FUNCTION_RECORD_SIZE 18u
#define VM_STACK_LIMIT 4096u
#define VM_STEP_LIMIT 2000000u
#define VM_FILE_LIMIT (16u * 1024u * 1024u)
#define VM_ARENA_LIMIT (32u * 1024u * 1024u)
/* أول تنظيف عند هذا الحجم؛ يمكن تصغيره في الاختبارات */
#ifndef VM_GC_MIN
#define VM_GC_MIN (1024u * 1024u)
#endif
#define VM_CALL_DEPTH_LIMIT 400u
#define VM_FRAME_MEMORY_LIMIT (8u * 1024u * 1024u)

enum {
    OP_CONST = 0x01, OP_LOAD_LOCAL = 0x02, OP_STORE_LOCAL = 0x03,
    OP_POP = 0x04, OP_DUP = 0x05,
    OP_ADD = 0x10, OP_SUB = 0x11, OP_MUL = 0x12, OP_DIV = 0x13,
    OP_MOD = 0x14, OP_NEG = 0x15, OP_NOT = 0x16,
    OP_BAND = 0x17, OP_BOR = 0x18, OP_BXOR = 0x19, OP_SHL = 0x1A, OP_SHR = 0x1B, OP_BNOT = 0x1C,
    OP_EQ = 0x20, OP_NE = 0x21, OP_LT = 0x22, OP_LE = 0x23,
    OP_GT = 0x24, OP_GE = 0x25, OP_AND = 0x28, OP_OR = 0x29,
    OP_JUMP = 0x30, OP_JUMP_IF_FALSE = 0x31,
    OP_MAKE_LIST = 0x40, OP_GET_INDEX = 0x41, OP_SET_INDEX = 0x42,
    OP_MAKE_DICT = 0x43, OP_GET_ITEM = 0x44, OP_SET_ITEM = 0x45,
    OP_ITER_INIT = 0x46, OP_ITER_NEXT = 0x47,
    OP_LEN = 0x48, OP_PUSH = 0x49, OP_POP_ITEM = 0x4a, OP_TYPEOF = 0x4b,
    OP_CALL = 0x50, OP_RETURN = 0x51,
    OP_PRINT = 0x60, OP_INPUT = 0x61, OP_SYS = 0x62, OP_TRY_PUSH = 0x63, OP_TRY_POP = 0x64, OP_THROW = 0x65, OP_HALT = 0xff
};

typedef enum { C_INT = 1, C_FLOAT = 2, C_STRING = 3, C_BOOL = 4, C_NULL = 5 } ConstType;
typedef struct {
    ConstType type;
    union { int64_t integer; double real; int boolean; struct { const unsigned char *p; size_t n; } string; } as;
} Constant;
typedef struct {
    uint32_t name_id;
    uint16_t argc;
    uint16_t locals;
    uint32_t start;
    uint32_t length;
    uint16_t flags;
} Function;
typedef struct { uint64_t start, end; } FunctionRange;
typedef struct {
    const unsigned char *bytes;
    size_t length;
    uint16_t minor;
    Constant *constants;
    size_t constant_count;
    Function *functions;
    uint32_t function_count;
    const unsigned char *code;
    uint32_t code_size;
    const unsigned char *debug;
    uint32_t debug_size;
} Image;

typedef struct Value Value;
typedef struct { size_t length; size_t capacity; Value *items; } List;
typedef struct Dict Dict;
typedef struct Iterator Iterator;
typedef enum { V_UNINIT, V_NUMBER, V_STRING, V_BOOL, V_NULL, V_LIST, V_DICT, V_ITER } ValueType;
struct Value {
    ValueType type;
    int is_integer;
    union { int64_t integer; double real; int boolean; struct { const unsigned char *p; size_t n; } string; List *list; Dict *dict; Iterator *iterator; } as;
};
struct Iterator { size_t length, index; Value *items; };
typedef struct { const unsigned char *key; size_t key_length; Value value; } DictEntry;
struct Dict { size_t length, capacity; DictEntry *entries; };
typedef struct { unsigned char *ptr; size_t size; int marked; } ArenaNode;
typedef struct { ArenaNode *nodes; size_t count, room, bytes, next_gc; } Arena;

static void set_error(char *dst, size_t cap, const char *fmt, ...) {
    if (!dst || cap == 0 || dst[0]) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
}

static uint16_t rd16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const unsigned char *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}
static int range_ok(size_t at, size_t n, size_t end) { return at <= end && n <= end - at; }
static int compare_function_ranges(const void *a, const void *b) {
    const FunctionRange *x=(const FunctionRange *)a, *y=(const FunctionRange *)b;
    if (x->start<y->start) return -1;
    if (x->start>y->start) return 1;
    return x->end<y->end?-1:x->end>y->end?1:0;
}

static int valid_utf8(const unsigned char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i++];
        if (c < 0x80) continue;
        uint32_t cp; size_t more;
        if (c >= 0xc2 && c <= 0xdf) { cp = c & 0x1f; more = 1; }
        else if (c >= 0xe0 && c <= 0xef) { cp = c & 0x0f; more = 2; }
        else if (c >= 0xf0 && c <= 0xf4) { cp = c & 0x07; more = 3; }
        else return 0;
        if (!range_ok(i, more, n)) return 0;
        for (size_t j = 0; j < more; ++j) {
            unsigned char d = s[i++];
            if ((d & 0xc0) != 0x80) return 0;
            cp = (cp << 6) | (d & 0x3f);
        }
        if ((more == 1 && cp < 0x80) || (more == 2 && cp < 0x800) ||
            (more == 3 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return 0;
    }
    return 1;
}

static void free_image(Image *im) {
    free(im->constants); free(im->functions);
    memset(im, 0, sizeof(*im));
}

static int load_image(const unsigned char *data, size_t size, Image *im, char *err, size_t cap) {
    memset(im, 0, sizeof(*im));
    if (!data || size < SWB_HEADER_SIZE) { set_error(err, cap, "SWB: truncated header"); return 0; }
    if (size > VM_FILE_LIMIT) { set_error(err, cap, "SWB: file exceeds %u-byte limit", (unsigned)VM_FILE_LIMIT); return 0; }
    if (memcmp(data, "SWBC", 4) != 0) { set_error(err, cap, "SWB: invalid magic (expected SWBC)"); return 0; }
    uint16_t major = rd16(data + 4), minor = rd16(data + 6);
    uint32_t flags = rd32(data + 8), constants_size = rd32(data + 12);
    uint32_t function_count = rd32(data + 16), code_size = rd32(data + 20), debug_size = rd32(data + 24);
    if (major != 1 || minor > 1) { set_error(err, cap, "SWB: unsupported version %u.%u (supported: 1.0 and 1.1)", major, minor); return 0; }
    if (flags != 0) { set_error(err, cap, "SWB: unsupported flags 0x%08" PRIx32, flags); return 0; }
    if (debug_size != 0) {
        size_t d_at = SWB_HEADER_SIZE + (size_t)constants_size + (size_t)function_count * FUNCTION_RECORD_SIZE + (size_t)code_size;
        if (debug_size < 8u || !range_ok(d_at, debug_size, size) || memcmp(data + d_at, "SWL1", 4) != 0) {
            set_error(err, cap, "SWB: non-empty debug sections are not supported by this VM build");
            return 0;
        }
        uint32_t entries = rd32(data + d_at + 4);
        if ((uint64_t)entries * 8u + 8u != (uint64_t)debug_size) {
            set_error(err, cap, "SWB: invalid SWL1 debug section length");
            return 0;
        }
    }
    if (function_count == 0 || function_count > 65535u) { set_error(err, cap, "SWB: invalid function count"); return 0; }
    size_t at = SWB_HEADER_SIZE, const_end;
    if (!range_ok(at, constants_size, size)) { set_error(err, cap, "SWB: constants section exceeds file"); return 0; }
    const_end = at + constants_size;
    size_t functions_size = (size_t)function_count * FUNCTION_RECORD_SIZE;
    if (!range_ok(const_end, functions_size, size)) { set_error(err, cap, "SWB: function table exceeds file"); return 0; }
    size_t functions_at = const_end, code_at = functions_at + functions_size;
    if (!range_ok(code_at, code_size, size)) { set_error(err, cap, "SWB: code section exceeds file"); return 0; }
    size_t debug_at = code_at + code_size;
    if (!range_ok(debug_at, debug_size, size) || debug_at + debug_size != size) { set_error(err, cap, "SWB: invalid debug section length or trailing bytes"); return 0; }

    size_t count = 0, pos = at;
    while (pos < const_end) {
        unsigned tag = data[pos++]; size_t payload = 0;
        if (tag == C_INT || tag == C_FLOAT) payload = 8;
        else if (tag == C_BOOL) payload = 1;
        else if (tag == C_NULL) payload = 0;
        else if (tag == C_STRING) {
            if (!range_ok(pos, 4, const_end)) { set_error(err, cap, "SWB: truncated string constant length"); return 0; }
            uint32_t n = rd32(data + pos); pos += 4;
            if (!range_ok(pos, n, const_end)) { set_error(err, cap, "SWB: string constant exceeds constants section"); return 0; }
            if (!valid_utf8(data + pos, n)) { set_error(err, cap, "SWB: invalid UTF-8 in string constant %zu", count); return 0; }
            payload = n;
        } else { set_error(err, cap, "SWB: unknown constant type 0x%02x", tag); return 0; }
        if (!range_ok(pos, payload, const_end)) { set_error(err, cap, "SWB: truncated constant %zu", count); return 0; }
        pos += payload; count++;
    }
    if (count == 0 || count > UINT32_MAX) { set_error(err, cap, "SWB: constant table is empty or too large"); return 0; }
    im->constants = (Constant *)calloc(count, sizeof(*im->constants));
    im->functions = (Function *)calloc(function_count, sizeof(*im->functions));
    if (!im->constants || !im->functions) { set_error(err, cap, "SWB: out of memory loading tables"); free_image(im); return 0; }
    im->constant_count = count; im->function_count = function_count;
    pos = at;
    for (size_t i = 0; i < count; ++i) {
        unsigned tag = data[pos++]; Constant *c = &im->constants[i]; c->type = (ConstType)tag;
        if (tag == C_INT) { uint64_t bits = rd64(data + pos); memcpy(&c->as.integer, &bits, sizeof(bits)); pos += 8; }
        else if (tag == C_FLOAT) { uint64_t bits = rd64(data + pos); memcpy(&c->as.real, &bits, sizeof(bits)); pos += 8; if (!isfinite(c->as.real)) { set_error(err, cap, "SWB: non-finite float constant %zu", i); free_image(im); return 0; } }
        else if (tag == C_BOOL) { if (data[pos] > 1) { set_error(err, cap, "SWB: invalid boolean constant %zu", i); free_image(im); return 0; } c->as.boolean = data[pos++]; }
        else if (tag == C_STRING) { uint32_t n = rd32(data + pos); pos += 4; c->as.string.p = data + pos; c->as.string.n = n; pos += n; }
    }
    for (uint32_t i = 0; i < function_count; ++i) {
        const unsigned char *p = data + functions_at + (size_t)i * FUNCTION_RECORD_SIZE;
        Function *f = &im->functions[i];
        f->name_id = rd32(p); f->argc = rd16(p + 4); f->locals = rd16(p + 6);
        f->start = rd32(p + 8); f->length = rd32(p + 12); f->flags = rd16(p + 16);
        if (f->name_id >= im->constant_count || im->constants[f->name_id].type != C_STRING) { set_error(err, cap, "SWB: function %u has invalid name constant", i); free_image(im); return 0; }
        if (f->flags != 0) { set_error(err, cap, "SWB: unsupported flags on function %u", i); free_image(im); return 0; }
        if (f->argc > f->locals) { set_error(err, cap, "SWB: function %u has fewer local slots than arguments", i); free_image(im); return 0; }
        if (!range_ok(f->start, f->length, code_size)) { set_error(err, cap, "SWB: function %u code range exceeds code section", i); free_image(im); return 0; }
    }
    if (im->functions[0].argc != 0 || im->functions[0].start != 0 || im->functions[0].length == 0) {
        set_error(err, cap, "SWB: function 0 must be zero-argument main starting at code offset 0"); free_image(im); return 0;
    }
    FunctionRange *ranges=(FunctionRange *)malloc((size_t)function_count*sizeof(*ranges));
    if (!ranges) { set_error(err,cap,"SWB: out of memory validating function ranges"); free_image(im); return 0; }
    for (uint32_t i=0;i<function_count;i++) { ranges[i].start=im->functions[i].start; ranges[i].end=(uint64_t)im->functions[i].start+im->functions[i].length; }
    qsort(ranges,function_count,sizeof(*ranges),compare_function_ranges);
    for (uint32_t i=1;i<function_count;i++) if (ranges[i-1].end>ranges[i].start) {
        free(ranges); set_error(err,cap,"SWB: function code ranges overlap"); free_image(im); return 0;
    }
    free(ranges);
    Constant *main_name = &im->constants[im->functions[0].name_id];
    if (main_name->as.string.n != 4 || memcmp(main_name->as.string.p, "main", 4) != 0) { set_error(err, cap, "SWB: function 0 must be named main"); free_image(im); return 0; }
    im->bytes = data; im->length = size; im->minor = minor; im->debug = debug_size ? data + debug_at : NULL; im->debug_size = debug_size; im->code = data + code_at; im->code_size = code_size;
    return 1;
}

static int operand_width(unsigned op) {
    switch (op) {
        case OP_CONST: return 4;
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_MAKE_LIST: case OP_MAKE_DICT: return 2;
        case OP_CALL: return 3;
        case OP_JUMP: case OP_JUMP_IF_FALSE: case OP_TRY_PUSH: return 4;
        case OP_POP: case OP_DUP: case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
        case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR: case OP_BNOT:
        case OP_NEG: case OP_NOT: case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT:
        case OP_GE: case OP_AND: case OP_OR: case OP_GET_INDEX: case OP_SET_INDEX:
        case OP_GET_ITEM: case OP_SET_ITEM:
        case OP_ITER_INIT: case OP_ITER_NEXT:
        case OP_LEN: case OP_PUSH: case OP_POP_ITEM: case OP_TYPEOF:
        case OP_RETURN: case OP_PRINT: case OP_INPUT: case OP_TRY_POP: case OP_THROW: case OP_HALT: return 0;
        case OP_SYS: return 1;
        default: return -1;
    }
}

static int verify_code(const Image *im, char *err, size_t cap) {
    if (im->code_size == 0) { set_error(err, cap, "SWB: empty code section"); return 0; }
    unsigned char *boundary = (unsigned char *)calloc((size_t)im->code_size + 1, 1);
    if (!boundary) { set_error(err, cap, "SWB: out of memory verifying code"); return 0; }
    for (uint32_t fi=0; fi<im->function_count; ++fi) {
        const Function *f=&im->functions[fi]; uint32_t end=f->start+f->length, pc=f->start;
        if (!f->length) { set_error(err,cap,"SWB: function %u has empty code range",fi); free(boundary); return 0; }
        while (pc<end) {
            boundary[pc]=1; unsigned op=im->code[pc]; int width=operand_width(op);
            if (width<0) { set_error(err,cap,"SWB: unknown opcode 0x%02x at code offset %" PRIx32,im->code[pc],pc); free(boundary); return 0; }
            if (im->minor == 0 && (op == OP_ITER_INIT || op == OP_ITER_NEXT)) { set_error(err,cap,"SWB: iterator opcode requires version 1.1 at code offset %" PRIu32,pc); free(boundary); return 0; }
            if (!range_ok((size_t)pc+1,(size_t)width,end)) { set_error(err,cap,"SWB: truncated instruction in function %u at code offset %" PRIu32,fi,pc); free(boundary); return 0; }
            if(op==OP_CONST && rd32(im->code+pc+1)>=im->constant_count){set_error(err,cap,"SWB: constant id out of range at code offset %" PRIu32,pc);free(boundary);return 0;}
            if((op==OP_LOAD_LOCAL||op==OP_STORE_LOCAL)&&rd16(im->code+pc+1)>=f->locals){set_error(err,cap,"SWB: local slot out of range at code offset %" PRIu32,pc);free(boundary);return 0;}
            if(op==OP_CALL){uint16_t id=rd16(im->code+pc+1);unsigned argc=im->code[pc+3];if(id>=im->function_count){set_error(err,cap,"SWB: function id out of range at code offset %" PRIu32,pc);free(boundary);return 0;}if(argc!=im->functions[id].argc){set_error(err,cap,"SWB: CALL argument count mismatch at code offset %" PRIu32,pc);free(boundary);return 0;}}
            pc+=(uint32_t)(1+width);
        }
        if(pc!=end){set_error(err,cap,"SWB: function range ends inside instruction");free(boundary);return 0;}
    }
    for(uint32_t fi=0;fi<im->function_count;++fi){const Function*f=&im->functions[fi];uint32_t end=f->start+f->length;
        for(uint32_t pc=f->start;pc<end;){unsigned op=im->code[pc];int width=operand_width(op);
            if(op==OP_JUMP||op==OP_JUMP_IF_FALSE||op==OP_TRY_PUSH){int32_t rel;uint32_t bits=rd32(im->code+pc+1);memcpy(&rel,&bits,4);int64_t target=(int64_t)pc+5+rel;if(target<f->start||target>=end||!boundary[(size_t)target]){set_error(err,cap,"SWB: invalid jump target in function %u at code offset %" PRIu32,fi,pc);free(boundary);return 0;}}
            pc+=(uint32_t)(1+width);
        }
    }
    free(boundary); return 1;
}

static void arena_free(Arena *a) { for (size_t i = 0; i < a->count; i++) free(a->nodes[i].ptr); free(a->nodes); memset(a, 0, sizeof(*a)); }
static Value value_uninit(void) { Value v; memset(&v, 0, sizeof(v)); v.type = V_UNINIT; return v; }
static Value constant_value(const Constant *c) {
    Value v = value_uninit();
    switch (c->type) {
        case C_INT: v.type = V_NUMBER; v.is_integer = 1; v.as.integer = c->as.integer; break;
        case C_FLOAT: v.type = V_NUMBER; v.as.real = c->as.real; break;
        case C_STRING: v.type = V_STRING; v.as.string.p = c->as.string.p; v.as.string.n = c->as.string.n; break;
        case C_BOOL: v.type = V_BOOL; v.as.boolean = c->as.boolean; break;
        case C_NULL: v.type = V_NULL; break;
    }
    return v;
}
static double as_double(Value v) { return v.is_integer ? (double)v.as.integer : v.as.real; }
static int is_number(Value v) { return v.type == V_NUMBER; }
static void *arena_alloc(Arena *a, size_t n, char *err, size_t cap) {
    size_t payload=n?n:1;
    if (payload > VM_ARENA_LIMIT-sizeof(ArenaNode) || a->bytes > VM_ARENA_LIMIT-payload-sizeof(ArenaNode)) { set_error(err, cap, "VM: collection memory limit exceeded"); return NULL; }
    if (a->count == a->room) {
        size_t room = a->room ? a->room * 2u : 256u;
        ArenaNode *nodes = (ArenaNode *)realloc(a->nodes, room * sizeof(*nodes));
        if (!nodes) { set_error(err, cap, "VM: out of memory allocating collection"); return NULL; }
        a->nodes = nodes; a->room = room;
    }
    unsigned char *p = (unsigned char *)calloc(payload, 1);
    if (!p) { set_error(err, cap, "VM: out of memory allocating collection"); return NULL; }
    a->nodes[a->count].ptr = p; a->nodes[a->count].size = payload; a->nodes[a->count].marked = 0;
    a->count++; a->bytes += payload + sizeof(ArenaNode); return p;
}
static void print_value_depth(FILE *out, Value v, unsigned depth) {
    switch (v.type) {
        case V_NUMBER: if (v.is_integer) fprintf(out, "%" PRId64, v.as.integer); else fprintf(out, "%.15g", v.as.real); break;
        case V_STRING: if (v.as.string.n) fwrite(v.as.string.p, 1, v.as.string.n, out); break;
        case V_BOOL: fputs(v.as.boolean ? "true" : "false", out); break;
        case V_NULL: fputs("null", out); break;
        case V_LIST:
            if (depth >= 32) { fputs("[… ]", out); break; }
            fputc('[', out);
            for (size_t i=0; i<v.as.list->length; ++i) {
                if (i) fputs(", ", out);
                print_value_depth(out, v.as.list->items[i], depth+1);
            }
            fputc(']', out); break;
        case V_DICT:
            if (depth >= 32) { fputs("{…}", out); break; }
            fputc('{', out);
            for (size_t i=0; i<v.as.dict->length; ++i) {
                if (i) fputs(", ", out);
                fwrite(v.as.dict->entries[i].key, 1, v.as.dict->entries[i].key_length, out);
                fputs(": ", out);
                print_value_depth(out, v.as.dict->entries[i].value, depth+1);
            }
            fputc('}', out); break;
        default: fputs("<uninitialized>", out); break;
    }
}
static void print_value(FILE *out, Value v) { print_value_depth(out, v, 0); }
static int value_bytes(Value v, char tmp[128], const unsigned char **p, size_t *n,
                       unsigned char **owned, char *err, size_t cap) {
    int written = 0;
    *owned = NULL;
    if (v.type == V_STRING) { *p = v.as.string.p; *n = v.as.string.n; return 1; }
    if (v.type == V_BOOL) written = snprintf(tmp, 128, "%s", v.as.boolean ? "true" : "false");
    else if (v.type == V_NULL) written = snprintf(tmp, 128, "null");
    else if (v.type == V_LIST || v.type == V_DICT) {
        FILE *file = tmpfile();
        if (!file) { set_error(err, cap, "VM: cannot create temporary buffer for collection key"); return 0; }
        print_value(file, v);
        if (fflush(file) != 0 || fseek(file, 0, SEEK_END) != 0) {
            fclose(file); set_error(err, cap, "VM: cannot format collection key"); return 0;
        }
        long length = ftell(file);
        if (length < 0 || (uint64_t)length > VM_ARENA_LIMIT || fseek(file, 0, SEEK_SET) != 0) {
            fclose(file); set_error(err, cap, "VM: collection key exceeds memory limit"); return 0;
        }
        unsigned char *text = (unsigned char *)malloc(length ? (size_t)length : 1);
        if (!text) { fclose(file); set_error(err, cap, "VM: out of memory formatting collection key"); return 0; }
        size_t got = fread(text, 1, (size_t)length, file);
        int failed = ferror(file); fclose(file);
        if (failed || got != (size_t)length) {
            free(text); set_error(err, cap, "VM: cannot read formatted collection key"); return 0;
        }
        *owned = text; *p = text; *n = (size_t)length; return 1;
    }
    else if (v.type == V_NUMBER && v.is_integer) written = snprintf(tmp, 128, "%" PRId64, v.as.integer);
    else if (v.type == V_NUMBER) written = snprintf(tmp, 128, "%.15g", v.as.real);
    else written = snprintf(tmp, 128, "<uninitialized>");
    if (written < 0) { set_error(err, cap, "VM: cannot format dictionary key"); return 0; }
    *p = (const unsigned char *)tmp; *n = (size_t)written; return 1;
}
static size_t dict_find(const Dict *dict, const unsigned char *key, size_t n) {
    for (size_t i=0;i<dict->length;i++)
        if (dict->entries[i].key_length==n && (!n || memcmp(dict->entries[i].key,key,n)==0)) return i;
    return SIZE_MAX;
}

static int dict_set(Dict *dict, Value key_value, Value value, Arena *arena, char *err, size_t cap);
/* Compact recursive-descent JSON codec for OP_SYS 6 (decode) and 7 (encode). */
typedef struct { const char *s; size_t len, pos; int depth; Arena *arena; char *err; size_t cap; } VmJsonP;
typedef struct { char *d; size_t len, cap; } VmBuf;
static int vmbuf_add(VmBuf *b, const char *p, size_t n) {
    if (b->len + n + 1u > b->cap) {
        size_t nc = b->cap ? b->cap * 2u : 128u;
        while (nc < b->len + n + 1u) nc *= 2u;
        char *g = (char *)realloc(b->d, nc);
        if (!g) return 0;
        b->d = g; b->cap = nc;
    }
    if (n) memcpy(b->d + b->len, p, n);
    b->len += n; b->d[b->len] = '\0';
    return 1;
}
static void vmjp_ws(VmJsonP *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}
static int vmjp_hex4(VmJsonP *p, unsigned *out) {
    if (p->pos + 4u > p->len) return 0;
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p->s[p->pos++];
        unsigned d = (c >= '0' && c <= '9') ? (unsigned)(c - '0') :
                     (c >= 'a' && c <= 'f') ? (unsigned)(10 + c - 'a') :
                     (c >= 'A' && c <= 'F') ? (unsigned)(10 + c - 'A') : 99u;
        if (d == 99u) return 0;
        v = (v << 4) | d;
    }
    *out = v; return 1;
}
static int vmjp_utf8(VmBuf *b, unsigned cp) {
    char u[4]; size_t n = 0;
    if (cp <= 0x7Fu) { u[0] = (char)cp; n = 1; }
    else if (cp <= 0x7FFu) { u[0] = (char)(0xC0u | (cp >> 6)); u[1] = (char)(0x80u | (cp & 0x3Fu)); n = 2; }
    else if (cp <= 0xFFFFu) { u[0] = (char)(0xE0u | (cp >> 12)); u[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu)); u[2] = (char)(0x80u | (cp & 0x3Fu)); n = 3; }
    else { u[0] = (char)(0xF0u | (cp >> 18)); u[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu)); u[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu)); u[3] = (char)(0x80u | (cp & 0x3Fu)); n = 4; }
    return vmbuf_add(b, u, n);
}
static int vmjp_str(VmJsonP *p, Value *out) {
    if (p->pos >= p->len || p->s[p->pos] != '"') { set_error(p->err, p->cap, "VM: JSON expected string"); return 0; }
    p->pos++;
    VmBuf b = {0};
    while (p->pos < p->len) {
        char c = p->s[p->pos++];
        if (c == '"') {
            unsigned char *own = (unsigned char *)arena_alloc(p->arena, b.len ? b.len : 1u, p->err, p->cap);
            if (!own) { free(b.d); return 0; }
            if (b.len) memcpy(own, b.d, b.len);
            free(b.d);
            *out = value_uninit(); out->type = V_STRING; out->as.string.p = own; out->as.string.n = b.len;
            return 1;
        }
        if (c == '\\') {
            if (p->pos >= p->len) { free(b.d); set_error(p->err, p->cap, "VM: JSON unterminated escape"); return 0; }
            char e = p->s[p->pos++];
            char r = 0;
            if (e == '"' || e == '\\' || e == '/') r = e;
            else if (e == 'b') r = '\b';
            else if (e == 'f') r = '\f';
            else if (e == 'n') r = '\n';
            else if (e == 'r') r = '\r';
            else if (e == 't') r = '\t';
            else if (e == 'u') {
                unsigned cp = 0;
                if (!vmjp_hex4(p, &cp)) { free(b.d); set_error(p->err, p->cap, "VM: JSON bad \\u escape"); return 0; }
                if (cp >= 0xD800u && cp <= 0xDBFFu && p->pos + 2u <= p->len && p->s[p->pos] == '\\' && p->s[p->pos + 1u] == 'u') {
                    p->pos += 2u; unsigned lo = 0;
                    if (!vmjp_hex4(p, &lo) || lo < 0xDC00u || lo > 0xDFFFu) { free(b.d); set_error(p->err, p->cap, "VM: JSON bad surrogate"); return 0; }
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                }
                if (!vmjp_utf8(&b, cp)) { free(b.d); set_error(p->err, p->cap, "VM: out of memory in JSON"); return 0; }
                continue;
            } else { free(b.d); set_error(p->err, p->cap, "VM: JSON invalid escape"); return 0; }
            if (!vmbuf_add(&b, &r, 1u)) { free(b.d); set_error(p->err, p->cap, "VM: out of memory in JSON"); return 0; }
        } else {
            if (!vmbuf_add(&b, &c, 1u)) { free(b.d); set_error(p->err, p->cap, "VM: out of memory in JSON"); return 0; }
        }
    }
    free(b.d); set_error(p->err, p->cap, "VM: JSON unterminated string"); return 0;
}
static int vmjp_val(VmJsonP *p, Value *out) {
    if (p->depth >= 64) { set_error(p->err, p->cap, "VM: JSON nesting depth exceeded"); return 0; }
    vmjp_ws(p);
    if (p->pos >= p->len) { set_error(p->err, p->cap, "VM: JSON unexpected end"); return 0; }
    char c = p->s[p->pos];
    if (c == '"') return vmjp_str(p, out);
    if (c == 'n' && p->pos + 4u <= p->len && memcmp(p->s + p->pos, "null", 4u) == 0) {
        p->pos += 4u; *out = value_uninit(); out->type = V_NULL; return 1;
    }
    if (c == 't' && p->pos + 4u <= p->len && memcmp(p->s + p->pos, "true", 4u) == 0) {
        p->pos += 4u; *out = value_uninit(); out->type = V_BOOL; out->as.boolean = 1; return 1;
    }
    if (c == 'f' && p->pos + 5u <= p->len && memcmp(p->s + p->pos, "false", 5u) == 0) {
        p->pos += 5u; *out = value_uninit(); out->type = V_BOOL; out->as.boolean = 0; return 1;
    }
    if (c == '[') {
        p->pos++; p->depth++;
        List *ls = (List *)arena_alloc(p->arena, sizeof(*ls), p->err, p->cap);
        if (!ls) return 0;
        ls->length = 0; ls->capacity = 0; ls->items = NULL;
        vmjp_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ']') {
            p->pos++; p->depth--;
            *out = value_uninit(); out->type = V_LIST; out->as.list = ls; return 1;
        }
        for (;;) {
            Value elem;
            if (!vmjp_val(p, &elem)) return 0;
            if (ls->length >= ls->capacity) {
                size_t nc = ls->capacity ? ls->capacity * 2u : 4u;
                Value *ni = (Value *)arena_alloc(p->arena, nc * sizeof(Value), p->err, p->cap);
                if (!ni) return 0;
                if (ls->length) memcpy(ni, ls->items, ls->length * sizeof(Value));
                ls->items = ni; ls->capacity = nc;
            }
            ls->items[ls->length++] = elem;
            vmjp_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; p->depth--; break; }
            set_error(p->err, p->cap, "VM: JSON expected ',' or ']'"); return 0;
        }
        *out = value_uninit(); out->type = V_LIST; out->as.list = ls; return 1;
    }
    if (c == '{') {
        p->pos++; p->depth++;
        Dict *d = (Dict *)arena_alloc(p->arena, sizeof(*d), p->err, p->cap);
        if (!d) return 0;
        d->length = 0; d->capacity = 0; d->entries = NULL;
        vmjp_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '}') {
            p->pos++; p->depth--;
            *out = value_uninit(); out->type = V_DICT; out->as.dict = d; return 1;
        }
        for (;;) {
            vmjp_ws(p);
            Value key, val;
            if (!vmjp_str(p, &key)) return 0;
            vmjp_ws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') { set_error(p->err, p->cap, "VM: JSON expected ':'"); return 0; }
            p->pos++;
            if (!vmjp_val(p, &val)) return 0;
            if (!dict_set(d, key, val, p->arena, p->err, p->cap)) return 0;
            vmjp_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; p->depth--; break; }
            set_error(p->err, p->cap, "VM: JSON expected ',' or '}'"); return 0;
        }
        *out = value_uninit(); out->type = V_DICT; out->as.dict = d; return 1;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t start = p->pos;
        if (p->s[p->pos] == '-') p->pos++;
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
        int is_flt = 0;
        if (p->pos < p->len && p->s[p->pos] == '.') { is_flt = 1; p->pos++; while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++; }
        if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
            is_flt = 1; p->pos++;
            if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) p->pos++;
            while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
        }
        size_t n = p->pos - start;
        char tmp[128];
        if (n >= sizeof(tmp)) { set_error(p->err, p->cap, "VM: JSON number too long"); return 0; }
        memcpy(tmp, p->s + start, n); tmp[n] = '\0';
        *out = value_uninit(); out->type = V_NUMBER;
        if (!is_flt) {
            char *ep = NULL; errno = 0;
            long long iv = strtoll(tmp, &ep, 10);
            if (errno == 0 && ep == tmp + n) { out->is_integer = 1; out->as.integer = (int64_t)iv; return 1; }
        }
        char *ep = NULL; errno = 0;
        double dv = strtod(tmp, &ep);
        if (errno != 0 || ep != tmp + n || !isfinite(dv)) { set_error(p->err, p->cap, "VM: JSON invalid number"); return 0; }
        out->is_integer = 0; out->as.real = dv; return 1;
    }
    set_error(p->err, p->cap, "VM: JSON unexpected character");
    return 0;
}
static int vm_json_esc(VmBuf *b, const unsigned char *p, size_t n) {
    if (!vmbuf_add(b, "\"", 1u)) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = p[i];
        if (c == '"') { if (!vmbuf_add(b, "\\\"", 2u)) return 0; }
        else if (c == '\\') { if (!vmbuf_add(b, "\\\\", 2u)) return 0; }
        else if (c == '\b') { if (!vmbuf_add(b, "\\b", 2u)) return 0; }
        else if (c == '\f') { if (!vmbuf_add(b, "\\f", 2u)) return 0; }
        else if (c == '\n') { if (!vmbuf_add(b, "\\n", 2u)) return 0; }
        else if (c == '\r') { if (!vmbuf_add(b, "\\r", 2u)) return 0; }
        else if (c == '\t') { if (!vmbuf_add(b, "\\t", 2u)) return 0; }
        else if (c < 0x20u) { char h[7]; snprintf(h, sizeof(h), "\\u%04x", c); if (!vmbuf_add(b, h, 6u)) return 0; }
        else { char ch = (char)c; if (!vmbuf_add(b, &ch, 1u)) return 0; }
    }
    return vmbuf_add(b, "\"", 1u);
}
static int vm_json_enc(VmBuf *b, Value v, int depth) {
    if (depth >= 64) return 0;
    if (v.type == V_NULL) return vmbuf_add(b, "null", 4u);
    if (v.type == V_BOOL) return vmbuf_add(b, v.as.boolean ? "true" : "false", v.as.boolean ? 4u : 5u);
    if (v.type == V_NUMBER) {
        char tmp[64];
        int n = v.is_integer ? snprintf(tmp, sizeof(tmp), "%" PRId64, v.as.integer)
                             : snprintf(tmp, sizeof(tmp), "%.15g", v.as.real);
        if (!v.is_integer && !isfinite(v.as.real)) return vmbuf_add(b, "null", 4u);
        return n > 0 && vmbuf_add(b, tmp, (size_t)n);
    }
    if (v.type == V_STRING) return vm_json_esc(b, v.as.string.p, v.as.string.n);
    if (v.type == V_LIST && v.as.list) {
        if (!vmbuf_add(b, "[", 1u)) return 0;
        for (size_t i = 0; i < v.as.list->length; i++) {
            if (i && !vmbuf_add(b, ",", 1u)) return 0;
            if (!vm_json_enc(b, v.as.list->items[i], depth + 1)) return 0;
        }
        return vmbuf_add(b, "]", 1u);
    }
    if (v.type == V_DICT && v.as.dict) {
        if (!vmbuf_add(b, "{", 1u)) return 0;
        for (size_t i = 0; i < v.as.dict->length; i++) {
            if (i && !vmbuf_add(b, ",", 1u)) return 0;
            if (!vm_json_esc(b, v.as.dict->entries[i].key, v.as.dict->entries[i].key_length)) return 0;
            if (!vmbuf_add(b, ":", 1u)) return 0;
            if (!vm_json_enc(b, v.as.dict->entries[i].value, depth + 1)) return 0;
        }
        return vmbuf_add(b, "}", 1u);
    }
    return vmbuf_add(b, "null", 4u);
}

static int dict_set(Dict *dict, Value key_value, Value value, Arena *arena, char *err, size_t cap) {
    char tmp[128]; const unsigned char *key; size_t n; unsigned char *temporary=NULL;
    if (!value_bytes(key_value,tmp,&key,&n,&temporary,err,cap)) return 0;
    size_t found=dict_find(dict,key,n);
    if(found!=SIZE_MAX){free(temporary);dict->entries[found].value=value;return 1;}
    if(dict->length==dict->capacity){
        size_t next=dict->capacity?dict->capacity*2:4;
        if(next<dict->capacity||next>VM_ARENA_LIMIT/sizeof(DictEntry)){free(temporary);set_error(err,cap,"VM: dictionary exceeds memory limit");return 0;}
        DictEntry *entries=(DictEntry*)arena_alloc(arena,next*sizeof(*entries),err,cap);if(!entries){free(temporary);return 0;}
        if(dict->length)memcpy(entries,dict->entries,dict->length*sizeof(*entries));
        dict->entries=entries;dict->capacity=next;
    }
    unsigned char *owned=(unsigned char*)arena_alloc(arena,n,err,cap);if(!owned){free(temporary);return 0;}
    if(n)memcpy(owned,key,n);
    free(temporary);dict->entries[dict->length++]=(DictEntry){owned,n,value};return 1;
}
static int truthy(Value v) { if (v.type == V_BOOL) return v.as.boolean; if (v.type == V_NULL) return 0; if (v.type == V_NUMBER) return v.is_integer ? v.as.integer != 0 : v.as.real != 0.0; if (v.type == V_STRING) return v.as.string.n != 0; return 0; }

static int push(Value *stack, size_t *sp, Value v, char *err, size_t cap) {
    if (*sp >= VM_STACK_LIMIT) { set_error(err, cap, "VM: operand stack overflow"); return 0; }
    stack[(*sp)++] = v; return 1;
}
static int pop(Value *stack, size_t *sp, Value *v, char *err, size_t cap, uint32_t pc) {
    if (*sp == 0) { set_error(err, cap, "VM: stack underflow at code offset %" PRIu32, pc); return 0; }
    *v = stack[--(*sp)]; return 1;
}
static int equal_values(Value a, Value b) {
    if (a.type != b.type) {
        if (is_number(a) && is_number(b)) return as_double(a) == as_double(b);
        return 0;
    }
    switch (a.type) {
        case V_NUMBER: return a.is_integer && b.is_integer ? a.as.integer == b.as.integer : as_double(a) == as_double(b);
        case V_STRING: return a.as.string.n == b.as.string.n && (!a.as.string.n || memcmp(a.as.string.p, b.as.string.p, a.as.string.n) == 0);
        case V_BOOL: return a.as.boolean == b.as.boolean;
        case V_NULL: return 1;
        case V_LIST: return a.as.list == b.as.list;
        default: return 0;
    }
}

typedef struct { uint32_t function_id, return_pc; size_t stack_base; Value *locals; } CallFrame;
static uint32_t sw_lookup_line(const Image *im, uint32_t code_off) {
    if (!im->debug || im->debug_size < 8u) return 0u;
    uint32_t n = rd32(im->debug + 4);
    uint32_t best = 0u;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = rd32(im->debug + 8u + i * 8u);
        uint32_t ln = rd32(im->debug + 8u + i * 8u + 4u);
        if (off <= code_off) best = ln;
        else break;
    }
    return best;
}

/* ---- منظف الذاكرة (mark and sweep) ---- */
static int gc_compare(const void *x, const void *y) {
    uintptr_t a = (uintptr_t)((const ArenaNode *)x)->ptr, b = (uintptr_t)((const ArenaNode *)y)->ptr;
    return a < b ? -1 : a > b;
}
/* يعلّم الكتلة التي تحوي المؤشر؛ يرجع 1 إذا عُلّمت الآن لأول مرة */
static int gc_mark(Arena *a, const void *ptr) {
    uintptr_t p = (uintptr_t)ptr;
    size_t lo = 0, hi = a->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if ((uintptr_t)a->nodes[mid].ptr <= p) lo = mid + 1u; else hi = mid;
    }
    if (!lo) return 0;
    ArenaNode *n = &a->nodes[lo - 1u];
    if (p >= (uintptr_t)n->ptr + n->size || n->marked) return 0;
    n->marked = 1;
    return 1;
}
typedef struct { Value *items; size_t count, room; int failed; } GcWork;
static void gc_push(GcWork *w, Value v) {
    if (v.type != V_STRING && v.type != V_LIST && v.type != V_DICT && v.type != V_ITER) return;
    if (w->count == w->room) {
        size_t room = w->room ? w->room * 2u : 256u;
        Value *items = (Value *)realloc(w->items, room * sizeof(*items));
        if (!items) { w->failed = 1; return; }
        w->items = items; w->room = room;
    }
    w->items[w->count++] = v;
}
static void gc_collect(Arena *a, const Image *im, const Value *stack, size_t sp, const CallFrame *frames, size_t depth) {
    if (!a->count) return;
    GcWork w = {0};
    qsort(a->nodes, a->count, sizeof(*a->nodes), gc_compare);
    for (size_t i = 0; i < sp; i++) gc_push(&w, stack[i]);
    for (size_t f = 0; f < depth; f++)
        for (size_t i = 0; i < im->functions[frames[f].function_id].locals; i++) gc_push(&w, frames[f].locals[i]);
    while (w.count && !w.failed) {
        Value v = w.items[--w.count];
        if (v.type == V_STRING) {
            (void)gc_mark(a, v.as.string.p);
        } else if (v.type == V_LIST && v.as.list && gc_mark(a, v.as.list)) {
            (void)gc_mark(a, v.as.list->items);
            for (size_t i = 0; i < v.as.list->length; i++) gc_push(&w, v.as.list->items[i]);
        } else if (v.type == V_DICT && v.as.dict && gc_mark(a, v.as.dict)) {
            (void)gc_mark(a, v.as.dict->entries);
            for (size_t i = 0; i < v.as.dict->length; i++) {
                (void)gc_mark(a, v.as.dict->entries[i].key);
                gc_push(&w, v.as.dict->entries[i].value);
            }
        } else if (v.type == V_ITER && v.as.iterator && gc_mark(a, v.as.iterator)) {
            (void)gc_mark(a, v.as.iterator->items);
            for (size_t i = 0; i < v.as.iterator->length; i++) gc_push(&w, v.as.iterator->items[i]);
        }
    }
    /* إذا نفدت الذاكرة أثناء التعليم لا نحذف شيئاً */
    size_t kept = 0;
    for (size_t i = 0; i < a->count; i++) {
        if (a->nodes[i].marked || w.failed) {
            a->nodes[i].marked = 0;
            a->nodes[kept++] = a->nodes[i];
        } else {
            a->bytes -= a->nodes[i].size + sizeof(ArenaNode);
            free(a->nodes[i].ptr);
        }
    }
    a->count = kept;
    free(w.items);
    a->next_gc = a->bytes * 2u;
    if (a->next_gc < VM_GC_MIN) a->next_gc = VM_GC_MIN;
    if (a->next_gc > VM_ARENA_LIMIT / 4u * 3u) a->next_gc = VM_ARENA_LIMIT / 4u * 3u;
}

static int execute(const Image *im, uint64_t step_limit, FILE *out, char *err, size_t cap) {
    Value *stack = (Value *)calloc(VM_STACK_LIMIT, sizeof(*stack));
    CallFrame *frames=(CallFrame*)calloc(VM_CALL_DEPTH_LIMIT,sizeof(*frames));
    Value *locals=(Value*)calloc(im->functions[0].locals?im->functions[0].locals:1,sizeof(*locals));
    if(!stack||!frames||!locals){set_error(err,cap,"VM: out of memory allocating execution state");free(stack);free(frames);free(locals);return 0;}
    for(uint16_t i=0;i<im->functions[0].locals;++i)locals[i]=value_uninit();
    size_t depth=1,frame_bytes=(size_t)(im->functions[0].locals?im->functions[0].locals:1)*sizeof(Value);
    if(frame_bytes>VM_FRAME_MEMORY_LIMIT){set_error(err,cap,"VM: frame memory limit exceeded");free(stack);free(frames);free(locals);return 0;}
    frames[0]=(CallFrame){0,0,0,locals};
    typedef struct { size_t depth; size_t sp; uint32_t target_pc; } TryHandler;
    TryHandler try_stack[64]; size_t try_sp = 0;
    size_t sp=0; uint32_t pc=im->functions[0].start, last_at=pc; size_t steps=0; Arena arena={0}; int ok=0;
    uint64_t eff_limit = step_limit ? step_limit : VM_STEP_LIMIT;
vm_dispatch:
    while (pc < im->code_size) {
        const Function *active=&im->functions[frames[depth-1].function_id];
        uint64_t active_end=(uint64_t)active->start+active->length;
        if (pc<active->start||(uint64_t)pc>=active_end) { set_error(err,cap,"VM: function execution reached the end without RETURN or HALT"); goto done; }
        if (++steps > (step_limit ? step_limit : VM_STEP_LIMIT)) { set_error(err, cap, "VM: instruction budget (%" PRIu64 ") exceeded — use --max-steps <N> to raise it", (uint64_t)(step_limit ? step_limit : VM_STEP_LIMIT)); goto done; }
        /* نقطة آمنة: كل القيم الحية الآن في المكدس أو المتغيرات المحلية */
#ifdef VM_GC_STRESS
        gc_collect(&arena, im, stack, sp, frames, depth);
#endif
        if (arena.bytes > (arena.next_gc ? arena.next_gc : VM_GC_MIN)) gc_collect(&arena, im, stack, sp, frames, depth);
        uint32_t at = pc; last_at = at; unsigned op = im->code[pc++]; Value a, b, v; uint16_t slot; uint32_t id; locals=frames[depth-1].locals;
        switch (op) {
            case OP_CONST:
                id = rd32(im->code + pc); pc += 4;
                if (!push(stack, &sp, constant_value(&im->constants[id]), err, cap)) goto done;
                break;
            case OP_LOAD_LOCAL:
                slot = rd16(im->code + pc); pc += 2;
                if (locals[slot].type == V_UNINIT) { set_error(err, cap, "VM: read of uninitialized local slot %u at code offset %" PRIu32, slot, at); goto done; }
                if (!push(stack, &sp, locals[slot], err, cap)) goto done;
                break;
            case OP_STORE_LOCAL:
                slot = rd16(im->code + pc); pc += 2;
                if (!pop(stack, &sp, &locals[slot], err, cap, at)) goto done;
                break;
            case OP_POP: if (!pop(stack, &sp, &v, err, cap, at)) goto done; break;
            case OP_DUP:
                if (!sp) { set_error(err, cap, "VM: stack underflow at code offset %" PRIu32, at); goto done; }
                if (!push(stack, &sp, stack[sp - 1], err, cap)) goto done;
                break;
            case OP_NEG:
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                if (!is_number(a)) { set_error(err, cap, "VM: NEG expects a number at code offset %" PRIu32, at); goto done; }
                if (a.is_integer && a.as.integer != INT64_MIN) a.as.integer = -a.as.integer;
                else { double negated = -as_double(a); a.is_integer = 0; a.as.real = negated; }
                if (!push(stack, &sp, a, err, cap)) goto done;
                break;
            case OP_NOT:
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                if (a.type != V_BOOL) { set_error(err, cap, "VM: NOT expects a boolean at code offset %" PRIu32, at); goto done; }
                a.as.boolean = !a.as.boolean;
                if (!push(stack, &sp, a, err, cap)) goto done;
                break;
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
                if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                if (op == OP_ADD && (a.type == V_STRING || b.type == V_STRING)) {
                    char left[128], right[128]; const unsigned char *lp, *rp; size_t ln, rn; unsigned char *left_owned=NULL,*right_owned=NULL;
                    if(!value_bytes(a,left,&lp,&ln,&left_owned,err,cap)||!value_bytes(b,right,&rp,&rn,&right_owned,err,cap)){free(left_owned);free(right_owned);goto done;}
                    if (ln > VM_ARENA_LIMIT || rn > VM_ARENA_LIMIT - ln) { free(left_owned);free(right_owned);set_error(err, cap, "VM: string exceeds memory limit at code offset %" PRIu32, at); goto done; }
                    unsigned char *joined = (unsigned char *)arena_alloc(&arena, ln + rn, err, cap);
                    if (!joined) { free(left_owned);free(right_owned); goto done; }
                    memcpy(joined, lp, ln); memcpy(joined + ln, rp, rn);
                    free(left_owned);free(right_owned);
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = joined; v.as.string.n = ln + rn;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                    break;
                }
                if (!is_number(a) || !is_number(b)) { set_error(err, cap, "VM: arithmetic opcode expects numbers at code offset %" PRIu32, at); goto done; }
                if ((op == OP_DIV || op == OP_MOD) && as_double(b) == 0.0) { set_error(err, cap, "VM: division by zero at code offset %" PRIu32, at); goto done; }
                v = value_uninit(); v.type = V_NUMBER;
                if (a.is_integer && b.is_integer && op != OP_DIV) {
                    int64_t x = a.as.integer, y = b.as.integer, z = 0; int overflow = 0;
                    if (op == OP_ADD) { overflow = (y > 0 && x > INT64_MAX - y) || (y < 0 && x < INT64_MIN - y); if (!overflow) z = x + y; }
                    else if (op == OP_SUB) { overflow = (y < 0 && x > INT64_MAX + y) || (y > 0 && x < INT64_MIN + y); if (!overflow) z = x - y; }
                    else if (op == OP_MUL) {
                        if (x == 0 || y == 0) z = 0;
                        else if ((x == -1 && y == INT64_MIN) || (y == -1 && x == INT64_MIN)) overflow = 1;
                        else if (x > 0 ? (y > 0 ? x > INT64_MAX / y : y < INT64_MIN / x) : (y > 0 ? x < INT64_MIN / y : x < INT64_MAX / y)) overflow = 1;
                        if (!overflow) z = x * y;
                    } else if (op == OP_MOD) { if (x == INT64_MIN && y == -1) z = 0; else z = x % y; }
                    if (overflow) { set_error(err, cap, "VM: integer overflow at code offset %" PRIu32, at); goto done; }
                    v.is_integer = 1; v.as.integer = z;
                } else {
                    double x = as_double(a), y = as_double(b); v.is_integer = 0;
                    if (op == OP_ADD) v.as.real = x + y; else if (op == OP_SUB) v.as.real = x - y; else if (op == OP_MUL) v.as.real = x * y; else if (op == OP_DIV) v.as.real = x / y; else v.as.real = fmod(x, y);
                    if (!isfinite(v.as.real)) { set_error(err, cap, "VM: numeric result is not finite at code offset %" PRIu32, at); goto done; }
                }
                if (!push(stack, &sp, v, err, cap)) goto done;
                break;
            case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR:
                if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                if (!is_number(a) || !a.is_integer || !is_number(b) || !b.is_integer) {
                    set_error(err, cap, "VM: bitwise operator expects integers at code offset %" PRIu32, at);
                    goto done;
                }
                v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1;
                {
                    uint64_t x = (uint64_t)a.as.integer;
                    int64_t y = b.as.integer;
                    if (op == OP_BAND) v.as.integer = (int64_t)(x & (uint64_t)y);
                    else if (op == OP_BOR) v.as.integer = (int64_t)(x | (uint64_t)y);
                    else if (op == OP_BXOR) v.as.integer = (int64_t)(x ^ (uint64_t)y);
                    else if (op == OP_SHL) {
                        if (y < 0 || y >= 64) { set_error(err, cap, "VM: shift count out of range (0..63)"); goto done; }
                        v.as.integer = (int64_t)(x << (unsigned)y);
                    } else {
                        if (y < 0 || y >= 64) { set_error(err, cap, "VM: shift count out of range (0..63)"); goto done; }
                        v.as.integer = (int64_t)(x >> (unsigned)y);
                    }
                }
                if (!push(stack, &sp, v, err, cap)) goto done;
                break;
            case OP_BNOT:
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                if (!is_number(a) || !a.is_integer) {
                    set_error(err, cap, "VM: bitwise '~' expects an integer at code offset %" PRIu32, at);
                    goto done;
                }
                v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1;
                v.as.integer = (int64_t)(~(uint64_t)a.as.integer);
                if (!push(stack, &sp, v, err, cap)) goto done;
                break;
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_AND: case OP_OR:
                if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                v = value_uninit(); v.type = V_BOOL;
                if (op == OP_EQ || op == OP_NE) { int eq = equal_values(a, b); v.as.boolean = op == OP_EQ ? eq : !eq; }
                else if (op == OP_AND || op == OP_OR) {
                    if (a.type != V_BOOL || b.type != V_BOOL) { set_error(err, cap, "VM: logical opcode expects booleans at code offset %" PRIu32, at); goto done; }
                    v.as.boolean = op == OP_AND ? (a.as.boolean && b.as.boolean) : (a.as.boolean || b.as.boolean);
                } else {
                    if (is_number(a) && is_number(b)) { double x = as_double(a), y = as_double(b); v.as.boolean = op == OP_LT ? x < y : op == OP_LE ? x <= y : op == OP_GT ? x > y : x >= y; }
                    else if (a.type == V_STRING && b.type == V_STRING) { size_t n = a.as.string.n < b.as.string.n ? a.as.string.n : b.as.string.n; int cmp = n ? memcmp(a.as.string.p, b.as.string.p, n) : 0; if (!cmp) cmp = a.as.string.n < b.as.string.n ? -1 : a.as.string.n > b.as.string.n ? 1 : 0; v.as.boolean = op == OP_LT ? cmp < 0 : op == OP_LE ? cmp <= 0 : op == OP_GT ? cmp > 0 : cmp >= 0; }
                    else { set_error(err, cap, "VM: comparison operands have incompatible types at code offset %" PRIu32, at); goto done; }
                }
                if (!push(stack, &sp, v, err, cap)) goto done;
                break;
            case OP_JUMP: case OP_JUMP_IF_FALSE: {
                int32_t rel; uint32_t bits = rd32(im->code + pc); memcpy(&rel, &bits, sizeof(rel)); pc += 4;
                int take = 1;
                if (op == OP_JUMP_IF_FALSE) { if (!pop(stack, &sp, &a, err, cap, at)) goto done; take = !truthy(a); }
                if (take) pc = (uint32_t)((int64_t)pc + rel);
                break;
            }
            case OP_PRINT:
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                print_value(out, a); fputc('\n', out);
                if (ferror(out)) { set_error(err, cap, "VM: output write failed"); goto done; }
                break;
            case OP_CALL: {
                uint16_t target=rd16(im->code+pc); uint8_t argc=im->code[pc+2]; pc+=3;
                const Function *callee=&im->functions[target];
                if(depth>=VM_CALL_DEPTH_LIMIT){set_error(err,cap,"VM: call depth limit (400) exceeded at code offset %" PRIu32,at);goto done;}
                if(sp<argc){set_error(err,cap,"VM: stack underflow for CALL at code offset %" PRIu32,at);goto done;}
                size_t bytes=(size_t)(callee->locals?callee->locals:1)*sizeof(Value);
                if(bytes>VM_FRAME_MEMORY_LIMIT-frame_bytes){set_error(err,cap,"VM: frame memory limit exceeded");goto done;}
                Value *newlocals=(Value*)calloc(callee->locals?callee->locals:1,sizeof(Value));
                if(!newlocals){set_error(err,cap,"VM: out of memory allocating function frame");goto done;}
                for(uint16_t k=0;k<callee->locals;++k)newlocals[k]=value_uninit();
                size_t base=sp-argc;for(uint8_t k=0;k<argc;++k)newlocals[k]=stack[base+k];sp=base;
                frames[depth++]=(CallFrame){target,pc,base,newlocals};frame_bytes+=bytes;pc=callee->start;break;
            }
            case OP_RETURN: {
                if(depth==1){set_error(err,cap,"VM: RETURN is not allowed from main at code offset %" PRIu32,at);goto done;}
                if(sp<=frames[depth-1].stack_base){set_error(err,cap,"VM: RETURN requires one result at code offset %" PRIu32,at);goto done;}
                v=stack[--sp]; CallFrame old=frames[--depth];
                size_t bytes=(size_t)(im->functions[old.function_id].locals?im->functions[old.function_id].locals:1)*sizeof(Value);
                free(old.locals);frame_bytes-=bytes;sp=old.stack_base;
                if(!push(stack,&sp,v,err,cap))goto done;
                pc=old.return_pc;break;
            }
            case OP_TRY_PUSH: {
                int32_t rel; uint32_t bits = rd32(im->code + pc); pc += 4;
                memcpy(&rel, &bits, 4);
                if (try_sp >= 64u) { set_error(err, cap, "VM: try nesting limit exceeded"); goto done; }
                try_stack[try_sp].depth = depth;
                try_stack[try_sp].sp = sp;
                try_stack[try_sp].target_pc = (uint32_t)((int64_t)pc + rel);
                try_sp++;
                break;
            }
            case OP_TRY_POP:
                if (try_sp > 0u) try_sp--;
                break;
            case OP_THROW: {
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                char tmp[128]; const unsigned char *cp = NULL; size_t cn = 0; unsigned char *owned = NULL;
                if (!value_bytes(a, tmp, &cp, &cn, &owned, err, cap)) goto done;
                size_t copy_n = cn < (cap > 1u ? cap - 1u : 0u) ? cn : (cap > 1u ? cap - 1u : 0u);
                if (copy_n) memcpy(err, cp, copy_n);
                err[copy_n] = '\0';
                free(owned);
                goto done;
            }
            case OP_HALT: if(depth!=1){set_error(err,cap,"VM: HALT is only allowed in main");goto done;} ok=1;goto done;
            case OP_MAKE_LIST: {
                uint16_t count=rd16(im->code+pc); pc+=2;
                if(sp<count){set_error(err,cap,"VM: stack underflow for MAKE_LIST at code offset %" PRIu32,at);goto done;}
                List *list=(List*)arena_alloc(&arena,sizeof(*list),err,cap); if(!list)goto done;
                list->length=count; list->capacity=count; list->items=(Value*)arena_alloc(&arena,(size_t)count*sizeof(Value),err,cap); if(count&&!list->items)goto done;
                size_t base=sp-count; for(uint16_t i=0;i<count;i++)list->items[i]=stack[base+i]; sp=base;
                v=value_uninit();v.type=V_LIST;v.as.list=list;if(!push(stack,&sp,v,err,cap))goto done; break;
            }
            case OP_GET_INDEX: {
                if(!pop(stack,&sp,&b,err,cap,at)||!pop(stack,&sp,&a,err,cap,at))goto done;
                if(a.type!=V_LIST||!a.as.list){set_error(err,cap,"VM: GET_INDEX expects a list at code offset %" PRIu32,at);goto done;}
                if(!b.is_integer||b.type!=V_NUMBER||b.as.integer<0||(uint64_t)b.as.integer>=a.as.list->length){set_error(err,cap,"VM: list index %" PRId64 " (Shaawi index %" PRId64 ") out of bounds at code offset %" PRIu32,b.type==V_NUMBER&&b.is_integer?b.as.integer:-1,b.type==V_NUMBER&&b.is_integer&&b.as.integer<INT64_MAX?b.as.integer+1:-1,at);goto done;}
                if(!push(stack,&sp,a.as.list->items[(size_t)b.as.integer],err,cap))goto done;
                break;
            }
            case OP_SET_INDEX: {
                Value value; if(!pop(stack,&sp,&value,err,cap,at)||!pop(stack,&sp,&b,err,cap,at)||!pop(stack,&sp,&a,err,cap,at))goto done;
                if(a.type!=V_LIST||!a.as.list){set_error(err,cap,"VM: SET_INDEX expects a list at code offset %" PRIu32,at);goto done;}
                if(b.type!=V_NUMBER||!b.is_integer||b.as.integer<0||(uint64_t)b.as.integer>=a.as.list->length){set_error(err,cap,"VM: list index %" PRId64 " (Shaawi index %" PRId64 ") out of bounds at code offset %" PRIu32,b.type==V_NUMBER&&b.is_integer?b.as.integer:-1,b.type==V_NUMBER&&b.is_integer&&b.as.integer<INT64_MAX?b.as.integer+1:-1,at);goto done;}
                a.as.list->items[(size_t)b.as.integer]=value; if(!push(stack,&sp,value,err,cap))goto done; break;
            }
            case OP_MAKE_DICT: {
                uint16_t count=rd16(im->code+pc);pc+=2;size_t needed=(size_t)count*2;
                if(sp<needed){set_error(err,cap,"VM: stack underflow for MAKE_DICT at code offset %" PRIu32,at);goto done;}
                Dict *dict=(Dict*)arena_alloc(&arena,sizeof(*dict),err,cap);if(!dict)goto done;
                size_t base=sp-needed;
                for(uint16_t i=0;i<count;i++)if(!dict_set(dict,stack[base+(size_t)i*2],stack[base+(size_t)i*2+1],&arena,err,cap))goto done;
                sp=base;v=value_uninit();v.type=V_DICT;v.as.dict=dict;if(!push(stack,&sp,v,err,cap))goto done;break;
            }
            case OP_GET_ITEM: {
                if(!pop(stack,&sp,&b,err,cap,at)||!pop(stack,&sp,&a,err,cap,at))goto done;
                if(a.type==V_LIST&&a.as.list){
                    if(b.type!=V_NUMBER||!b.is_integer||b.as.integer<1||(uint64_t)b.as.integer>a.as.list->length){set_error(err,cap,"VM: list index %" PRId64 " out of bounds (Shaawi lists are 1-based: 1..%zu) at code offset %" PRIu32,b.type==V_NUMBER&&b.is_integer?b.as.integer:-1,a.as.list->length,at);goto done;}
                    v=a.as.list->items[(size_t)(b.as.integer-1)];
                }else if(a.type==V_DICT&&a.as.dict){
                    char tmp[128];const unsigned char *key;size_t n;unsigned char *temporary=NULL;
                    if(!value_bytes(b,tmp,&key,&n,&temporary,err,cap))goto done;
                    size_t pos=dict_find(a.as.dict,key,n);free(temporary);
                    v=pos==SIZE_MAX?value_uninit():a.as.dict->entries[pos].value;if(pos==SIZE_MAX)v.type=V_NULL;
                }else{set_error(err,cap,"VM: GET_ITEM expects a list or dictionary at code offset %" PRIu32,at);goto done;}
                if(!push(stack,&sp,v,err,cap))goto done;
                break;
            }
            case OP_SET_ITEM: {
                Value value;if(!pop(stack,&sp,&value,err,cap,at)||!pop(stack,&sp,&b,err,cap,at)||!pop(stack,&sp,&a,err,cap,at))goto done;
                if(a.type==V_LIST&&a.as.list){
                    if(b.type!=V_NUMBER||!b.is_integer||b.as.integer<1||(uint64_t)b.as.integer>a.as.list->length){set_error(err,cap,"VM: list index %" PRId64 " out of bounds (Shaawi lists are 1-based: 1..%zu) at code offset %" PRIu32,b.type==V_NUMBER&&b.is_integer?b.as.integer:-1,a.as.list->length,at);goto done;}
                    a.as.list->items[(size_t)(b.as.integer-1)]=value;
                }else if(a.type==V_DICT&&a.as.dict){if(!dict_set(a.as.dict,b,value,&arena,err,cap))goto done;
                }else{set_error(err,cap,"VM: SET_ITEM expects a list or dictionary at code offset %" PRIu32,at);goto done;}
                if(!push(stack,&sp,value,err,cap))goto done;
                break;
            }
            case OP_ITER_INIT: {
                if (!pop(stack,&sp,&a,err,cap,at)) goto done;
                size_t length=0; Value *items=NULL;
                if (a.type==V_LIST&&a.as.list) {
                    length=a.as.list->length; items=a.as.list->items;
                } else if (a.type==V_DICT&&a.as.dict) {
                    length=a.as.dict->length;
                } else { set_error(err,cap,"VM: ITER_INIT expects a list or dictionary at code offset %" PRIu32,at); goto done; }
                if (length>SIZE_MAX/sizeof(Value)) { set_error(err,cap,"VM: iterator snapshot size overflow at code offset %" PRIu32,at); goto done; }
                Iterator *iterator=(Iterator*)arena_alloc(&arena,sizeof(*iterator),err,cap); if(!iterator)goto done;
                iterator->length=length;
                iterator->items=(Value*)arena_alloc(&arena,length*sizeof(Value),err,cap); if(length&&!iterator->items)goto done;
                if(a.type==V_LIST&&length) memcpy(iterator->items,items,length*sizeof(Value));
                else if(a.type==V_DICT) for(size_t i=0;i<length;i++) {
                    Value key=value_uninit(); key.type=V_STRING;
                    key.as.string.p=a.as.dict->entries[i].key; key.as.string.n=a.as.dict->entries[i].key_length;
                    iterator->items[i]=key;
                }
                v=value_uninit();v.type=V_ITER;v.as.iterator=iterator;
                if(!push(stack,&sp,v,err,cap))goto done;
                break;
            }
            case OP_LEN: {
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                int64_t len = 0;
                if (a.type == V_LIST && a.as.list) len = (int64_t)a.as.list->length;
                else if (a.type == V_DICT && a.as.dict) len = (int64_t)a.as.dict->length;
                else if (a.type == V_STRING) {
                    const unsigned char *p = a.as.string.p;
                    size_t n = a.as.string.n;
                    for (size_t i = 0; i < n; ++i) {
                        if ((p[i] & 0xC0u) != 0x80u) len++;
                    }
                } else {
                    set_error(err, cap, "VM: len/طول expects a list, dictionary, or string at code offset %" PRIu32, at);
                    goto done;
                }
                if (!push(stack, &sp, (Value){V_NUMBER, 1, {.integer = len}}, err, cap)) goto done;
                break;
            }
            case OP_PUSH: {
                if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                if (a.type != V_LIST || !a.as.list) {
                    set_error(err, cap, "VM: push/أضف expects a list at code offset %" PRIu32, at);
                    goto done;
                }
                List *ls = a.as.list;
                if (ls->length >= ls->capacity) {
                    size_t ncap = ls->capacity ? ls->capacity * 2 : 4;
                    if (ncap < ls->capacity || ncap > VM_ARENA_LIMIT / sizeof(Value)) {
                        set_error(err, cap, "VM: list memory limit exceeded");
                        goto done;
                    }
                    Value *nitems = (Value *)arena_alloc(&arena, ncap * sizeof(Value), err, cap);
                    if (!nitems) goto done;
                    if (ls->length && ls->items) memcpy(nitems, ls->items, ls->length * sizeof(Value));
                    ls->items = nitems;
                    ls->capacity = ncap;
                }
                ls->items[ls->length++] = b;
                if (!push(stack, &sp, (Value){V_NUMBER, 1, {.integer = (int64_t)ls->length}}, err, cap)) goto done;
                break;
            }
            case OP_POP_ITEM: {
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                if (a.type != V_LIST || !a.as.list) {
                    set_error(err, cap, "VM: pop/احذف expects a list at code offset %" PRIu32, at);
                    goto done;
                }
                List *ls = a.as.list;
                v = ls->length ? ls->items[--ls->length] : (Value){V_NULL, 0, {.integer = 0}};
                if (!push(stack, &sp, v, err, cap)) goto done;
                break;
            }
            case OP_TYPEOF: {
                if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                const char *tn = "null";
                switch (a.type) {
                    case V_NUMBER: tn = "number"; break;
                    case V_STRING: tn = "string"; break;
                    case V_BOOL:   tn = "bool"; break;
                    case V_LIST:   tn = "list"; break;
                    case V_DICT:   tn = "dict"; break;
                    default:       tn = "null"; break;
                }
                Value ts;
                ts.type = V_STRING; ts.is_integer = 0;
                ts.as.string.p = (const unsigned char *)tn;
                ts.as.string.n = strlen(tn);
                if (!push(stack, &sp, ts, err, cap)) goto done;
                break;
            }
            case OP_ITER_NEXT: {
                if(!pop(stack,&sp,&a,err,cap,at))goto done;
                if(a.type!=V_ITER||!a.as.iterator){set_error(err,cap,"VM: ITER_NEXT expects an iterator at code offset %" PRIu32,at);goto done;}
                v=value_uninit();v.type=V_BOOL;v.as.boolean=a.as.iterator->index<a.as.iterator->length;
                if(!push(stack,&sp,v,err,cap))goto done;
                if(v.as.boolean) v=a.as.iterator->items[a.as.iterator->index++]; else v.type=V_NULL;
                if(!push(stack,&sp,v,err,cap))goto done;
                break;
            }
            case OP_SYS: {
                unsigned sub = im->code[pc++];
                static uint64_t vm_rng_state = 0u;
                if (sub == 0u) { /* read_file(path) -> string | null */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: read_file expects a string path"); goto done; }
                    char *path = (char *)malloc(a.as.string.n + 1u);
                    if (!path) { set_error(err, cap, "VM: out of memory in read_file"); goto done; }
                    if (a.as.string.n) memcpy(path, a.as.string.p, a.as.string.n);
                    path[a.as.string.n] = '\0';
                    FILE *fp = fopen(path, "rb");
                    free(path);
                    if (!fp) {
                        v = value_uninit(); v.type = V_NULL;
                        if (!push(stack, &sp, v, err, cap)) goto done;
                        break;
                    }
                    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); set_error(err, cap, "VM: read_file seek failed"); goto done; }
                    long sz = ftell(fp);
                    if (sz < 0 || (uint64_t)sz > VM_FILE_LIMIT || fseek(fp, 0, SEEK_SET) != 0) {
                        fclose(fp); set_error(err, cap, "VM: read_file size limit exceeded"); goto done;
                    }
                    unsigned char *buf = (unsigned char *)arena_alloc(&arena, sz ? (size_t)sz : 1u, err, cap);
                    if (!buf) { fclose(fp); goto done; }
                    size_t got = sz ? fread(buf, 1u, (size_t)sz, fp) : 0u;
                    int ferr = ferror(fp); fclose(fp);
                    if (ferr || got != (size_t)sz) { set_error(err, cap, "VM: read_file read failed"); goto done; }
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = buf; v.as.string.n = (size_t)sz;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 1u) { /* write_file(path, content) -> bool */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: write_file expects a string path"); goto done; }
                    char *path = (char *)malloc(a.as.string.n + 1u);
                    if (!path) { set_error(err, cap, "VM: out of memory in write_file"); goto done; }
                    if (a.as.string.n) memcpy(path, a.as.string.p, a.as.string.n);
                    path[a.as.string.n] = '\0';
                    char tmp[128]; const unsigned char *cp = NULL; size_t cn = 0; unsigned char *owned = NULL;
                    if (!value_bytes(b, tmp, &cp, &cn, &owned, err, cap)) { free(path); goto done; }
                    FILE *fp = fopen(path, "wb");
                    free(path);
                    int ok = 0;
                    if (fp) {
                        size_t wr = cn ? fwrite(cp, 1u, cn, fp) : 0u;
                        ok = (!ferror(fp) && wr == cn);
                        if (fclose(fp) != 0) ok = 0;
                    }
                    free(owned);
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = ok;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 2u) { /* time() -> int64 Unix seconds */
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = (int64_t)time(NULL);
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 3u) { /* random(max) -> int 1..max */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer || a.as.integer < 1) {
                        set_error(err, cap, "VM: random expects an integer >= 1"); goto done;
                    }
                    if (vm_rng_state == 0u) {
                        vm_rng_state = ((uint64_t)time(NULL) ^ 0x9e3779b97f4a7c15ULL);
                        if (vm_rng_state == 0u) vm_rng_state = 88172645463325252ULL;
                    }
                    uint64_t x = vm_rng_state;
                    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
                    vm_rng_state = x;
                    uint64_t r = (x * 2685821657736338717ULL) % (uint64_t)a.as.integer;
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = (int64_t)(r + 1u);
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 4u) { /* str(x) -> string */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    char tmp[128]; const unsigned char *cp = NULL; size_t cn = 0; unsigned char *owned = NULL;
                    if (!value_bytes(a, tmp, &cp, &cn, &owned, err, cap)) goto done;
                    unsigned char *buf = (unsigned char *)arena_alloc(&arena, cn ? cn : 1u, err, cap);
                    if (!buf) { free(owned); goto done; }
                    if (cn) memcpy(buf, cp, cn);
                    free(owned);
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = buf; v.as.string.n = cn;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 5u) { /* num(x) -> int | float */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    v = value_uninit(); v.type = V_NUMBER;
                    if (a.type == V_NUMBER) {
                        v = a;
                    } else if (a.type == V_BOOL) {
                        v.is_integer = 1; v.as.integer = a.as.boolean ? 1 : 0;
                    } else if (a.type == V_STRING) {
                        char *buf = (char *)malloc(a.as.string.n + 1u);
                        if (!buf) { set_error(err, cap, "VM: out of memory in num"); goto done; }
                        if (a.as.string.n) memcpy(buf, a.as.string.p, a.as.string.n);
                        buf[a.as.string.n] = '\0';
                        char *s = buf;
                        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
                        if (*s == '\0') { free(buf); set_error(err, cap, "VM: cannot convert empty string to number"); goto done; }
                        char *endp = NULL;
                        errno = 0;
                        int is_flt = (strchr(s, '.') != NULL || strchr(s, 'e') != NULL || strchr(s, 'E') != NULL);
                        if (!is_flt) {
                            long long iv = strtoll(s, &endp, 10);
                            while (endp && (*endp == ' ' || *endp == '\t' || *endp == '\r' || *endp == '\n')) endp++;
                            if (errno == 0 && endp && *endp == '\0') {
                                v.is_integer = 1; v.as.integer = (int64_t)iv;
                                free(buf);
                                if (!push(stack, &sp, v, err, cap)) goto done;
                                break;
                            }
                        }
                        errno = 0;
                        double dv = strtod(s, &endp);
                        while (endp && (*endp == ' ' || *endp == '\t' || *endp == '\r' || *endp == '\n')) endp++;
                        if (errno != 0 || !endp || *endp != '\0' || !isfinite(dv)) {
                            free(buf); set_error(err, cap, "VM: invalid number string"); goto done;
                        }
                        v.is_integer = 0; v.as.real = dv;
                        free(buf);
                    } else {
                        set_error(err, cap, "VM: cannot convert value to number"); goto done;
                    }
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 6u) { /* json_decode(str) -> value */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: json_decode expects a string"); goto done; }
                    VmJsonP jp = { (const char *)a.as.string.p, a.as.string.n, 0u, 0, &arena, err, cap };
                    if (!vmjp_val(&jp, &v)) goto done;
                    vmjp_ws(&jp);
                    if (jp.pos != jp.len) { set_error(err, cap, "VM: JSON trailing characters"); goto done; }
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 7u) { /* json_encode(val) -> string */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    VmBuf b = {0};
                    if (!vm_json_enc(&b, a, 0)) { free(b.d); set_error(err, cap, "VM: json_encode failed"); goto done; }
                    unsigned char *own = (unsigned char *)arena_alloc(&arena, b.len ? b.len : 1u, err, cap);
                    if (!own) { free(b.d); goto done; }
                    if (b.len) memcpy(own, b.d, b.len);
                    free(b.d);
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = own; v.as.string.n = b.len;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 8u) { /* split(str, sep) -> list of strings */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING || b.type != V_STRING) { set_error(err, cap, "VM: split expects two strings"); goto done; }
                    List *ls = (List *)arena_alloc(&arena, sizeof(*ls), err, cap);
                    if (!ls) goto done;
                    ls->length = 0; ls->capacity = 0; ls->items = NULL;
                    const unsigned char *s = a.as.string.p, *sep = b.as.string.p;
                    size_t slen = a.as.string.n, seplen = b.as.string.n;
                    size_t pos = 0;
                    if (seplen == 0u) {
                        while (pos < slen) {
                            size_t next = pos + 1u;
                            while (next < slen && (s[next] & 0xC0u) == 0x80u) next++;
                            size_t cl = next - pos;
                            unsigned char *own = (unsigned char *)arena_alloc(&arena, cl, err, cap);
                            if (!own) goto done;
                            memcpy(own, s + pos, cl);
                            if (ls->length >= ls->capacity) {
                                size_t nc = ls->capacity ? ls->capacity * 2u : 4u;
                                Value *ni = (Value *)arena_alloc(&arena, nc * sizeof(Value), err, cap);
                                if (!ni) goto done;
                                if (ls->length) memcpy(ni, ls->items, ls->length * sizeof(Value));
                                ls->items = ni; ls->capacity = nc;
                            }
                            Value item = value_uninit(); item.type = V_STRING; item.as.string.p = own; item.as.string.n = cl;
                            ls->items[ls->length++] = item;
                            pos = next;
                        }
                    } else {
                        for (;;) {
                            size_t found = slen;
                            if (pos + seplen <= slen) {
                                for (size_t i = pos; i + seplen <= slen; i++) {
                                    if (memcmp(s + i, sep, seplen) == 0) { found = i; break; }
                                }
                            }
                            size_t cl = found - pos;
                            unsigned char *own = (unsigned char *)arena_alloc(&arena, cl ? cl : 1u, err, cap);
                            if (!own) goto done;
                            if (cl) memcpy(own, s + pos, cl);
                            if (ls->length >= ls->capacity) {
                                size_t nc = ls->capacity ? ls->capacity * 2u : 4u;
                                Value *ni = (Value *)arena_alloc(&arena, nc * sizeof(Value), err, cap);
                                if (!ni) goto done;
                                if (ls->length) memcpy(ni, ls->items, ls->length * sizeof(Value));
                                ls->items = ni; ls->capacity = nc;
                            }
                            Value item = value_uninit(); item.type = V_STRING; item.as.string.p = own; item.as.string.n = cl;
                            ls->items[ls->length++] = item;
                            if (found == slen) break;
                            pos = found + seplen;
                        }
                    }
                    v = value_uninit(); v.type = V_LIST; v.as.list = ls;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 9u) { /* contains(str, needle) -> bool */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING || b.type != V_STRING) { set_error(err, cap, "VM: contains expects two strings"); goto done; }
                    int found = 0;
                    if (b.as.string.n == 0u) found = 1;
                    else if (b.as.string.n <= a.as.string.n) {
                        for (size_t i = 0; i + b.as.string.n <= a.as.string.n; i++) {
                            if (memcmp(a.as.string.p + i, b.as.string.p, b.as.string.n) == 0) { found = 1; break; }
                        }
                    }
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = found;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 10u) { /* replace(str, old, new) -> string */
                    Value c;
                    if (!pop(stack, &sp, &c, err, cap, at) || !pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING || b.type != V_STRING || c.type != V_STRING) {
                        set_error(err, cap, "VM: replace expects three strings"); goto done;
                    }
                    const unsigned char *s = a.as.string.p, *oldp = b.as.string.p, *newp = c.as.string.p;
                    size_t slen = a.as.string.n, olen = b.as.string.n, nlen = c.as.string.n;
                    if (olen == 0u) {
                        if (!push(stack, &sp, a, err, cap)) goto done;
                    } else {
                        VmBuf buf = {0};
                        size_t pos = 0;
                        while (pos < slen) {
                            if (pos + olen <= slen && memcmp(s + pos, oldp, olen) == 0) {
                                if (nlen && !vmbuf_add(&buf, (const char *)newp, nlen)) { free(buf.d); set_error(err, cap, "VM: out of memory in replace"); goto done; }
                                pos += olen;
                            } else {
                                if (!vmbuf_add(&buf, (const char *)(s + pos), 1u)) { free(buf.d); set_error(err, cap, "VM: out of memory in replace"); goto done; }
                                pos++;
                            }
                        }
                        unsigned char *own = (unsigned char *)arena_alloc(&arena, buf.len ? buf.len : 1u, err, cap);
                        if (!own) { free(buf.d); goto done; }
                        if (buf.len) memcpy(own, buf.d, buf.len);
                        free(buf.d);
                        v = value_uninit(); v.type = V_STRING; v.as.string.p = own; v.as.string.n = buf.len;
                        if (!push(stack, &sp, v, err, cap)) goto done;
                    }
                } else if (sub == 11u) { /* trim(str) -> string */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: trim expects a string"); goto done; }
                    size_t st = 0u, en = a.as.string.n;
                    while (st < en && (a.as.string.p[st] == ' ' || a.as.string.p[st] == '\t' || a.as.string.p[st] == '\r' || a.as.string.p[st] == '\n')) st++;
                    while (en > st && (a.as.string.p[en - 1u] == ' ' || a.as.string.p[en - 1u] == '\t' || a.as.string.p[en - 1u] == '\r' || a.as.string.p[en - 1u] == '\n')) en--;
                    size_t nl = en - st;
                    unsigned char *own = (unsigned char *)arena_alloc(&arena, nl ? nl : 1u, err, cap);
                    if (!own) goto done;
                    if (nl) memcpy(own, a.as.string.p + st, nl);
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = own; v.as.string.n = nl;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 12u) { /* join(list, sep) -> string */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_LIST || !a.as.list || b.type != V_STRING) { set_error(err, cap, "VM: join expects (list, string)"); goto done; }
                    VmBuf buf = {0};
                    for (size_t i = 0; i < a.as.list->length; i++) {
                        if (i && b.as.string.n && !vmbuf_add(&buf, (const char *)b.as.string.p, b.as.string.n)) {
                            free(buf.d); set_error(err, cap, "VM: out of memory in join"); goto done;
                        }
                        char tmp[128]; const unsigned char *cp = NULL; size_t cn = 0; unsigned char *owned = NULL;
                        if (!value_bytes(a.as.list->items[i], tmp, &cp, &cn, &owned, err, cap)) { free(buf.d); goto done; }
                        if (cn && !vmbuf_add(&buf, (const char *)cp, cn)) { free(owned); free(buf.d); set_error(err, cap, "VM: out of memory in join"); goto done; }
                        free(owned);
                    }
                    unsigned char *own = (unsigned char *)arena_alloc(&arena, buf.len ? buf.len : 1u, err, cap);
                    if (!own) { free(buf.d); goto done; }
                    if (buf.len) memcpy(own, buf.d, buf.len);
                    free(buf.d);
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = own; v.as.string.n = buf.len;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 37u) { /* byte_len(string) -> int */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: byte_len expects a string"); goto done; }
                    size_t bytes = a.as.string.n;
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = (int64_t)bytes;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 13u) { /* sqrt(num) -> float */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER) { set_error(err, cap, "VM: sqrt expects a number"); goto done; }
                    double x = a.is_integer ? (double)a.as.integer : a.as.real;
                    if (x < 0.0) { set_error(err, cap, "VM: sqrt of negative number"); goto done; }
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 0; v.as.real = sqrt(x);
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 14u) { /* abs(num) -> num */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER) { set_error(err, cap, "VM: abs expects a number"); goto done; }
                    v = value_uninit(); v.type = V_NUMBER;
                    if (a.is_integer) {
                        if (a.as.integer == INT64_MIN) { v.is_integer = 0; v.as.real = -(double)a.as.integer; }
                        else { v.is_integer = 1; v.as.integer = a.as.integer < 0 ? -a.as.integer : a.as.integer; }
                    } else { v.is_integer = 0; v.as.real = fabs(a.as.real); }
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 15u) { /* round(num) -> int */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER) { set_error(err, cap, "VM: round expects a number"); goto done; }
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1;
                    v.as.integer = a.is_integer ? a.as.integer : (int64_t)llround(a.as.real);
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 16u) { /* pow(base, exp) -> float */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || b.type != V_NUMBER) { set_error(err, cap, "VM: pow expects two numbers"); goto done; }
                    double x = a.is_integer ? (double)a.as.integer : a.as.real;
                    double y = b.is_integer ? (double)b.as.integer : b.as.real;
                    double res = pow(x, y);
                    if (!isfinite(res)) { set_error(err, cap, "VM: pow result is not finite"); goto done; }
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 0; v.as.real = res;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 17u) { /* exists(path) -> bool */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: exists expects a path string"); goto done; }
                    char *path = (char *)malloc(a.as.string.n + 1u);
                    if (!path) { set_error(err, cap, "VM: out of memory in exists"); goto done; }
                    if (a.as.string.n) memcpy(path, a.as.string.p, a.as.string.n);
                    path[a.as.string.n] = '\0';
                    struct stat st;
                    int ok = (stat(path, &st) == 0) ? 1 : 0;
                    free(path);
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = ok;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 18u) { /* remove_file(path) -> bool */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: remove_file expects a path string"); goto done; }
                    char *path = (char *)malloc(a.as.string.n + 1u);
                    if (!path) { set_error(err, cap, "VM: out of memory in remove_file"); goto done; }
                    if (a.as.string.n) memcpy(path, a.as.string.p, a.as.string.n);
                    path[a.as.string.n] = '\0';
                    int ok = (remove(path) == 0) ? 1 : 0;
                    free(path);
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = ok;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 19u) { /* mkdir(path) -> bool */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: mkdir expects a path string"); goto done; }
                    char *path = (char *)malloc(a.as.string.n + 1u);
                    if (!path) { set_error(err, cap, "VM: out of memory in mkdir"); goto done; }
                    if (a.as.string.n) memcpy(path, a.as.string.p, a.as.string.n);
                    path[a.as.string.n] = '\0';
#ifdef _WIN32
                    int ok = (_mkdir(path) == 0) ? 1 : 0;
#else
                    int ok = (mkdir(path, 0755) == 0) ? 1 : 0;
#endif
                    free(path);
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = ok;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 20u) { /* list_dir(path) -> list */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: list_dir expects a path string"); goto done; }
                    char *path = (char *)malloc(a.as.string.n + 1u);
                    if (!path) { set_error(err, cap, "VM: out of memory in list_dir"); goto done; }
                    if (a.as.string.n) memcpy(path, a.as.string.p, a.as.string.n);
                    path[a.as.string.n] = '\0';
                    List *ls = (List *)arena_alloc(&arena, sizeof(*ls), err, cap);
                    if (!ls) { free(path); goto done; }
                    ls->length = 0; ls->capacity = 0; ls->items = NULL;
#ifndef _WIN32
                    DIR *dir = opendir(path);
                    if (dir) {
                        struct dirent *ent;
                        while ((ent = readdir(dir)) != NULL) {
                            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
                            size_t nl = strlen(ent->d_name);
                            unsigned char *own = (unsigned char *)arena_alloc(&arena, nl ? nl : 1u, err, cap);
                            if (!own) { closedir(dir); free(path); goto done; }
                            if (nl) memcpy(own, ent->d_name, nl);
                            if (ls->length >= ls->capacity) {
                                size_t nc = ls->capacity ? ls->capacity * 2u : 8u;
                                Value *ni = (Value *)arena_alloc(&arena, nc * sizeof(Value), err, cap);
                                if (!ni) { closedir(dir); free(path); goto done; }
                                if (ls->length) memcpy(ni, ls->items, ls->length * sizeof(Value));
                                ls->items = ni; ls->capacity = nc;
                            }
                            Value item = value_uninit(); item.type = V_STRING; item.as.string.p = own; item.as.string.n = nl;
                            ls->items[ls->length++] = item;
                        }
                        closedir(dir);
                    }
#endif
                    free(path);
                    v = value_uninit(); v.type = V_LIST; v.as.list = ls;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 21u) { /* env(name) -> string or null */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: env expects a string name"); goto done; }
                    char *name = (char *)malloc(a.as.string.n + 1u);
                    if (!name) { set_error(err, cap, "VM: out of memory in env"); goto done; }
                    if (a.as.string.n) memcpy(name, a.as.string.p, a.as.string.n);
                    name[a.as.string.n] = '\0';
                    const char *ev = getenv(name);
                    free(name);
                    v = value_uninit();
                    if (!ev) {
                        v.type = V_NULL;
                    } else {
                        size_t el = strlen(ev);
                        unsigned char *own = (unsigned char *)arena_alloc(&arena, el ? el : 1u, err, cap);
                        if (!own) goto done;
                        if (el) memcpy(own, ev, el);
                        v.type = V_STRING; v.as.string.p = own; v.as.string.n = el;
                    }
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 22u) { /* exec(cmd) -> int exit code */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: exec expects a command string"); goto done; }
                    char *cmd = (char *)malloc(a.as.string.n + 1u);
                    if (!cmd) { set_error(err, cap, "VM: out of memory in exec"); goto done; }
                    if (a.as.string.n) memcpy(cmd, a.as.string.p, a.as.string.n);
                    cmd[a.as.string.n] = '\0';
                    int rc = system(cmd);
                    free(cmd);
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = (int64_t)rc;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 23u) { /* tcp_connect(host, port) -> int fd or -1 */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING || b.type != V_NUMBER || !b.is_integer) { set_error(err, cap, "VM: tcp_connect expects (host_string, port_int)"); goto done; }
                    int fd = -1;
#ifndef _WIN32
                    char *host = (char *)malloc(a.as.string.n + 1u);
                    if (!host) { set_error(err, cap, "VM: out of memory in tcp_connect"); goto done; }
                    if (a.as.string.n) memcpy(host, a.as.string.p, a.as.string.n);
                    host[a.as.string.n] = '\0';
                    char pbuf[32]; snprintf(pbuf, sizeof(pbuf), "%" PRId64, b.as.integer);
                    struct addrinfo hints, *res = NULL, *rp;
                    memset(&hints, 0, sizeof(hints));
                    hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
                    if (getaddrinfo(host, pbuf, &hints, &res) == 0) {
                        for (rp = res; rp != NULL; rp = rp->ai_next) {
                            int sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
                            if (sfd < 0) continue;
                            if (connect(sfd, rp->ai_addr, rp->ai_addrlen) == 0) { fd = sfd; break; }
                            close(sfd);
                        }
                        freeaddrinfo(res);
                    }
                    free(host);
#endif
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = (int64_t)fd;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 24u) { /* tcp_send(fd, data) -> int sent or -1 */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer || b.type != V_STRING) { set_error(err, cap, "VM: tcp_send expects (fd_int, data_string)"); goto done; }
                    int64_t sent = -1;
#ifndef _WIN32
                    ssize_t r = send((int)a.as.integer, b.as.string.p, b.as.string.n, 0);
                    sent = (int64_t)r;
#endif
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = sent;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 25u) { /* tcp_recv(fd, max_bytes) -> string */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer || b.type != V_NUMBER || !b.is_integer) { set_error(err, cap, "VM: tcp_recv expects (fd_int, max_bytes_int)"); goto done; }
                    size_t want = (b.as.integer > 0) ? (size_t)b.as.integer : 0u;
                    if (want > (1024u * 1024u)) want = (1024u * 1024u);
                    unsigned char *buf = (unsigned char *)malloc(want ? want : 1u);
                    if (!buf) { set_error(err, cap, "VM: out of memory in tcp_recv"); goto done; }
                    size_t got = 0u;
#ifndef _WIN32
                    if (want > 0u) {
                        ssize_t r = recv((int)a.as.integer, buf, want, 0);
                        if (r > 0) got = (size_t)r;
                    }
#endif
                    unsigned char *own = (unsigned char *)arena_alloc(&arena, got ? got : 1u, err, cap);
                    if (!own) { free(buf); goto done; }
                    if (got) memcpy(own, buf, got);
                    free(buf);
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = own; v.as.string.n = got;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 26u) { /* tcp_close(fd) -> bool */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer) { set_error(err, cap, "VM: tcp_close expects fd_int"); goto done; }
                    int ok = 0;
#ifndef _WIN32
                    ok = (close((int)a.as.integer) == 0) ? 1 : 0;
#endif
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = ok;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 27u) { /* tcp_listen(port) -> int fd or -1 */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer) { set_error(err, cap, "VM: tcp_listen expects port_int"); goto done; }
                    int sfd = -1;
#ifndef _WIN32
                    sfd = socket(AF_INET, SOCK_STREAM, 0);
                    if (sfd >= 0) {
                        int yes = 1;
                        setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
                        struct sockaddr_in addr;
                        memset(&addr, 0, sizeof(addr));
                        addr.sin_family = AF_INET;
                        addr.sin_addr.s_addr = htonl(INADDR_ANY);
                        addr.sin_port = htons((uint16_t)a.as.integer);
                        if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(sfd, 16) != 0) {
                            close(sfd);
                            sfd = -1;
                        }
                    }
#endif
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = (int64_t)sfd;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 28u) { /* tcp_accept(server_fd) -> int client_fd or -1 */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer) { set_error(err, cap, "VM: tcp_accept expects server_fd_int"); goto done; }
                    int cfd = -1;
#ifndef _WIN32
                    cfd = accept((int)a.as.integer, NULL, NULL);
#endif
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = (int64_t)cfd;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 29u) { /* sleep_ms(ms) -> bool */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer) { set_error(err, cap, "VM: sleep_ms expects integer ms"); goto done; }
                    int64_t ms = a.as.integer;
                    if (ms < 0) ms = 0;
                    if (ms > 3600000) ms = 3600000;
#ifdef _WIN32
                    Sleep((DWORD)ms);
#else
                    struct timespec ts;
                    ts.tv_sec = (time_t)(ms / 1000);
                    ts.tv_nsec = (long)((ms % 1000) * 1000000L);
                    nanosleep(&ts, NULL);
#endif
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = 1;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 30u) { /* time_ms() -> int */
                    int64_t tms = 0;
#ifndef _WIN32
                    struct timespec ts;
                    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
                        tms = (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
                    }
#else
                    tms = (int64_t)time(NULL) * 1000LL;
#endif
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = tms;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 31u) { /* tcp_set_timeout(fd, ms) -> bool */
                    if (!pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer || b.type != V_NUMBER || !b.is_integer) { set_error(err, cap, "VM: tcp_set_timeout expects (fd_int, ms_int)"); goto done; }
                    int ok = 0;
#ifndef _WIN32
                    int64_t ms = b.as.integer < 0 ? 0 : b.as.integer;
                    struct timeval tv;
                    tv.tv_sec = (time_t)(ms / 1000);
                    tv.tv_usec = (suseconds_t)((ms % 1000) * 1000L);
                    int r1 = setsockopt((int)a.as.integer, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                    int r2 = setsockopt((int)a.as.integer, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                    ok = (r1 == 0 && r2 == 0) ? 1 : 0;
#endif
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = ok;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 32u) { /* dl_open(path) -> int handle or -1 */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_STRING) { set_error(err, cap, "VM: dl_open expects string path"); goto done; }
                    int64_t hid = -1;
#ifndef _WIN32
                    int slot = -1;
                    for (int i = 0; i < SW_DL_CAP; i++) {
                        if (!sw_vm_dl_handles[i]) { slot = i; break; }
                    }
                    if (slot >= 0) {
                        char *pbuf = (char *)malloc(a.as.string.n + 1u);
                        if (!pbuf) { set_error(err, cap, "VM: out of memory in dl_open"); goto done; }
                        if (a.as.string.n) memcpy(pbuf, a.as.string.p, a.as.string.n);
                        pbuf[a.as.string.n] = '\0';
                        void *h = dlopen(pbuf, RTLD_LAZY);
                        free(pbuf);
                        if (h) { sw_vm_dl_handles[slot] = h; hid = (int64_t)slot; }
                    }
#endif
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = hid;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 33u) { /* dl_close(handle) -> bool */
                    if (!pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer) { set_error(err, cap, "VM: dl_close expects int handle"); goto done; }
                    int ok = 0;
#ifndef _WIN32
                    int64_t hid = a.as.integer;
                    if (hid >= 0 && hid < SW_DL_CAP && sw_vm_dl_handles[hid]) {
                        ok = (dlclose(sw_vm_dl_handles[hid]) == 0) ? 1 : 0;
                        sw_vm_dl_handles[hid] = NULL;
                    }
#endif
                    v = value_uninit(); v.type = V_BOOL; v.as.boolean = ok;
                    if (!push(stack, &sp, v, err, cap)) goto done;
                } else if (sub == 34u) { /* ffi_call_num(handle, sym, arg) -> float */
                    Value c_val;
                    if (!pop(stack, &sp, &c_val, err, cap, at) || !pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer || b.type != V_STRING || c_val.type != V_NUMBER) {
                        set_error(err, cap, "VM: ffi_call_num expects (handle_int, symbol_str, number)"); goto done;
                    }
#ifndef _WIN32
                    int64_t hid = a.as.integer;
                    if (hid < 0 || hid >= SW_DL_CAP || !sw_vm_dl_handles[hid]) {
                        set_error(err, cap, "VM: ffi_call_num invalid library handle"); goto done;
                    }
                    char *sbuf = (char *)malloc(b.as.string.n + 1u);
                    if (!sbuf) { set_error(err, cap, "VM: out of memory in ffi_call_num"); goto done; }
                    if (b.as.string.n) memcpy(sbuf, b.as.string.p, b.as.string.n);
                    sbuf[b.as.string.n] = '\0';
                    void *sym = dlsym(sw_vm_dl_handles[hid], sbuf);
                    free(sbuf);
                    if (!sym) { set_error(err, cap, "VM: ffi_call_num symbol not found"); goto done; }
                    double (*fn)(double) = NULL;
                    memcpy(&fn, &sym, sizeof(fn));
                    double res = fn(as_double(c_val));
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 0; v.as.real = res;
                    if (!push(stack, &sp, v, err, cap)) goto done;
#else
                    set_error(err, cap, "VM: FFI not supported on Windows"); goto done;
#endif
                } else if (sub == 35u) { /* ffi_call_int(handle, sym, arg) -> int */
                    Value c_val;
                    if (!pop(stack, &sp, &c_val, err, cap, at) || !pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer || b.type != V_STRING ||
                        (c_val.type != V_NUMBER && c_val.type != V_STRING && c_val.type != V_NULL)) {
                        set_error(err, cap, "VM: ffi_call_int expects (handle_int, symbol_str, int|str|null)"); goto done;
                    }
#ifndef _WIN32
                    int64_t hid = a.as.integer;
                    if (hid < 0 || hid >= SW_DL_CAP || !sw_vm_dl_handles[hid]) {
                        set_error(err, cap, "VM: ffi_call_int invalid library handle"); goto done;
                    }
                    char *sbuf = (char *)malloc(b.as.string.n + 1u);
                    if (!sbuf) { set_error(err, cap, "VM: out of memory in ffi_call_int"); goto done; }
                    if (b.as.string.n) memcpy(sbuf, b.as.string.p, b.as.string.n);
                    sbuf[b.as.string.n] = '\0';
                    void *sym = dlsym(sw_vm_dl_handles[hid], sbuf);
                    free(sbuf);
                    if (!sym) { set_error(err, cap, "VM: ffi_call_int symbol not found"); goto done; }
                    int64_t res = 0;
                    if (c_val.type == V_NUMBER) {
                        int64_t (*fn)(int64_t) = NULL;
                        memcpy(&fn, &sym, sizeof(fn));
                        int64_t iv = c_val.is_integer ? c_val.as.integer : (int64_t)c_val.as.real;
                        res = fn(iv);
                    } else if (c_val.type == V_STRING) {
                        int64_t (*fn)(const char *) = NULL;
                        memcpy(&fn, &sym, sizeof(fn));
                        char *abuf = (char *)malloc(c_val.as.string.n + 1u);
                        if (!abuf) { set_error(err, cap, "VM: out of memory in ffi_call_int"); goto done; }
                        if (c_val.as.string.n) memcpy(abuf, c_val.as.string.p, c_val.as.string.n);
                        abuf[c_val.as.string.n] = '\0';
                        res = fn(abuf);
                        free(abuf);
                    } else {
                        int64_t (*fn)(void) = NULL;
                        memcpy(&fn, &sym, sizeof(fn));
                        res = fn();
                    }
                    v = value_uninit(); v.type = V_NUMBER; v.is_integer = 1; v.as.integer = res;
                    if (!push(stack, &sp, v, err, cap)) goto done;
#else
                    set_error(err, cap, "VM: FFI not supported on Windows"); goto done;
#endif
                } else if (sub == 36u) { /* ffi_call_str(handle, sym, arg) -> string */
                    Value c_val;
                    if (!pop(stack, &sp, &c_val, err, cap, at) || !pop(stack, &sp, &b, err, cap, at) || !pop(stack, &sp, &a, err, cap, at)) goto done;
                    if (a.type != V_NUMBER || !a.is_integer || b.type != V_STRING ||
                        (c_val.type != V_STRING && c_val.type != V_NULL)) {
                        set_error(err, cap, "VM: ffi_call_str expects (handle_int, symbol_str, str|null)"); goto done;
                    }
#ifndef _WIN32
                    int64_t hid = a.as.integer;
                    if (hid < 0 || hid >= SW_DL_CAP || !sw_vm_dl_handles[hid]) {
                        set_error(err, cap, "VM: ffi_call_str invalid library handle"); goto done;
                    }
                    char *sbuf = (char *)malloc(b.as.string.n + 1u);
                    if (!sbuf) { set_error(err, cap, "VM: out of memory in ffi_call_str"); goto done; }
                    if (b.as.string.n) memcpy(sbuf, b.as.string.p, b.as.string.n);
                    sbuf[b.as.string.n] = '\0';
                    void *sym = dlsym(sw_vm_dl_handles[hid], sbuf);
                    free(sbuf);
                    if (!sym) { set_error(err, cap, "VM: ffi_call_str symbol not found"); goto done; }
                    const char *rstr = NULL;
                    if (c_val.type == V_STRING) {
                        const char *(*fn)(const char *) = NULL;
                        memcpy(&fn, &sym, sizeof(fn));
                        char *abuf = (char *)malloc(c_val.as.string.n + 1u);
                        if (!abuf) { set_error(err, cap, "VM: out of memory in ffi_call_str"); goto done; }
                        if (c_val.as.string.n) memcpy(abuf, c_val.as.string.p, c_val.as.string.n);
                        abuf[c_val.as.string.n] = '\0';
                        rstr = fn(abuf);
                        free(abuf);
                    } else {
                        const char *(*fn)(void) = NULL;
                        memcpy(&fn, &sym, sizeof(fn));
                        rstr = fn();
                    }
                    size_t rlen = rstr ? strlen(rstr) : 0u;
                    unsigned char *own = (unsigned char *)arena_alloc(&arena, rlen ? rlen : 1u, err, cap);
                    if (!own) goto done;
                    if (rlen) memcpy(own, rstr, rlen);
                    v = value_uninit(); v.type = V_STRING; v.as.string.p = own; v.as.string.n = rlen;
                    if (!push(stack, &sp, v, err, cap)) goto done;
#else
                    set_error(err, cap, "VM: FFI not supported on Windows"); goto done;
#endif
                } else {
                    set_error(err, cap, "VM: unknown SYS sub-opcode %u", sub);
                    goto done;
                }
                break;
            }
            case OP_INPUT: {
                size_t lcap = 128u, llen = 0u;
                unsigned char *tmp = (unsigned char *)malloc(lcap);
                if (!tmp) { set_error(err, cap, "VM: out of memory in INPUT"); goto done; }
                int ch;
                while ((ch = fgetc(stdin)) != EOF && ch != '\n') {
                    if (llen + 1u >= lcap) {
                        if (lcap >= VM_FILE_LIMIT) { free(tmp); set_error(err, cap, "VM: INPUT line too long"); goto done; }
                        size_t nx = lcap * 2u;
                        unsigned char *g = (unsigned char *)realloc(tmp, nx);
                        if (!g) { free(tmp); set_error(err, cap, "VM: out of memory in INPUT"); goto done; }
                        tmp = g; lcap = nx;
                    }
                    tmp[llen++] = (unsigned char)ch;
                }
                if (llen > 0u && tmp[llen - 1u] == '\r') llen--;
                unsigned char *owned = (unsigned char *)arena_alloc(&arena, llen ? llen : 1u, err, cap);
                if (!owned) { free(tmp); goto done; }
                if (llen) memcpy(owned, tmp, llen);
                free(tmp);
                v = value_uninit();
                v.type = V_STRING;
                v.as.string.p = owned;
                v.as.string.n = llen;
                if (!push(stack, &sp, v, err, cap)) goto done;
                break;
            }
            default: set_error(err, cap, "VM: unhandled opcode 0x%02x", op); goto done;
        }
    }
    set_error(err, cap, "VM: execution reached end of code without HALT");
done:
    if (!ok && err && err[0] && try_sp > 0u && steps <= eff_limit) {
        TryHandler h = try_stack[--try_sp];
        while (depth > h.depth) {
            frame_bytes -= (size_t)(im->functions[frames[depth - 1].function_id].locals ? im->functions[frames[depth - 1].function_id].locals : 1) * sizeof(Value);
            free(frames[depth - 1].locals);
            depth--;
        }
        sp = h.sp;
        pc = h.target_pc;
        locals = frames[depth - 1].locals;
        size_t el = strlen(err);
        unsigned char *ebuf = (unsigned char *)arena_alloc(&arena, el ? el : 1u, err, cap);
        if (ebuf) {
            if (el) memcpy(ebuf, err, el);
            Value ev = value_uninit(); ev.type = V_STRING; ev.as.string.p = ebuf; ev.as.string.n = el;
            err[0] = '\0';
            if (push(stack, &sp, ev, err, cap)) goto vm_dispatch;
        }
    }
    if (!ok && err && err[0] && im->debug) {
        uint32_t src_line = sw_lookup_line(im, last_at);
        if (src_line > 0u) {
            size_t el = strlen(err);
            if (el + 24u < cap) snprintf(err + el, cap - el, " (line %u)", (unsigned)src_line);
        }
    }
    arena_free(&arena); Value *main_locals=frames[0].locals; for(size_t i=1;i<depth;++i)free(frames[i].locals); free(frames); free(stack); free(main_locals); return ok;
}

int shaawi_vm_run_with_limit(const unsigned char *data, size_t size, unsigned long long step_limit, FILE *out, char *error, size_t error_cap) {
    if (error && error_cap) error[0] = '\0';
    if (!out) out = stdout;
    Image im;
    if (!load_image(data, size, &im, error, error_cap)) return 1;
    if (!verify_code(&im, error, error_cap)) { free_image(&im); return 1; }
    int ok = execute(&im, (uint64_t)step_limit, out, error, error_cap);
    free_image(&im);
    return ok ? 0 : 1;
}

int shaawi_vm_run(const unsigned char *data, size_t size, FILE *out, char *error, size_t error_cap) {
    return shaawi_vm_run_with_limit(data, size, VM_STEP_LIMIT, out, error, error_cap);
}
