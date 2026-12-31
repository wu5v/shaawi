#ifndef SHAAWI_VM_H
#define SHAAWI_VM_H

#include <stddef.h>
#include <stdio.h>

/* Run one validated SWBC 1.0 program from memory. Returns 0 on success. */
int shaawi_vm_run(const unsigned char *data, size_t size, FILE *out,
                  char *error, size_t error_cap);
int shaawi_vm_run_with_limit(const unsigned char *data, size_t size, unsigned long long step_limit,
                             FILE *out, char *error, size_t error_cap);

#endif
