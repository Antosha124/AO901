#!/usr/bin/env python3
"""Automated E2E test for AO901 minivm.exe booting RV32IMA Linux + BusyBox."""

import argparse
import os
import queue
import re
import subprocess
import sys
import threading
import time


ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


def strip_ansi(text: str) -> str:
    return ANSI_RE.sub("", text)


def reader_thread(stream, out_queue: queue.Queue) -> None:
    try:
        while True:
            chunk = stream.read(1)
            if not chunk:
                break
            out_queue.put(chunk)
    except Exception:
        pass


def read_until(
    out_queue: queue.Queue,
    patterns: list[str],
    timeout_s: float,
    full_log: list[str],
) -> tuple[str, str]:
    buf = []
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            b = out_queue.get(timeout=0.05)
            ch = b.decode("utf-8", errors="replace")
            buf.append(ch)
            full_log.append(ch)
            # Drain any immediately buffered bytes
            while True:
                try:
                    b2 = out_queue.get_nowait()
                    ch2 = b2.decode("utf-8", errors="replace")
                    buf.append(ch2)
                    full_log.append(ch2)
                except queue.Empty:
                    break
            joined = strip_ansi("".join(buf))
            for pat in patterns:
                if pat in joined:
                    return pat, joined
        except queue.Empty:
            continue
    return "", strip_ansi("".join(buf))


def main() -> int:
    parser = argparse.ArgumentParser(description="E2E test for AO901 minivm.exe")
    parser.add_argument("--vm", default="minivm.exe", help="Path to minivm.exe")
    parser.add_argument("--kernel", default="guest/Image", help="Path to kernel Image")
    parser.add_argument("--dtb", default="guest/rv32.dtb", help="Path to DTB")
    parser.add_argument("--mem", type=int, default=64, help="Memory in MiB")
    parser.add_argument("--timeout", type=float, default=60.0, help="Boot timeout in seconds")
    args = parser.parse_args()

    for path in (args.vm, args.kernel, args.dtb):
        if not os.path.isfile(path):
            print(f"[e2e] Missing required file: {path}", file=sys.stderr)
            return 1

    cmd = [args.vm, "--kernel", args.kernel, "--dtb", args.dtb, "--mem", str(args.mem)]
    print(f"[e2e] Launching: {' '.join(cmd)}")
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        bufsize=0,
    )

    q: queue.Queue = queue.Queue()
    t = threading.Thread(target=reader_thread, args=(proc.stdout, q), daemon=True)
    t.start()

    full_log: list[str] = []

    try:
        # Wait for login prompt, console activation prompt, or shell prompt
        matched, text = read_until(
            q,
            [
                "buildroot login:",
                "login:",
                "Please press Enter to activate this console.",
                "/ # ",
                "~ # ",
                "# ",
            ],
            args.timeout,
            full_log,
        )
        if not matched:
            print("[e2e] TIMEOUT waiting for Linux boot / console prompt!", file=sys.stderr)
            print(text[-2000:], file=sys.stderr)
            proc.kill()
            return 1

        if matched in ("buildroot login:", "login:"):
            proc.stdin.write(b"root\n")
            proc.stdin.flush()
            matched2, text2 = read_until(q, ["Password:", "# ", "~ # ", "/ # "], 15.0, full_log)
            if matched2 == "Password:":
                proc.stdin.write(b"\n")
                proc.stdin.flush()
                matched2, text2 = read_until(q, ["# ", "~ # ", "/ # "], 15.0, full_log)
            if not matched2:
                print("[e2e] TIMEOUT waiting for shell prompt after login!", file=sys.stderr)
                print(text2[-2000:], file=sys.stderr)
                proc.kill()
                return 1
        elif matched == "Please press Enter to activate this console.":
            proc.stdin.write(b"\n")
            proc.stdin.flush()
            matched, text2 = read_until(q, ["/ # ", "~ # ", "# "], 15.0, full_log)
            if not matched:
                print("[e2e] TIMEOUT waiting for shell prompt after Enter!", file=sys.stderr)
                print(text2[-2000:], file=sys.stderr)
                proc.kill()
                return 1

        def run_cmd(command: str, expected_substrings: list[str]) -> str:
            ts = int(time.monotonic() * 1000)
            part_a = f"__AO901_DONE_{ts}_"
            part_b = "END__"
            marker = part_a + part_b
            payload = f"{command}; echo {part_a}''{part_b}\n".encode("ascii")
            proc.stdin.write(payload)
            proc.stdin.flush()
            m, out = read_until(q, [marker], 15.0, full_log)
            if not m:
                raise TimeoutError(f"Command '{command}' timed out. Partial output:\n{out}")
            # Wait briefly for trailing shell prompt
            read_until(q, ["~ # ", "/ # ", "# "], 2.0, full_log)
            for exp in expected_substrings:
                if exp not in out:
                    raise AssertionError(
                        f"Command '{command}' missing expected '{exp}' in output:\n{out}"
                    )
            return out

        out_uname = run_cmd("uname -a", ["Linux", "riscv32"])
        out_ls = run_cmd("ls /", ["bin", "etc"])
        out_echo = run_cmd("echo HELLO_FROM_VM", ["HELLO_FROM_VM"])

        # Clean exit via Ctrl-A x
        proc.stdin.write(b"\x01x")
        proc.stdin.flush()
        rc = proc.wait(timeout=10)
        if rc != 0:
            print(f"[e2e] Expected exit code 0 after Ctrl-A x, got {rc}", file=sys.stderr)
            return 1

        clean_log = strip_ansi("".join(full_log)).replace("\r", "")
        print("\n=== [e2e] Boot & Shell Log ===")
        print(clean_log)
        print("=== [e2e] Checks ===")
        uname_line = next((l.strip() for l in out_uname.replace("\r", "").splitlines() if "Linux" in l), "")
        print(f"uname -a : OK ({uname_line})")
        print("ls /     : OK (bin, etc present)")
        print("echo     : OK (HELLO_FROM_VM)")
        print(f"Ctrl-A x : OK (exit code {rc})")
        return 0
    except Exception as exc:
        print(f"[e2e] FAILED: {exc}", file=sys.stderr)
        proc.kill()
        print("--- Partial Guest Log ---", file=sys.stderr)
        print(strip_ansi("".join(full_log))[-3000:], file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
