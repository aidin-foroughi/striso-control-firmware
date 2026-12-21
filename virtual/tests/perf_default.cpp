// tools/harness/performance.h (the default scripted performance) for the virtual board's renders
#include "performance.h"
#include "perfs.h"

void perf_default(int b, int nv, float* vc, float* g) {
	Ctl v[NVOICES_MAX];
	block_controls(b, v, nv, g);
	for (int i = 0; i < nv; i++) {
		float* c = vc + 6 * i;
		if (v[i].pres > 0.0f && !(c[1] > 0.0f)) c[5] += 1.0f; // a press: a new note
		c[0] = v[i].note;
		c[1] = v[i].pres;
		c[2] = v[i].pres_rate;
		c[3] = v[i].bend;
		c[4] = v[i].timbre;
	}
}
