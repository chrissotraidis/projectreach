/*
 * port/halo2/h2_no_vertex_jit.c: Apple no-JIT replacement for upstream
 * port/graphics/graphics_program_code.c.
 *
 * Always selects Halo 2's portable vertex-program interpreter
 * (port/graphics/graphics_program_rows.c) so zero W->X pages or mprotect(PROT_EXEC)
 * calls are compiled into HaloPad's Mac Catalyst or iOS binaries (H9).
 */
#include <stddef.h>
#include <string.h>

int port_row_code_mode(void) { return 0; }
int port_program_code_choose(int mode) { (void)mode; return 0; }
void port_program_code_counts(unsigned long counts[6]) { memset(counts, 0, 6 * sizeof(unsigned long)); }
unsigned long port_program_code_again_count(void) { return 0; }
void port_row_code_compared(int different) { (void)different; }
int port_row_code_find(void) { return 0; }
int port_row_code_run(void *rows, int groups) { (void)rows; (void)groups; return 0; }
