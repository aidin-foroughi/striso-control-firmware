#!/usr/bin/env python3
"""Runs a build directory's tests (the list ctest has) with every built program under a launcher:
the x86_64 slice of a universal macOS build under Rosetta, for example

    tools/ctest_arch.py build/host-virtual-universal arch -x86_64

Each test runs as ctest would run it (its command, working directory, environment) and passes or
fails as ctest decides (PASS_REGULAR_EXPRESSION, FAIL_REGULAR_EXPRESSION, WILL_FAIL; SKIP_RETURN_CODE
and SKIP_REGULAR_EXPRESSION skip it), with the launcher in front when the command is a program of
the build directory (other commands, e.g. python3, run as they are), in ctest's order: after the
tests it DEPENDS on and its FIXTURES_REQUIRED's setups (taken in as ctest does under -R; a failed
setup fails the tests needing it), before their cleanups; a RUN_SERIAL test alone (nothing else
runs while it does). Prints each failure with its output; exits 1 if any test failed.
Options before the build directory: -j N (default: the CPU count), -R <regex> (tests to run).
"""
import concurrent.futures
from contextlib import nullcontext
import json
import os
import re
import subprocess
import sys
import tempfile
import time


def main(argv):
    jobs, regex = os.cpu_count() or 4, None
    while argv and argv[0].startswith("-"):
        opt = argv.pop(0)
        if opt == "-j":
            jobs = int(argv.pop(0))
        elif opt == "-R":
            regex = re.compile(argv.pop(0))
        else:
            sys.exit(f"ctest_arch.py: unknown option {opt}")
    if len(argv) < 2:
        sys.exit(__doc__)
    build, launcher = os.path.abspath(argv[0]), argv[1:]
    listing = json.loads(subprocess.run(["ctest", "--test-dir", build, "--show-only=json-v1"],
                                        check=True, capture_output=True, text=True).stdout)
    # by position: tests of different directories may share a name
    every = listing["tests"]
    name = [t["name"] for t in every]
    props_of = [{p["name"]: p["value"] for p in t.get("properties", [])} for t in every]
    for i, props in enumerate(props_of):
        unsupported = {"RESOURCE_LOCK", "RESOURCE_GROUPS"} & set(props)
        if unsupported:
            sys.exit(f"ctest_arch.py: {name[i]} has {', '.join(sorted(unsupported))}, which this does not follow")

    def fixtures(i, kind):
        return set(props_of[i].get("FIXTURES_" + kind, []))

    def serial(i):
        return bool(props_of[i].get("RUN_SERIAL"))

    enabled = [i for i in range(len(every)) if not props_of[i].get("DISABLED")]
    chosen = [i for i in enabled if not regex or regex.search(name[i])]
    # the setups and cleanups of the fixtures the chosen tests require come with them, as in ctest
    required = set().union(*(fixtures(i, "REQUIRED") for i in chosen))
    chosen += [i for i in enabled if i not in chosen and required & (fixtures(i, "SETUP") | fixtures(i, "CLEANUP"))]
    if not chosen:
        sys.exit("ctest_arch.py: no tests")
    tests, after = {}, {}
    for i in chosen:
        props, cmd = props_of[i], every[i].get("command")
        if not cmd:
            sys.exit(f"ctest_arch.py: {name[i]} has no command (not built?)")
        if os.path.abspath(cmd[0]).startswith(build + os.sep):
            cmd = launcher + cmd
        env = dict(os.environ)
        for kv in props.get("ENVIRONMENT", []):
            k, _, v = kv.partition("=")
            env[k] = v
        tests[i] = (i, cmd, props.get("WORKING_DIRECTORY", build), env, props)
    for i in chosen:
        # what a test waits for: the tests it depends on, its fixtures' setups; a cleanup also waits
        # for every other test of its fixture
        deps = set(props_of[i].get("DEPENDS", []))
        after[i] = {j for j in chosen if j != i and name[j] in deps}
        if fixtures(i, "REQUIRED"):
            after[i] |= {j for j in chosen if j != i and fixtures(i, "REQUIRED") & fixtures(j, "SETUP")}
        if fixtures(i, "CLEANUP"):
            after[i] |= {j for j in chosen if j != i and fixtures(i, "CLEANUP")
                         & (fixtures(j, "REQUIRED") | fixtures(j, "SETUP"))}

    def matches(props, key, out):
        # CMake's regular expressions: '.' matches a newline too, '^' and '$' the ends of the output
        return any(re.search(rx, out, re.DOTALL) for rx in props.get(key, []))

    def run(test):
        # ctest's verdict (cmCTestRunTest::EndTest): skipped on SKIP_RETURN_CODE or a
        # SKIP_REGULAR_EXPRESSION match; with PASS_REGULAR_EXPRESSION a match passes whatever the exit
        # code, without one exit code 0 does; a FAIL_REGULAR_EXPRESSION match fails; WILL_FAIL inverts
        i, cmd, cwd, env, props = test
        try:
            # Virtual opens executable copies of the firmware and modules, and scans
            # its temp directory for stale copies. Keep parallel Rosetta processes
            # out of one another's directories, including their test store files.
            virtual = name[i].startswith("virtual.")
            with (tempfile.TemporaryDirectory(prefix="sv-", dir=env.get("TMPDIR")) if virtual else nullcontext()) as tmp:
                if tmp is not None:
                    env["TMPDIR"] = os.path.abspath(tmp)
                r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True,
                                   errors="replace", timeout=1500)
        except subprocess.TimeoutExpired as e:
            return i, False, f"timed out\n{e.stdout or ''}{e.stderr or ''}"
        out = r.stdout + r.stderr
        if r.returncode == props.get("SKIP_RETURN_CODE") or matches(props, "SKIP_REGULAR_EXPRESSION", out):
            return i, True, out
        if props.get("PASS_REGULAR_EXPRESSION"):
            ok = matches(props, "PASS_REGULAR_EXPRESSION", out)
        else:
            ok = r.returncode == 0
        ok = ok and not matches(props, "FAIL_REGULAR_EXPRESSION", out)
        return i, ok != bool(props.get("WILL_FAIL")), out

    start, failed, done, pending, running = time.monotonic(), set(), set(), list(chosen), {}
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        while pending or running:
            # the next test that may start: none while a RUN_SERIAL one runs; a RUN_SERIAL one only
            # when nothing runs (the others ready go first)
            while not any(serial(j) for j in running.values()):
                ready = [i for i in pending if after[i] <= done]
                plain = [i for i in ready if not serial(i)]
                if plain:
                    i = plain[0]
                elif ready and not running:
                    i = ready[0]
                else:
                    break
                pending.remove(i)
                broken = sorted(name[j] for j in after[i] & failed if fixtures(i, "REQUIRED") & fixtures(j, "SETUP"))
                if broken:  # ctest does not run it (and counts it failed)
                    done.add(i)
                    failed.add(i)
                    print(f"FAILED {name[i]}\nnot run: its fixture's setup {', '.join(broken)} failed", flush=True)
                else:
                    running[pool.submit(run, tests[i])] = i
            if not running:
                if pending:
                    sys.exit(f"ctest_arch.py: a cycle in the tests' order: {', '.join(name[i] for i in pending)}")
                break
            finished, _ = concurrent.futures.wait(running, return_when=concurrent.futures.FIRST_COMPLETED)
            for fut in finished:
                del running[fut]
                i, ok, out = fut.result()
                done.add(i)
                if not ok:
                    failed.add(i)
                    print(f"FAILED {name[i]}\n{out}", flush=True)
                elif len(done) % 50 == 0:
                    print(f"{len(done)}/{len(tests)}", flush=True)
    print(f"{len(tests) - len(failed)}/{len(tests)} tests passed under {' '.join(launcher)} "
          f"({time.monotonic() - start:.0f} s)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
