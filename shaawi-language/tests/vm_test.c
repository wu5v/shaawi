#include "vm.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BUF_CAP 4096
#define CHECK(x, msg) do { if (!(x)) { fprintf(stderr, "FAIL: %s\n", msg); failures++; } } while (0)

static int failures;
static int case_count;
static unsigned char constants[256];
static size_t constants_n;
static uint16_t test_minor;

static void put16(unsigned char *p, uint16_t x) { p[0] = (unsigned char)x; p[1] = (unsigned char)(x >> 8); }
static void put32(unsigned char *p, uint32_t x) { p[0] = (unsigned char)x; p[1] = (unsigned char)(x >> 8); p[2] = (unsigned char)(x >> 16); p[3] = (unsigned char)(x >> 24); }
static void put64(unsigned char *p, uint64_t x) { put32(p, (uint32_t)x); put32(p + 4, (uint32_t)(x >> 32)); }

static void add_string(const char *s) {
    size_t n = strlen(s);
    constants[constants_n++] = 0x03;
    put32(constants + constants_n, (uint32_t)n); constants_n += 4;
    memcpy(constants + constants_n, s, n); constants_n += n;
}
static void add_int(int64_t x) {
    constants[constants_n++] = 0x01;
    put64(constants + constants_n, (uint64_t)x); constants_n += 8;
}
static void add_float(double x) {
    uint64_t bits; memcpy(&bits, &x, sizeof(bits));
    constants[constants_n++] = 0x02; put64(constants + constants_n, bits); constants_n += 8;
}
static void add_bool(int x) { constants[constants_n++] = 0x04; constants[constants_n++] = (unsigned char)x; }
static void init_constants(void) {
    constants_n = 0;
    add_string("main");      /* 0 */
    add_int(6);               /* 1 */
    add_int(7);               /* 2 */
    add_string("مرحبا ");   /* 3 */
    add_string("شاوي");     /* 4 */
    add_bool(0);              /* 5 */
    add_bool(1);              /* 6 */
    add_int(0);               /* 7 */
    add_int(INT64_MAX);       /* 8 */
    add_int(1);               /* 9 */
    add_float(2.5);           /* 10 */
    add_int(INT64_MIN);       /* 11 */
}

static size_t build_file(unsigned char *out, const unsigned char *code, size_t code_n,
                         uint16_t locals, const unsigned char *const_data, size_t const_n,
                         uint16_t major, const unsigned char *override_fn) {
    size_t n = 28 + const_n + 18 + code_n;
    memcpy(out, "SWBC", 4); put16(out + 4, major); put16(out + 6, test_minor); put32(out + 8, 0);
    put32(out + 12, (uint32_t)const_n); put32(out + 16, 1); put32(out + 20, (uint32_t)code_n); put32(out + 24, 0);
    memcpy(out + 28, const_data, const_n);
    unsigned char *fn = out + 28 + const_n;
    if (override_fn) memcpy(fn, override_fn, 18);
    else { put32(fn, 0); put16(fn + 4, 0); put16(fn + 6, locals); put32(fn + 8, 0); put32(fn + 12, (uint32_t)code_n); put16(fn + 16, 0); }
    memcpy(fn + 18, code, code_n);
    return n;
}

static void emit_u32(unsigned char *code, size_t *n, unsigned op, uint32_t x) { code[(*n)++] = (unsigned char)op; put32(code + *n, x); *n += 4; }
static void emit_u16(unsigned char *code, size_t *n, unsigned op, uint16_t x) { code[(*n)++] = (unsigned char)op; put16(code + *n, x); *n += 2; }

static void run_test(const char *name, const unsigned char *code, size_t code_n, uint16_t locals,
                     const unsigned char *const_data, size_t const_n,
                     int expected_status, const char *expected_output, const char *expected_error) {
    case_count++;
    unsigned char file[BUF_CAP]; char error[512] = {0};
    size_t file_n = build_file(file, code, code_n, locals, const_data, const_n, 1, NULL);
    FILE *out = tmpfile();
    if (!out) { fprintf(stderr, "FAIL: cannot create temporary output\n"); failures++; return; }
    int status = shaawi_vm_run(file, file_n, out, error, sizeof(error));
    fflush(out); rewind(out);
    char actual[1024]; size_t got = fread(actual, 1, sizeof(actual) - 1, out); actual[got] = 0; fclose(out);
    if (status != expected_status) { fprintf(stderr, "FAIL: %s status %d, expected %d (%s)\n", name, status, expected_status, error); failures++; }
    if (expected_output && strcmp(actual, expected_output) != 0) { fprintf(stderr, "FAIL: %s output [%s], expected [%s]\n", name, actual, expected_output); failures++; }
    if (expected_error && !strstr(error, expected_error)) { fprintf(stderr, "FAIL: %s error [%s], expected substring [%s]\n", name, error, expected_error); failures++; }
}

