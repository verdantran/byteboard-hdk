#!/usr/bin/env python3
"""Set the device's WiFi network, password and image URL over USB.

Settings are stored on the device and survive reflashing, so this only needs
running once (or when something changes). The password is typed without being
shown and is never printed by the device.

Usage, with the board plugged in and running this firmware:

    ~/.platformio/penv/bin/python tools/configure.py --port /dev/ttyACM0
    ~/.platformio/penv/bin/python tools/configure.py --port /dev/ttyACM0 --show
"""

import argparse
import getpass
import sys
import time

try:
    import serial
except ImportError:
    sys.exit(
        "pyserial is required. Run this with PlatformIO's Python, which has it:\n"
        "  ~/.platformio/penv/bin/python tools/configure.py ..."
    )

OK = "config: OK "
ERR = "config: ERR "
REPLY_TIMEOUT_S = 5
BOOT_SETTLE_S = 2
NO_REPLY_HINT = (
    "no reply from the device. Make sure it's running this firmware (not in "
    "bootloader mode), then press RESET on the board and try again."
)


def open_port(port: str) -> serial.Serial:
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.timeout = 0.2
    ser.write_timeout = REPLY_TIMEOUT_S
    # Keep DTR/RTS low: on the ESP32-S3's USB port, toggling them resets the
    # chip (and can drop it into the bootloader).
    ser.dtr = False
    ser.rts = False
    ser.open()
    # Opening the port can restart the device. Wait for it to boot and for
    # its log output to go quiet before sending anything.
    wait_for_quiet(ser, BOOT_SETTLE_S)
    return ser


def wait_for_quiet(ser: serial.Serial, minimum_s: float) -> None:
    """Read and discard output for at least minimum_s, then until 0.5 s of
    silence (capped, in case the device logs continuously)."""
    start = time.monotonic()
    last_data = start
    while True:
        now = time.monotonic()
        if now - start >= minimum_s and now - last_data >= 0.5:
            return
        if now - start >= minimum_s + 5:
            return
        if ser.read(ser.in_waiting or 1):
            last_data = time.monotonic()


def command(ser: serial.Serial, line: str, expect_lines: int = 1) -> list:
    """Send one command and return its reply lines (without the prefix)."""
    wait_for_quiet(ser, 0)
    try:
        ser.write((line + "\n").encode("utf-8"))
        ser.flush()
    except serial.SerialTimeoutException:
        raise TimeoutError(NO_REPLY_HINT)

    replies = []
    deadline = time.monotonic() + REPLY_TIMEOUT_S
    while time.monotonic() < deadline and len(replies) < expect_lines:
        raw = ser.readline().decode("utf-8", errors="replace").strip()
        # Log output can share a line with a reply, so look anywhere in it.
        if ERR in raw:
            raise RuntimeError(raw[raw.index(ERR) + len(ERR):])
        if OK in raw:
            replies.append(raw[raw.index(OK) + len(OK):])
    if len(replies) < expect_lines:
        raise TimeoutError(NO_REPLY_HINT)
    return replies


def show(ser: serial.Serial) -> dict:
    current = {}
    for reply in command(ser, "show", expect_lines=4):
        key, _, value = reply.partition(": ")
        current[key] = value
    return current


def prompt(label: str, current: str) -> str:
    return input(f"{label} [{current}]: ")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", required=True, help="e.g. /dev/ttyACM0 or COM5")
    parser.add_argument("--show", action="store_true", help="only show settings")
    parser.add_argument(
        "--open-network",
        action="store_true",
        help="the WiFi network has no password",
    )
    parser.add_argument(
        "--no-reboot", action="store_true", help="don't restart afterwards"
    )
    args = parser.parse_args()

    try:
        ser = open_port(args.port)
    except serial.SerialException as e:
        print(f"Could not open {args.port}: {e}", file=sys.stderr)
        return 1

    try:
        return run(ser, args)
    finally:
        # Discard anything unsent; otherwise closing can hang while the OS
        # waits to deliver it to a device that isn't reading.
        ser.reset_output_buffer()
        ser.close()


def run(ser: serial.Serial, args: argparse.Namespace) -> int:
    try:
        current = show(ser)
    except (RuntimeError, TimeoutError) as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1

    print("Current settings:")
    for key in ("ssid", "password", "url"):
        print(f"  {key}: {current.get(key, '?')}")
    if args.show:
        return 0

    print("\nPress Enter to keep a current value.")
    updates = {}

    ssid = prompt("WiFi network (SSID)", current.get("ssid", ""))
    if ssid:
        updates["ssid"] = ssid

    if args.open_network:
        updates["password"] = ""
    else:
        password = getpass.getpass("WiFi password [keep current]: ")
        if password:
            confirm = getpass.getpass("Confirm password: ")
            if confirm != password:
                print("Passwords don't match; nothing changed.", file=sys.stderr)
                return 1
            updates["password"] = password

    url = prompt("Image URL", current.get("url", ""))
    if url:
        updates["url"] = url

    for key, value in updates.items():
        if "\n" in value or "\r" in value:
            print(f"{key} can't contain line breaks.", file=sys.stderr)
            return 1

    if not updates:
        print("Nothing to change.")
        return 0

    try:
        for key, value in updates.items():
            line = f"set {key} {value}" if value else f"set {key}"
            print(command(ser, line)[0])

        current = show(ser)
        if current.get("complete") != "yes":
            print("Settings saved, but the WiFi network or URL is still "
                  "missing. Run this again to finish.")
            return 1

        if not args.no_reboot:
            print(command(ser, "reboot")[0])
    except (RuntimeError, TimeoutError) as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1

    print("Done.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
