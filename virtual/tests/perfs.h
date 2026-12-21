// The harness' scripted performances as functions: block b's controls, nv voices x 6 (note, pres,
// vpres, but_x, but_y, starts) and the 8 globals. vc holds the previous block's (starts goes on
// from it: +1 where a voice's pressure rises from 0, awva's performances.cmake rule)
#pragma once
void perf_default(int b, int nv, float* vc, float* g);
void perf_stale(int b, int nv, float* vc, float* g);