static void test_multifunction(void) {
    case_count++; init_constants(); add_string("double");
    unsigned char code[64]; size_t n=0;
    emit_u32(code,&n,0x01,1); code[n++]=0x50; put16(code+n,1); n+=2; code[n++]=1; code[n++]=0x60; code[n++]=0xff;
    size_t main_len=n; code[n++]=0x02; put16(code+n,0); n+=2; code[n++]=0x02; put16(code+n,0); n+=2; code[n++]=0x10; code[n++]=0x51;
    unsigned char file[BUF_CAP]; size_t file_n=28+constants_n+36+n;
    memcpy(file,"SWBC",4);put16(file+4,1);put16(file+6,0);put32(file+8,0);put32(file+12,(uint32_t)constants_n);put32(file+16,2);put32(file+20,(uint32_t)n);put32(file+24,0);
    memcpy(file+28,constants,constants_n); unsigned char *f=file+28+constants_n;
    put32(f,0);put16(f+4,0);put16(f+6,0);put32(f+8,0);put32(f+12,(uint32_t)main_len);put16(f+16,0);
    f+=18;put32(f,constants_n?12:0);put16(f+4,1);put16(f+6,1);put32(f+8,(uint32_t)main_len);put32(f+12,(uint32_t)(n-main_len));put16(f+16,0);memcpy(f+18,code,n);
    char error[512]={0};FILE*out=tmpfile();int status=shaawi_vm_run(file,file_n,out,error,sizeof(error));rewind(out);char output[32]={0};size_t output_n=fread(output,1,sizeof(output)-1,out); (void)output_n;fclose(out);
    if(status||strcmp(output,"12\n")||error[0]){fprintf(stderr,"FAIL: multi-function CALL/RETURN status=%d output=[%s] error=[%s]\n",status,output,error);failures++;}
}

