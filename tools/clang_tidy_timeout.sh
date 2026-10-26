#!/bin/sh
# clang-tidy with a time limit per file, for tools/tidy.sh (run-clang-tidy -clang-tidy-binary): a check
# that doesn't terminate fails the tidy gate in minutes, naming the file, instead of hanging it.
# TIDY_FILE_TIMEOUT: the limit in seconds (default 300; a file takes seconds normally).
limit="${TIDY_FILE_TIMEOUT:-300}"
timeout "$limit" clang-tidy-15 "$@"
rc=$?
if [ "$rc" -eq 124 ]; then
	for a in "$@"; do f="$a"; done # (run-clang-tidy passes the file last)
	echo "tidy: clang-tidy did not finish $f within $limit s" >&2
fi
exit "$rc"
