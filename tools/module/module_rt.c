/* The error hooks of newlib's math functions (pow, exp, log, exp2, log2 and their float versions:
 * the Arm optimized routines' math_err.c and math_errf.c), linked into every engine module in
 * their place. They return exactly what newlib's return; they only don't set errno. errno lives in
 * newlib's reentrancy structure, which is writable static data, and with it come stdio's FILE
 * table and malloc, none of which a module may have (module.ld: no .data, no .bss; a module
 * imports nothing). The hooks run only on an overflow, an underflow, a division by zero or an
 * invalid argument, never on the values engines compute their tables from.
 *
 * sqrt and sqrtf too: GCC computes them with the FPU's vsqrt and calls the library only to set
 * errno for a negative argument; newlib's wrappers (w_sqrt.c, wf_sqrt.c) return the FPU's square
 * root, the default NaN there, and set errno. Here the same value, without errno. Any other math
 * function that reaches errno (newlib's other w_*.c wrappers: fmod, log10, hypot, ...) still fails
 * the module's link. Compiled without LTO: the library's objects, which are not LTO objects, refer
 * to these names. */
#include <math.h>
#include <stdint.h>

/* (a value the compiler can't fold, so the operation and its exception happen at run time, as in
 * newlib's opt_barrier_double) */
static double barrier(double x) {
	volatile double y = x;
	return y;
}
static float barrierf(float x) {
	volatile float y = x;
	return y;
}

double __math_xflow(uint32_t sign, double y) { return barrier(sign ? -y : y) * y; }
double __math_uflow(uint32_t sign) { return __math_xflow(sign, 0x1p-767); }
double __math_may_uflow(uint32_t sign) { return __math_xflow(sign, 0x1.8p-538); }
double __math_oflow(uint32_t sign) { return __math_xflow(sign, 0x1p769); }
double __math_divzero(uint32_t sign) { return barrier(sign ? -1.0 : 1.0) / 0.0; }
double __math_invalid(double x) { return (x - x) / (x - x); }
double __math_check_uflow(double y) { return y; }
double __math_check_oflow(double y) { return y; }

float __math_xflowf(uint32_t sign, float y) { return barrierf(sign ? -y : y) * y; }
float __math_uflowf(uint32_t sign) { return __math_xflowf(sign, 0x1p-95f); }
float __math_may_uflowf(uint32_t sign) { return __math_xflowf(sign, 0x1.4p-75f); }
float __math_oflowf(uint32_t sign) { return __math_xflowf(sign, 0x1p97f); }
float __math_divzerof(uint32_t sign) { return barrierf(sign ? -1.0f : 1.0f) / 0.0f; }
float __math_invalidf(float x) { return (x - x) / (x - x); }

double sqrt(double x) { return __builtin_sqrt(x); }
float sqrtf(float x) { return __builtin_sqrtf(x); }
