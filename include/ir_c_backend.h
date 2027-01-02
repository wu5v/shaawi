#ifndef SHAAWI_IR_C_BACKEND_H
#define SHAAWI_IR_C_BACKEND_H

#include "ir.h"

/* اختياري: يحول سطر المصدر المدمج إلى "ملف:سطر" */
extern void (*sw_c_location)(int line, char *buf, size_t cap);

int sw_ir_emit_c(const SwIrModule *mod, const char *output_path, SwAstError *error);

#endif
