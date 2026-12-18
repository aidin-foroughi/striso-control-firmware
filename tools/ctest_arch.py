#!/usr/bin/env python3
"""Runs a build directory's tests (the list ctest has) with every built program under a launcher:
the x86_64 slice of a universal macOS build under Rosetta, for example

    tools/ctest_arch.py build/host-virtual-universal arch -x86_64

Each test runs as ctest would run it (its command, working directory, environment) and passes or
fails as ctest decides (PASS_REGULAR_EXPRESSION, FAIL_REGULAR_EXPRESSION, WILL_FAIL; SKIP_RETURN_CODE
and SKIP_REGULAR_EXPRESSION skip it), with the launcher in front when the command is a program of
the build directory (other commands, e.g. python3, run as they are), in ctest's order: after the
tests it DEPENDS on and its FIXTURES_REQUIRED's setups (taken in as ctest does under -R; a failed
setup fails the tests needing it), before their cleanups. Prints each failure with its output;
exits 1 if any test failed.
Options before the build directory: -j N (default: the CPU count), -R <regex> (tests to run).
"""
import concurrent.futures
import json
import os
import re
import subprocess
import sys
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
    every = {t["name"]: t for t in listing["tests"]}
    props_of = {n: {p["name"]: p["value"] for p in t.get("properties", [])} for n, t in every.items()}
    for n, props in props_of.items():
        unsupported = {"RUN_SERIAL", "RESOURCE_LOCK", "RESOURCE_GROUPS"} & set(props)
        if unsupported:
            sys.exit(f"ctest_arch.py: {n} has {', '.join(sorted(unsupported))}, which this does not follow")
    names = [n for n in every if not props_of[n].get("DISABLED") and (not regex or regex.search(n))]
    # the setups and cleanups of the fixtures the chosen tests require come with them, as in ctest
    required = {f for n in names for f in props_of[n].get("FIXTURES_REQUIRED", [])}
    names += [n for n in every if n not in names and not props_of[n].get("DISABLED") and required
              & set(props_of[n].get("FIXTURES_SETUP", []) + props_of[n].get("FIXTURES_CLEANUP", []))]
    if not names:
        sys.exit("ctest_arch.py: no tests")
    tests, after = {}, {}
    for n in names:
        props, cmd = props_of[n], every[n].get("command")
        if not cmd:
            sys.exit(f"ctest_arch.py: {n} has no command (not built?)")
        if os.path.abspath(cmd[0]).startswith(build + os.sep):
            cmd = launcher + cmd
        env = dict(os.environ)
        for kv in props.get("ENVIRONMENT", []):
            k, _, v = kv.partition("=")
            env[k] = v
        tests[n] = (n, cmd, props.get("WORKING_DIRECTORY", build), env, props)

    def fixtures(n, kind):
        return set(props_of[n].get("FIXTURES_" + kind, []))

    for n in names:
        # what a test waits for: the tests it depends on, its fixtures' setups; a cleanup also waits
        # for every other test of its fixture
        after[n] = {d for d in props_of[n].get("DEPENDS", []) if d in tests}
        if fixtures(n, "REQUIRED"):
            after[n] |= {m for m in names if m != n and fixtures(n, "REQUIRED") & fixtures(m, "SETUP")}
        if fixtures(n, "CLEANUP"):
            after[n] |= {m for m in names if m != n and fixtures(n, "CLEANUP")
                         & (fixtures(m, "REQUIRED") | fixtures(m, "SETUP"))}

    def matches(props, key, out):
        # CMake's regular expressions: '.' matches a newline too, '^' and '$' the ends of the output
        return any(re.search(rx, out, re.DOTALL) for rx in props.get(key, []))

    def run(test):
        # ctest's verdict (cmCTestRunTest::EndTest): skipped on SKIP_RETURN_CODE or a
        # SKIP_REGULAR_EXPRESSION match; with PASS_REGULAR_EXPRESSION a match passes whatever the exit
        # code, without one exit code 0 does; a FAIL_REGULAR_EXPRESSION match fails; WILL_FAIL inverts
        name, cmd, cwd, env, props = test
        try:
            r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, errors="replace",
                               timeout=1500)
        except subprocess.TimeoutExpired as e:
            return name, False, f"timed out\n{e.stdout or ''}{e.stderr or ''}"
        out = r.stdout + r.stderr
        if r.returncode == props.get("SKIP_RETURN_CODE") or matches(props, "SKIP_REGULAR_EXPRESSION", out):
            return name, True, out
        if props.get("PASS_REGULAR_EXPRESSION"):
            ok = matches(props, "PASS_REGULAR_EXPRESSION", out)
        else:
            ok = r.returncode == 0
        ok = ok and not matches(props, "FAIL_REGULAR_EXPRESSION", out)
        return name, ok != bool(props.get("WILL_FAIL")), out

    start, failed, done, pending, running = time.monotonic(), [], set(), list(names), {}
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        while pending or running:
            while ready := [n for n in pending if after[n] <= done]:
                n = ready[0]
                pending.remove(n)
                broken = sorted(m for m in after[n] if m in failed and fixtures(n, "REQUIRED")
                                & fixtures(m, "SETUP"))
                if broken:  # ctest does not run it (and counts it failed)
                    done.add(n)
                    failed.append(n)
                    print(f"FAILED {n}\nnot run: its fixture's setup {', '.join(broken)} failed", flush=True)
                else:
                    running[pool.submit(run, tests[n])] = n
            if not running:
                if pending:
                    sys.exit(f"ctest_arch.py: a cycle in the tests' order: {', '.join(pending)}")
                break
            finished, _ = concurrent.futures.wait(running, return_when=concurrent.futures.FIRST_COMPLETED)
            for fut in finished:
                del running[fut]
                name, ok, out = fut.result()
                done.add(name)
                if not ok:
                    failed.append(name)
                    print(f"FAILED {name}\n{out}", flush=True)
                elif len(done) % 50 == 0:
                    print(f"{len(done)}/{len(tests)}", flush=True)
    print(f"{len(tests) - len(failed)}/{len(tests)} tests passed under {' '.join(launcher)} "
          f"({time.monotonic() - start:.0f} s)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
