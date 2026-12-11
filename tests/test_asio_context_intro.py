#!/usr/bin/env python3
"""Check the single-threaded Boost.Asio io_context exercise (89.3.2.5)."""

import argparse
import difflib
from pathlib import Path
import subprocess
import sys

# Expected stdout, including the relative order of handlers and method results.
EXPECTED = [
    "poll: 0",
    "Handler 1",
    "run_one: 1",
    "stopped 1: false",
    "Handler 2",
    "run 1: 1",
    "stopped 2: true",
    "owns_work 1: true",
    "poll_one: 0",
    "stopped 3: false",
    "Handler 3",
    "run 2: 1",
    "owns_work 2: false",
    "stopped 4: true",
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    default_binary = Path(__file__).resolve().parent.parent / "build/linux/boost_asio_intro"
    parser.add_argument("executable", nargs="?", type=Path, default=default_binary)
    parser.add_argument("--timeout", type=float, default=5.0, help="Timeout in seconds")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")

    try:
        # The timeout prevents an unreleased work guard from hanging the test.
        result = subprocess.run(
            [str(args.executable.resolve())],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=args.timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        print(f"FAIL: program did not exit within {args.timeout:g} seconds", file=sys.stderr)
        partial = exc.stdout or b""
        if isinstance(partial, bytes):
            partial = partial.decode("utf-8", errors="replace")
        if partial:
            print("Partial stdout:", file=sys.stderr)
            print(partial, file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"FAIL: cannot execute program: {exc}", file=sys.stderr)
        return 1

    if result.returncode != 0:
        print(f"FAIL: exit code {result.returncode}", file=sys.stderr)
        print(result.stdout, file=sys.stderr)
        print(result.stderr, file=sys.stderr)
        return 1
    if result.stderr.strip():
        print(f"FAIL: unexpected stderr:\n{result.stderr}", file=sys.stderr)
        return 1

    # Ignore blank lines and surrounding whitespace, not content or ordering.
    actual = [line.strip() for line in result.stdout.splitlines() if line.strip()]
    if actual != EXPECTED:
        print("FAIL: stdout differs from the expected sequence", file=sys.stderr)
        print("\n".join(difflib.unified_diff(
            EXPECTED, actual, fromfile="expected", tofile="actual", lineterm=""
        )), file=sys.stderr)
        return 1

    print(result.stdout, end="" if result.stdout.endswith("\n") else "\n")
    print("PASS: io_context lifecycle, handler order, work guard and clean exit")
    return 0


if __name__ == "__main__":
    sys.exit(main())
