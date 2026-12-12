#!/usr/bin/env python3
"""Set up the device over USB: WiFi, and pairing with a ByteBoard server.

Settings are stored on the device and survive reflashing, so this only needs
running once (or when something changes). The WiFi password and the device
token are typed without being shown and are never printed by the device.

Usage, with the board plugged in and running this firmware:

    python tools/configure.py                 # WiFi and image URL (unpaired)
    python tools/configure.py --server https://192.0.2.10:3443   # pair
    python tools/configure.py --show
    python tools/configure.py --unpair

Pairing: add the device in the dashboard (Settings -> Devices) to get its
token. This fetches the server's certificate and shows its fingerprint;
check it matches the one in the dashboard. The device then trusts only that
certificate.

Run it with PlatformIO's Python (~/.platformio/penv/bin/python), which has
pyserial. The board is found automatically; use --port if there's more than
one.
"""

import argparse
import base64
import getpass
import hashlib
import re
import socket
import ssl
import sys
import time
import urllib.parse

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


ESPRESSIF_USB_VID = 0x303A
TOKEN_RE = re.compile(r"^bbd_[0-9a-f]{48}$")


def find_port() -> str:
    from serial.tools import list_ports

    ports = [p.device for p in list_ports.comports() if p.vid == ESPRESSIF_USB_VID]
    if len(ports) == 1:
        return ports[0]
    if not ports:
        raise LookupError("no board found. Plug it in (or pass --port).")
    raise LookupError("more than one board found: " + ", ".join(ports) + ". Pass --port.")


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
    """Reads settings; the device ends its reply with "complete: ..."."""
    wait_for_quiet(ser, 0)
    ser.write(b"show\n")
    ser.flush()
    current = {}
    deadline = time.monotonic() + REPLY_TIMEOUT_S
    while time.monotonic() < deadline:
        raw = ser.readline().decode("utf-8", errors="replace").strip()
        if ERR in raw:
            raise RuntimeError(raw[raw.index(ERR) + len(ERR):])
        if OK not in raw:
            continue
        key, _, value = raw[raw.index(OK) + len(OK):].partition(": ")
        current[key] = value
        if key == "complete":
            return current
    raise TimeoutError(NO_REPLY_HINT)


def fetch_certificate(server: str) -> bytes:
    """The certificate the server presents, as DER. Not verified: the user
    checks its fingerprint against the dashboard instead."""
    u = urllib.parse.urlsplit(server)
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    with socket.create_connection((u.hostname, u.port or 443), timeout=10) as sock:
        with ctx.wrap_socket(sock, server_hostname=u.hostname) as tls:
            return tls.getpeercert(binary_form=True)


def fingerprint(der: bytes) -> str:
    return ":".join(f"{b:02X}" for b in hashlib.sha256(der).digest())


def normalise_server(server: str) -> str:
    u = urllib.parse.urlsplit(server.strip())
    if u.scheme != "https" or not u.hostname:
        raise ValueError("the server must be an https:// address, e.g. https://192.0.2.10:3443")
    if u.path not in ("", "/") or u.query or u.fragment:
        raise ValueError("give just the server's address, without a path")
    return f"https://{u.netloc}"


def prompt(label: str, current: str) -> str:
    return input(f"{label} [{current}]: ")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", help="e.g. /dev/ttyACM0 or COM5 (found automatically)")
    parser.add_argument("--show", action="store_true", help="only show settings")
    parser.add_argument(
        "--server", help="pair with this ByteBoard server, e.g. https://192.0.2.10:3443"
    )
    parser.add_argument(
        "--unpair", action="store_true", help="forget the paired server"
    )
    parser.add_argument(
        "--open-network",
        action="store_true",
        help="the WiFi network has no password",
    )
    parser.add_argument(
        "--no-reboot", action="store_true", help="don't restart afterwards"
    )
    args = parser.parse_args()

    if args.server:
        try:
            args.server = normalise_server(args.server)
        except ValueError as e:
            print(f"Error: {e}", file=sys.stderr)
            return 1

    if not args.port:
        try:
            args.port = find_port()
        except LookupError as e:
            print(f"Error: {e}", file=sys.stderr)
            return 1
        print(f"Using {args.port}")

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
    for key in ("ssid", "password", "url", "server", "token", "cert", "splash", "mode"):
        print(f"  {key}: {current.get(key, '?')}")
    if args.show:
        return 0

    if args.unpair:
        return send(ser, args, {"server": "", "token": "", "cert": ""})

    updates = {}
    if args.server:
        pairing = pair(args.server)
        if pairing is None:
            return 1
        updates.update(pairing)
        # WiFi is only asked for if it isn't set up yet.
        if current.get("ssid", "(not set)") != "(not set)":
            return send(ser, args, updates)

    print("\nPress Enter to keep a current value.")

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

    if not args.server:
        url = prompt("Image URL", current.get("url", ""))
        if url:
            updates["url"] = url

    return send(ser, args, updates)


def pair(server: str):
    """Asks for what pairing needs. Returns the settings to send, or None."""
    try:
        der = fetch_certificate(server)
    except (OSError, ssl.SSLError) as e:
        print(f"Could not connect to {server}: {e}", file=sys.stderr)
        return None
    fp = fingerprint(der)
    print(f"\nThe server at {server} presented a certificate with fingerprint")
    print(f"  {fp}")
    print("Check it matches the one in the dashboard (Settings -> Devices).")
    if input("Does it match? [y/N]: ").strip().lower() not in ("y", "yes"):
        print("Not paired; nothing changed.")
        return None

    token = getpass.getpass("Device token (from the dashboard, not shown): ").strip()
    if not TOKEN_RE.match(token):
        print("That isn't a device token. It looks like bbd_ followed by 48 "
              "characters.", file=sys.stderr)
        return None
    return {
        "server": server,
        "cert": base64.b64encode(der).decode("ascii"),
        "token": token,
        "_fingerprint": fp,
    }


def send(ser: serial.Serial, args: argparse.Namespace, updates: dict) -> int:
    expected_fp = updates.pop("_fingerprint", None)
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
            reply = command(ser, line)[0]
            print(reply)
            # The device reports the fingerprint of what it stored.
            if key == "cert" and value and expected_fp and expected_fp not in reply:
                print("The device stored a different certificate; not "
                      "rebooting.", file=sys.stderr)
                return 1

        current = show(ser)
        if current.get("complete") != "yes":
            print("Settings saved, but the WiFi network, or a server or URL, "
                  "is still missing. Run this again to finish.")
            return 1
        print(f"Mode: {current.get('mode', '?')}")

        if not args.no_reboot:
            print(command(ser, "reboot")[0])
    except (RuntimeError, TimeoutError) as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1

    print("Done.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