static void test_bad_file(const char *name, const unsigned char *file, size_t file_n, const char *expected_error) {
    case_count++;
    char error[512] = {0}; FILE *out = tmpfile();
    if (!out) { fprintf(stderr, "FAIL: cannot create temporary output\n"); failures++; return; }
    int status = shaawi_vm_run(file, file_n, out, error, sizeof(error)); fclose(out);
    if (status == 0 || !strstr(error, expected_error)) { fprintf(stderr, "FAIL: %s status=%d error=[%s]\n", name, status, error); failures++; }
}
static size_t emit_test_jump(unsigned char *code,size_t *n,unsigned op) {
    size_t operand=*n+1;code[(*n)++]=(unsigned char)op;put32(code+*n,0);*n+=4;return operand;
}
static void patch_test_jump(unsigned char *code,size_t operand,size_t target) {
    int32_t rel=(int32_t)((int64_t)target-(int64_t)(operand+4));put32(code+operand,(uint32_t)rel);
}
static void test_iterators(void) {
    unsigned char code[256];size_t n;size_t exit_jump,back;
    init_constants();test_minor=1;
    n=0;emit_u32(code,&n,0x01,1);emit_u32(code,&n,0x01,2);emit_u16(code,&n,0x40,2);code[n++]=0x46;
    emit_u16(code,&n,0x03,0);size_t loop=n;emit_u16(code,&n,0x02,0);code[n++]=0x47;
    emit_u16(code,&n,0x03,1);exit_jump=emit_test_jump(code,&n,0x31);emit_u16(code,&n,0x02,1);code[n++]=0x60;
    back=emit_test_jump(code,&n,0x30);patch_test_jump(code,back,loop);size_t end=n;patch_test_jump(code,exit_jump,end);code[n++]=0xff;
    run_test("ITER_INIT/ITER_NEXT list snapshot values",code,n,2,constants,constants_n,0,"6\n7\n",NULL);

    n=0;emit_u16(code,&n,0x40,0);code[n++]=0x46;emit_u16(code,&n,0x03,0);loop=n;
    emit_u16(code,&n,0x02,0);code[n++]=0x47;emit_u16(code,&n,0x03,1);exit_jump=emit_test_jump(code,&n,0x31);
    emit_u16(code,&n,0x02,1);code[n++]=0x60;back=emit_test_jump(code,&n,0x30);patch_test_jump(code,back,loop);
    end=n;patch_test_jump(code,exit_jump,end);code[n++]=0xff;
    run_test("empty list iterator",code,n,2,constants,constants_n,0,"",NULL);

    init_constants();add_string("first");add_string("second");n=0;
    emit_u32(code,&n,0x01,12);emit_u32(code,&n,0x01,1);emit_u32(code,&n,0x01,13);emit_u32(code,&n,0x01,2);
    emit_u16(code,&n,0x43,2);code[n++]=0x46;emit_u16(code,&n,0x03,0);loop=n;
    emit_u16(code,&n,0x02,0);code[n++]=0x47;emit_u16(code,&n,0x03,1);exit_jump=emit_test_jump(code,&n,0x31);
    emit_u16(code,&n,0x02,1);code[n++]=0x60;back=emit_test_jump(code,&n,0x30);patch_test_jump(code,back,loop);
    end=n;patch_test_jump(code,exit_jump,end);code[n++]=0xff;
    run_test("dictionary iterator returns keys in insertion order",code,n,2,constants,constants_n,0,"first\nsecond\n",NULL);

    init_constants();n=0;emit_u32(code,&n,0x01,1);code[n++]=0x46;code[n++]=0xff;
    run_test("ITER_INIT rejects scalar",code,n,0,constants,constants_n,1,"","expects a list or dictionary");
    n=0;emit_u32(code,&n,0x01,1);code[n++]=0x47;code[n++]=0xff;
    run_test("ITER_NEXT rejects non-iterator",code,n,0,constants,constants_n,1,"","expects an iterator");
    test_minor=0;
    n=0;emit_u32(code,&n,0x01,1);code[n++]=0x46;code[n++]=0xff;
    run_test("iterator opcodes require SWBC 1.1",code,n,0,constants,constants_n,1,"","requires version 1.1");
}
static void test_function_fallthrough(void) {
    case_count++; init_constants(); add_string("other");
    unsigned char code[] = {0x01,1,0,0,0,0xff}; /* main pushes a constant, then the next function begins with HALT */
    size_t main_length=5, file_n=28+constants_n+36+sizeof(code);
    unsigned char file[BUF_CAP];
    memcpy(file,"SWBC",4); put16(file+4,1); put16(file+6,0); put32(file+8,0);
    put32(file+12,(uint32_t)constants_n); put32(file+16,2); put32(file+20,(uint32_t)sizeof(code)); put32(file+24,0);
    memcpy(file+28,constants,constants_n); unsigned char *fn=file+28+constants_n;
    put32(fn,0); put16(fn+4,0); put16(fn+6,0); put32(fn+8,0); put32(fn+12,(uint32_t)main_length); put16(fn+16,0);
    fn+=18; put32(fn,12); put16(fn+4,0); put16(fn+6,0); put32(fn+8,(uint32_t)main_length); put32(fn+12,1); put16(fn+16,0);
    memcpy(fn+18,code,sizeof(code)); test_bad_file("function fallthrough",file,file_n,"reached the end");
}

