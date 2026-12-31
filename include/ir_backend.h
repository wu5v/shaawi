#ifndef SHAAWI_IR_BACKEND_H
#define SHAAWI_IR_BACKEND_H

#include "ir.h"
#include <stddef.h>

int sw_ir_emit_swb(const SwIrModule *mod, const char *output_path, SwAstError *error);
int sw_ir_emit_swb_mem(const SwIrModule *mod, unsigned char **out_bytes, size_t *out_len, SwAstError *error);

#endif
