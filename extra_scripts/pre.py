#!/usr/bin/env python3
# Modified by ByteBoard contributors, 2026: stop compiling WiFi credentials and URL into the firmware

Import("env")

# Settings now live on the device (see tools/configure.py), so builds contain
# no secrets. Warn anyone still passing the old environment variables.
_OLD_VARS = ("TIDBYT_WIFI_SSID", "TIDBYT_WIFI_PASSWORD", "TIDBYT_REMOTE_URL")


def main() -> None:
    import os

    stale = [v for v in _OLD_VARS if os.environ.get(v)]
    if stale:
        print(
            "Warning: " + ", ".join(stale) + " are no longer used and have been "
            "ignored. Set WiFi and URL on the device with tools/configure.py."
        )

    env.Append(
        CPPDEFINES=[
            "-DNO_GFX",
            "-DNO_FAST_FUNCTIONS",
        ],
    )


main()
