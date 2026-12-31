#ifndef SHAAWI_EMBED_H
#define SHAAWI_EMBED_H

#include <stddef.h>

/*
 * Single-engine in-memory API for WebAssembly (Emscripten) and host apps.
 * Compiles UTF-8 Shaawi source -> AST -> IR -> SWBC 1.1 -> VM directly in RAM.
 * Returns 0 on success, non-zero on compile or runtime error (message in err_buf).
 */
int shaawi_eval_memory(const char *source,
                       unsigned long long step_limit,
                       char *out_buf, size_t out_cap,
                       char *err_buf, size_t err_cap);

/*
 * 32-bit-argument wrapper for clean JavaScript/WASM interop (avoids i64/BigInt).
 */
int shaawi_eval_js(const char *source,
                   unsigned int step_limit,
                   char *out_buf, unsigned int out_cap,
                   char *err_buf, unsigned int err_cap);

#endif
