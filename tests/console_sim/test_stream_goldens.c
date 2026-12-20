/* host_parser.h against stream_goldens.txt, the stream's one truth (striso-proto's StreamParser
 * reads the same: tools/striso/tests/stream_goldens.rs). Usage: test_stream_goldens <goldens> */
#include <stdio.h>
#include <stdlib.h>

#include "host_parser.h"

static int failures, cases;

static void check(const char* name, int ok, const char* what) {
	if (!ok) {
		printf("FAIL %s: %s\n", name, what);
		failures++;
	}
}

int main(int argc, char** argv) {
	if (argc != 2) {
		fprintf(stderr, "usage: test_stream_goldens <stream_goldens.txt>\n");
		return 2;
	}
	FILE* f = fopen(argv[1], "rb");
	if (!f) {
		fprintf(stderr, "no %s\n", argv[1]);
		return 2;
	}
	static host_parser_t p;
	static char name[160], want_line[256][160];
	static int want_msg[64][9], want_n[64];
	int lines = 0, msgs = 0, truncated = -1, in_case = 0;
	char buf[1024];
	while (fgets(buf, sizeof buf, f)) {
		size_t n = strlen(buf);
		while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
		if (!n || buf[0] == '#') continue;
		if (strncmp(buf, "case ", 5) == 0) {
			memset(&p, 0, sizeof p);
			snprintf(name, sizeof name, "%s", buf + 5);
			lines = msgs = 0;
			truncated = -1;
			in_case = 1;
		} else if (strncmp(buf, "in ", 3) == 0) {
			/* each '|' a push of its own */
			uint8_t bytes[512];
			size_t k = 0;
			for (char* t = strtok(buf + 3, " "); t; t = strtok(NULL, " ")) {
				if (strcmp(t, "|") == 0) {
					hp_push(&p, bytes, k);
					k = 0;
				} else if (k < sizeof bytes) {
					bytes[k++] = (uint8_t)strtoul(t, NULL, 16);
				}
			}
			hp_push(&p, bytes, k);
		} else if (strncmp(buf, "line", 4) == 0 && (buf[4] == 0 || buf[4] == ' ')) {
			if (lines < 256) snprintf(want_line[lines], sizeof want_line[0], "%s", buf[4] ? buf + 5 : "");
			lines++;
		} else if (strncmp(buf, "msg ", 4) == 0) {
			int k = 0;
			for (char* t = strtok(buf + 4, " "); t && k < 9; t = strtok(NULL, " ")) want_msg[msgs][k++] = atoi(t);
			want_n[msgs] = k;
			if (msgs < 63) msgs++;
		} else if (strncmp(buf, "truncated ", 10) == 0) {
			truncated = atoi(buf + 10);
		} else if (strcmp(buf, "end") == 0 && in_case) {
			cases++;
			in_case = 0;
			check(name, p.lines == lines, "the number of lines");
			for (int i = 0; i < lines && i < p.lines && i < 256; i++) check(name, strcmp(p.line[i], want_line[i]) == 0, want_line[i]);
			check(name, p.messages == msgs, "the number of messages");
			for (int i = 0; i < msgs && i < p.messages; i++) {
				int ok = want_n[i] == 2 + p.msg_count[i] && p.msg_src[i] == want_msg[i][0] && p.msg_id[i] == want_msg[i][1];
				for (int c = 0; ok && c < p.msg_count[i]; c++) ok = p.msg_v[i][c] == want_msg[i][2 + c];
				check(name, ok, "a message");
			}
			check(name, p.truncated == truncated, "the messages cut");
		} else {
			check(name, 0, buf);
		}
	}
	fclose(f);
	printf("stream goldens: %d cases, %d failures\n", cases, failures);
	return failures || cases == 0 ? 1 : 0;
}
