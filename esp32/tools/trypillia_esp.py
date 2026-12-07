#!/usr/bin/env python3
"""Serial upload and control CLI tool for Trypillia ESP32 base firmware."""

import argparse
import base64
import os
import select
import sys
import termios
import time
import tty


CHUNK_RAW_BYTES = 1536  # 2048 base64 characters per UART line


def open_serial(port: str, baud: int, timeout: float):
    try:
        import serial  # type: ignore
    except ImportError as exc:
        raise SystemExit("Error: pyserial is required (install with: pip install pyserial)") from exc
    ser = serial.Serial(port=port, baudrate=baud, timeout=timeout)
    ser.reset_input_buffer()
    return ser


def send_line(ser, line: str) -> None:
    ser.write((line + "\n").encode("utf-8"))
    ser.flush()


def read_line(ser) -> str:
    raw = ser.readline()
    if not raw:
        raise TimeoutError("Timed out waiting for response from ESP32")
    return raw.decode("utf-8", errors="replace").rstrip("\r\n")


def expect_ok_or_err(ser, cmd: str, stream: bool = False) -> str:
    send_line(ser, cmd)
    while True:
        line = read_line(ser)
        if line == "OK" or line.startswith("OK "):
            return line
        if line == "PONG":
            return line
        if line.startswith("ERR "):
            raise RuntimeError(line)
        if stream:
            print(line)


def cmd_ping(ser, _args) -> int:
    res = expect_ok_or_err(ser, "PING")
    print(res)
    return 0


def cmd_info(ser, _args) -> int:
    res = expect_ok_or_err(ser, "INFO")
    print(res[3:] if res.startswith("OK ") else res)
    return 0


def cmd_ls(ser, _args) -> int:
    send_line(ser, "LS")
    while True:
        line = read_line(ser)
        if line == "OK":
            break
        if line.startswith("ERR "):
            raise RuntimeError(line)
        print(line)
    return 0


def cmd_cat(ser, args) -> int:
    send_line(ser, f"CAT {args.remote}")
    header = read_line(ser)
    if header.startswith("ERR "):
        raise RuntimeError(header)
    if not header.startswith("OK "):
        raise RuntimeError(f"Unexpected response: {header}")
    size = int(header[3:].strip())
    data = ser.read(size)
    if len(data) != size:
        raise TimeoutError(f"Expected {size} bytes, got {len(data)}")
    # Consume trailing newline emitted by firmware after CAT payload.
    _ = ser.read(1)
    if args.output:
        with open(args.output, "wb") as fp:
            fp.write(data)
    else:
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()
    return 0


def cmd_rm(ser, args) -> int:
    res = expect_ok_or_err(ser, f"RM {args.remote}")
    print(res)
    return 0


def cmd_upload(ser, args) -> int:
    if not os.path.isfile(args.local):
        raise SystemExit(f"Error: local file not found: {args.local}")
    remote = args.remote or os.path.basename(args.local)
    with open(args.local, "rb") as fp:
        data = fp.read()

    if len(data) == 0:
        expect_ok_or_err(ser, f"PUTB64 {remote} ")
    else:
        offset = 0
        chunk_idx = 0
        while offset < len(data):
            chunk = data[offset : offset + CHUNK_RAW_BYTES]
            b64 = base64.b64encode(chunk).decode("ascii")
            verb = "PUTB64" if chunk_idx == 0 else "PUTB64A"
            expect_ok_or_err(ser, f"{verb} {remote} {b64}")
            offset += len(chunk)
            chunk_idx += 1

    print(f"Uploaded {len(data)} bytes to /fs/{remote}")
    if args.run:
        res = expect_ok_or_err(ser, f"RUN {remote}", stream=True)
        print(res)
    return 0


def cmd_run(ser, args) -> int:
    res = expect_ok_or_err(ser, f"RUN {args.remote}", stream=True)
    print(res)
    return 0


def cmd_eval(ser, args) -> int:
    res = expect_ok_or_err(ser, f"EVAL {args.code}", stream=True)
    print(res)
    return 0


