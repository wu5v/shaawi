#ifndef SHAAWI_IR_C_BACKEND_H
#define SHAAWI_IR_C_BACKEND_H

#include "ir.h"

int sw_ir_emit_c(const SwIrModule *mod, const char *output_path, SwAstError *error);

#endif