int main(int argc, char **argv) {
    init_constants();
    unsigned char code[512]; size_t n;

    n = 0; emit_u32(code, &n, 0x01, 1); emit_u32(code, &n, 0x01, 2); code[n++] = 0x12; code[n++] = 0x60; code[n++] = 0xff;
    run_test("integer multiplication", code, n, 0, constants, constants_n, 0, "42\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 1); code[n++] = 0x05; code[n++] = 0x12; code[n++] = 0x60; code[n++] = 0xff;
    run_test("DUP and multiplication", code, n, 0, constants, constants_n, 0, "36\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 2); emit_u32(code, &n, 0x01, 1); code[n++] = 0x11; code[n++] = 0x60; code[n++] = 0xff;
    run_test("integer subtraction", code, n, 0, constants, constants_n, 0, "1\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 2); emit_u32(code, &n, 0x01, 1); code[n++] = 0x13; code[n++] = 0x60; code[n++] = 0xff;
    run_test("integer division promotes to float", code, n, 0, constants, constants_n, 0, "1.16666666666667\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 2); emit_u32(code, &n, 0x01, 1); code[n++] = 0x14; code[n++] = 0x60; code[n++] = 0xff;
    run_test("integer modulo", code, n, 0, constants, constants_n, 0, "1\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 1); code[n++] = 0x15; code[n++] = 0x60; code[n++] = 0xff;
    run_test("numeric negation", code, n, 0, constants, constants_n, 0, "-6\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 11); code[n++] = 0x15; code[n++] = 0x60; code[n++] = 0xff;
    run_test("negate INT64_MIN", code, n, 0, constants, constants_n, 0, "9.22337203685478e+18\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 10); emit_u32(code, &n, 0x01, 1); code[n++] = 0x10; code[n++] = 0x60; code[n++] = 0xff;
    run_test("float constant and mixed addition", code, n, 0, constants, constants_n, 0, "8.5\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 8); emit_u32(code, &n, 0x01, 9); code[n++] = 0x10; code[n++] = 0xff;
    run_test("integer overflow", code, n, 0, constants, constants_n, 1, "", "integer overflow");

    n = 0; emit_u32(code, &n, 0x01, 1); emit_u16(code, &n, 0x03, 0); emit_u16(code, &n, 0x02, 0); emit_u32(code, &n, 0x01, 2); code[n++] = 0x10; code[n++] = 0x60; code[n++] = 0xff;
    run_test("local store/load and addition", code, n, 1, constants, constants_n, 0, "13\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 3); emit_u32(code, &n, 0x01, 4); code[n++] = 0x10; code[n++] = 0x60; code[n++] = 0xff;
    run_test("UTF-8 string concatenation", code, n, 0, constants, constants_n, 0, "مرحبا شاوي\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 3); emit_u32(code, &n, 0x01, 1); code[n++] = 0x10; code[n++] = 0x60; code[n++] = 0xff;
    run_test("string and number concatenation", code, n, 0, constants, constants_n, 0, "مرحبا 6\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 5); emit_u32(code, &n, 0x31, 6); emit_u32(code, &n, 0x01, 1); code[n++] = 0x60; code[n++] = 0xff;
    run_test("conditional jump false path", code, n, 0, constants, constants_n, 0, "", NULL);

    n = 0; emit_u32(code, &n, 0x01, 6); code[n++] = 0x16; code[n++] = 0x60; code[n++] = 0xff;
    run_test("boolean NOT", code, n, 0, constants, constants_n, 0, "false\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 6); emit_u32(code, &n, 0x01, 6); code[n++] = 0x28; code[n++] = 0x60; code[n++] = 0xff;
    run_test("boolean AND", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 5); emit_u32(code, &n, 0x01, 6); code[n++] = 0x29; code[n++] = 0x60; code[n++] = 0xff;
    run_test("boolean OR", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 1); code[n++] = 0x05; code[n++] = 0x20; code[n++] = 0x60; code[n++] = 0xff;
    run_test("equality opcode", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 1); emit_u32(code, &n, 0x01, 2); code[n++] = 0x21; code[n++] = 0x60; code[n++] = 0xff;
    run_test("inequality opcode", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 1); emit_u32(code, &n, 0x01, 2); code[n++] = 0x22; code[n++] = 0x60; code[n++] = 0xff;
    run_test("less-than opcode", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 1); code[n++] = 0x05; code[n++] = 0x23; code[n++] = 0x60; code[n++] = 0xff;
    run_test("less-or-equal opcode", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 2); emit_u32(code, &n, 0x01, 1); code[n++] = 0x24; code[n++] = 0x60; code[n++] = 0xff;
    run_test("greater-than opcode", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; emit_u32(code, &n, 0x01, 2); code[n++] = 0x05; code[n++] = 0x25; code[n++] = 0x60; code[n++] = 0xff;
    run_test("greater-or-equal opcode", code, n, 0, constants, constants_n, 0, "true\n", NULL);

    n = 0; code[n++] = 0x30; put32(code + n, 6); n += 4; emit_u32(code, &n, 0x01, 1); code[n++] = 0x60; code[n++] = 0xff;
    run_test("unconditional jump", code, n, 0, constants, constants_n, 0, "", NULL);

    n = 0; emit_u32(code, &n, 0x01, 1); emit_u32(code, &n, 0x01, 7); code[n++] = 0x13; code[n++] = 0x60; code[n++] = 0xff;
    run_test("division by zero", code, n, 0, constants, constants_n, 1, "", "division by zero");

    n = 0; code[n++] = 0x04; code[n++] = 0xff;
    run_test("stack underflow", code, n, 0, constants, constants_n, 1, "", "stack underflow");

    n = 0; emit_u32(code, &n, 0x01, 999); code[n++] = 0xff;
    run_test("constant id out of range", code, n, 0, constants, constants_n, 1, "", "constant id out of range");

    n = 0; code[n++] = 0x30; put32(code + n, 1000); n += 4; code[n++] = 0xff;
    run_test("invalid jump target", code, n, 0, constants, constants_n, 1, "", "invalid jump target");

    n = 0; code[n++] = 0x03; put16(code + n, 0); n += 2; code[n++] = 0xff;
    run_test("local slot out of range", code, n, 0, constants, constants_n, 1, "", "local slot out of range");

    n = 0; code[n++] = 0xfe; code[n++] = 0xff;
    run_test("unknown opcode", code, n, 0, constants, constants_n, 1, "", "unknown opcode");

    n=0; emit_u32(code,&n,0x01,1); emit_u32(code,&n,0x01,2); emit_u16(code,&n,0x40,2);
    emit_u16(code,&n,0x03,0); emit_u16(code,&n,0x02,0); emit_u32(code,&n,0x01,9); code[n++]=0x41; code[n++]=0x60; code[n++]=0xff;
    run_test("MAKE_LIST and GET_INDEX",code,n,1,constants,constants_n,0,"7\n",NULL);
    n=0; emit_u32(code,&n,0x01,1); emit_u32(code,&n,0x01,2); emit_u16(code,&n,0x40,2); emit_u16(code,&n,0x03,0);
    emit_u16(code,&n,0x02,0); emit_u32(code,&n,0x01,9); emit_u32(code,&n,0x01,1); code[n++]=0x42; code[n++]=0x60;
    emit_u16(code,&n,0x02,0); code[n++]=0x60; code[n++]=0xff;
    run_test("SET_INDEX mutates list",code,n,1,constants,constants_n,0,"6\n[6, 6]\n",NULL);
    n=0; emit_u32(code,&n,0x01,1); emit_u16(code,&n,0x40,1); emit_u32(code,&n,0x01,9); code[n++]=0x41; code[n++]=0xff;
    run_test("GET_INDEX reports one-based out of range",code,n,0,constants,constants_n,1,"","Shaawi index 2");
    n=0; emit_u32(code,&n,0x01,10); emit_u16(code,&n,0x40,1); emit_u32(code,&n,0x01,10); code[n++]=0x41; code[n++]=0xff;
    run_test("GET_INDEX rejects non-integer index",code,n,0,constants,constants_n,1,"","out of bounds");
    init_constants(); add_string("name"); add_string("age"); add_string("missing");
    n=0; emit_u32(code,&n,0x01,12); emit_u32(code,&n,0x01,1); emit_u16(code,&n,0x43,1);
    emit_u16(code,&n,0x03,0); emit_u16(code,&n,0x02,0); emit_u32(code,&n,0x01,12); code[n++]=0x44; code[n++]=0x60;
    emit_u16(code,&n,0x02,0); emit_u32(code,&n,0x01,13); emit_u32(code,&n,0x01,2); code[n++]=0x45; code[n++]=0x04;
    emit_u16(code,&n,0x02,0); code[n++]=0x60; emit_u16(code,&n,0x02,0); emit_u32(code,&n,0x01,14); code[n++]=0x44; code[n++]=0x60; code[n++]=0xff;
    run_test("MAKE_DICT GET_ITEM SET_ITEM and missing key",code,n,1,constants,constants_n,0,"6\n{name: 6, age: 7}\nnull\n",NULL);
    n=0; emit_u16(code,&n,0x43,0); code[n++]=0x60; code[n++]=0xff;
    run_test("empty dictionary",code,n,0,constants,constants_n,0,"{}\n",NULL);
    init_constants(); add_string("list-key-value"); add_string("[6, 7]");
    n=0; emit_u32(code,&n,0x01,1); emit_u32(code,&n,0x01,2); emit_u16(code,&n,0x40,2);
    emit_u32(code,&n,0x01,12); emit_u16(code,&n,0x43,1); emit_u16(code,&n,0x03,0);
    emit_u16(code,&n,0x02,0); emit_u32(code,&n,0x01,13); code[n++]=0x44; code[n++]=0x60; code[n++]=0xff;
    run_test("collection dictionary key uses printed representation",code,n,1,constants,constants_n,0,"list-key-value\n",NULL);
    n=0; emit_u32(code,&n,0x01,1); emit_u32(code,&n,0x01,1); code[n++]=0x44; code[n++]=0xff;
    run_test("GET_ITEM rejects non-collection",code,n,0,constants,constants_n,1,"","expects a list or dictionary");
    n = 0; code[n++] = 0x50; put16(code + n, 0); n += 2; code[n++] = 0; code[n++] = 0xff;
    run_test("recursive CALL depth cap", code, n, 0, constants, constants_n, 1, "", "call depth limit");
    n = 0; code[n++] = 0x51; code[n++] = 0xff;
    run_test("RETURN from main rejected", code, n, 0, constants, constants_n, 1, "", "not allowed from main");
    n = 0; code[n++] = 0x61; code[n++] = 0x60; code[n++] = 0xff;
    run_test("INPUT reads line or empty on EOF", code, n, 0, constants, constants_n, 0, "\n", NULL);

    test_multifunction();
    test_function_fallthrough();
    test_iterators();

    unsigned char bad[BUF_CAP]; size_t bad_n;
    n = 0; code[n++] = 0xff; bad_n = build_file(bad, code, n, 0, constants, constants_n, 2, NULL);
    test_bad_file("unsupported version", bad, bad_n, "unsupported version");
    bad_n = build_file(bad, code, n, 0, constants, constants_n, 1, NULL); bad[0] = 'X';
    test_bad_file("invalid magic", bad, bad_n, "invalid magic");
    bad_n = build_file(bad, code, n, 0, constants, constants_n, 1, NULL); bad_n--;
    test_bad_file("truncated file", bad, bad_n, "code section exceeds file");
    bad_n = build_file(bad, code, n, 0, constants, constants_n, 1, NULL); put32(bad + 24, 1); bad[bad_n++] = 0;
    test_bad_file("unsupported debug payload", bad, bad_n, "debug sections are not supported");
    { const unsigned char invalid_utf8[] = {0x03, 0x01, 0x00, 0x00, 0x00, 0xff};
      bad_n = build_file(bad, code, n, 0, invalid_utf8, sizeof(invalid_utf8), 1, NULL);
      test_bad_file("invalid UTF-8 constant", bad, bad_n, "invalid UTF-8"); }

    if (failures) { fprintf(stderr, "%d VM test(s) failed\n", failures); return 1; }
    if (argc == 3 && strcmp(argv[1], "--write-demo") == 0) {
        n = 0; emit_u32(code, &n, 0x01, 1); emit_u32(code, &n, 0x01, 2); code[n++] = 0x12; code[n++] = 0x60; code[n++] = 0xff;
        unsigned char file[BUF_CAP]; size_t file_n = build_file(file, code, n, 0, constants, constants_n, 1, NULL);
        FILE *f = fopen(argv[2], "wb");
        if (!f) { fprintf(stderr, "FAIL: cannot open demo SWB output\n"); return 1; }
        size_t wrote = fwrite(file, 1, file_n, f); int close_status = fclose(f);
        if (wrote != file_n || close_status != 0) { fprintf(stderr, "FAIL: cannot write demo SWB\n"); return 1; }
    }
    if (argc > 1 && strcmp(argv[1], "--write-demo") != 0) { fprintf(stderr, "Usage: %s [--write-demo path]\n", argv[0]); return 2; }
    printf("VM tests passed (%d cases)\n", case_count);
    return 0;
}