def cmd_gc(ser, _args) -> int:
    res = expect_ok_or_err(ser, "GC")
    print(res)
    return 0


def cmd_reset(ser, args) -> int:
    cmd = "RESET HARD" if args.hard else "RESET"
    res = expect_ok_or_err(ser, cmd)
    print(res)
    return 0


def cmd_monitor(ser, _args) -> int:
    print("Connected to Trypillia ESP32 monitor (Ctrl+C interrupts script, Ctrl+] exits)", flush=True)
    fd = sys.stdin.fileno()
    old_attrs = termios.tcgetattr(fd)
    try:
        tty.setraw(fd)
        while True:
            rlist, _, _ = select.select([fd], [], [], 0.02)
            if fd in rlist:
                ch = os.read(fd, 1)
                if not ch:
                    break
                if ch == b"\x1d":  # Ctrl+]
                    break
                ser.write(ch)
                ser.flush()
            waiting = ser.in_waiting
            if waiting:
                out = ser.read(waiting)
                if out:
                    sys.stdout.buffer.write(out)
                    sys.stdout.buffer.flush()
            else:
                time.sleep(0.01)
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old_attrs)
        print("\nMonitor closed.")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="trypillia_esp.py",
        description="Upload scripts and control Trypillia ESP32 base firmware over UART.",
    )
    parser.add_argument(
        "-p", "--port",
        default=os.environ.get("TRYPILLIA_PORT", "/dev/ttyUSB0"),
        help="Serial port (default: $TRYPILLIA_PORT or /dev/ttyUSB0)",
    )
    parser.add_argument("-b", "--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument("--timeout", type=float, default=5.0, help="Serial timeout in seconds (default: 5.0)")

    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("ping", help="Check firmware responsiveness (PING -> PONG)")
    sub.add_parser("info", help="Print firmware JSON metadata")
    sub.add_parser("ls", help="List files on SPIFFS (/fs)")

    p_cat = sub.add_parser("cat", help="Read remote file contents")
    p_cat.add_argument("remote", help="Remote filename on /fs")
    p_cat.add_argument("-o", "--output", help="Write bytes to local file instead of stdout")

    p_rm = sub.add_parser("rm", help="Delete remote file")
    p_rm.add_argument("remote", help="Remote filename on /fs")

    p_up = sub.add_parser("upload", help="Upload local .try or .tryb file to /fs")
    p_up.add_argument("local", help="Local file path")
    p_up.add_argument("remote", nargs="?", help="Remote filename (defaults to local basename)")
    p_up.add_argument("--run", action="store_true", help="Execute file immediately after upload")

    p_run = sub.add_parser("run", help="Execute a script or bytecode file on /fs")
    p_run.add_argument("remote", help="Remote filename on /fs")

    p_eval = sub.add_parser("eval", help="Evaluate inline Trypillia code on the device")
    p_eval.add_argument("code", help="Trypillia code snippet")

    sub.add_parser("gc", help="Run VM garbage collector and report estimated heap bytes")

    p_rst = sub.add_parser("reset", help="Soft-reset VM or hard-reboot ESP32")
    p_rst.add_argument("--hard", action="store_true", help="Trigger hardware reboot (RESET HARD)")

    sub.add_parser("monitor", help="Open interactive UART serial monitor")
    return parser


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()

    dispatch = {
        "ping": cmd_ping,
        "info": cmd_info,
        "ls": cmd_ls,
        "cat": cmd_cat,
        "rm": cmd_rm,
        "upload": cmd_upload,
        "run": cmd_run,
        "eval": cmd_eval,
        "gc": cmd_gc,
        "reset": cmd_reset,
        "monitor": cmd_monitor,
    }

    ser = open_serial(args.port, args.baud, args.timeout)
    try:
        return dispatch[args.command](ser, args)
    except (RuntimeError, TimeoutError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    finally:
        ser.close()


if __name__ == "__main__":
    raise SystemExit(main())
