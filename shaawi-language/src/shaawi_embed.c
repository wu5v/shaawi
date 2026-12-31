#define _POSIX_C_SOURCE 200809L
#include "shaawi_embed.h"
#include "ir_backend.h"
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *buf, size_t cap, int line, int col, const char *msg) {
    if (!buf || cap == 0u) return;
    if (line > 0) (void)snprintf(buf, cap, "%d:%d: %s", line, col > 0 ? col : 1, msg);
    else (void)snprintf(buf, cap, "%s", msg);
}

int shaawi_eval_memory(const char *source,
                       unsigned long long step_limit,
                       char *out_buf, size_t out_cap,
                       char *err_buf, size_t err_cap) {
    if (out_buf && out_cap) out_buf[0] = '\0';
    if (err_buf && err_cap) err_buf[0] = '\0';
    if (!source) { set_err(err_buf, err_cap, 0, 0, "Empty source"); return 1; }

    SwAstProgram prog = {0};
    SwIrModule mod = {0};
    SwAstError err = {0};
    if (!sw_ast_parse(source, &prog, &err)) {
        set_err(err_buf, err_cap, err.line, err.column, err.message);
        return 1;
    }
    if (!sw_ir_lower(&prog, &mod, &err)) {
        set_err(err_buf, err_cap, err.line, err.column, err.message);
        sw_ast_program_free(&prog);
        return 1;
    }
    unsigned char *swb = NULL;
    size_t swb_len = 0;
    if (!sw_ir_emit_swb_mem(&mod, &swb, &swb_len, &err)) {
        set_err(err_buf, err_cap, err.line, err.column, err.message);
        sw_ir_module_free(&mod);
        sw_ast_program_free(&prog);
        return 1;
    }
    sw_ir_module_free(&mod);
    sw_ast_program_free(&prog);

    FILE *out = NULL;
    if (out_buf && out_cap > 1u) {
        out = fmemopen(out_buf, out_cap - 1u, "w");
    }
    char vm_err[512] = {0};
    int rc = shaawi_vm_run_with_limit(swb, swb_len, step_limit, out ? out : stdout, vm_err, sizeof(vm_err));
    if (out) {
        long written = ftell(out);
        fclose(out);
        if (written >= 0 && (size_t)written < out_cap) out_buf[written] = '\0';
        else out_buf[out_cap - 1u] = '\0';
    }
    free(swb);
    if (rc != 0) set_err(err_buf, err_cap, 0, 0, vm_err[0] ? vm_err : "VM execution failed");
    return rc;
}

int shaawi_eval_js(const char *source,
                   unsigned int step_limit,
                   char *out_buf, unsigned int out_cap,
                   char *err_buf, unsigned int err_cap) {
    return shaawi_eval_memory(source,
                              (unsigned long long)step_limit,
                              out_buf, (size_t)out_cap,
                              err_buf, (size_t)err_cap);
}
