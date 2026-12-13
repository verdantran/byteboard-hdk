<!-- Modified by ByteBoard contributors, 2026: rewritten for the MatrixPortal S3 fork; pairing with a ByteBoard server; splash styles; pairing animation; moved to verdantran/ByteBoard -->
# Hardware Development Kit (ByteBoard fork)
[![Build](https://img.shields.io/github/actions/workflow/status/verdantran/byteboard-hdk/build.yaml?branch=main&style=flat-square)](https://github.com/verdantran/byteboard-hdk/actions/workflows/build.yaml)

> **This repository has moved.** The firmware now lives in the `firmware/` folder of
> [verdantran/ByteBoard](https://github.com/verdantran/ByteBoard), together with the server. This repository is
> archived and no longer updated.

> **This is an unofficial fork of [tidbyt/hdk](https://github.com/tidbyt/hdk)**
> for the Adafruit MatrixPortal S3. It is not affiliated with or endorsed by
> Tidbyt. Changes made in this fork are marked with a "Modified by ByteBoard
> contributors" notice at the top of each affected file.

Community firmware that shows animated WebP images, fetched from a URL, on a
64×32 LED matrix.

## Hardware
This fork targets the [Adafruit MatrixPortal S3][3] driving a 64×32 HUB75 LED
panel. It no longer supports Tidbyt devices: if you have a Tidbyt, use the
upstream [tidbyt/hdk](https://github.com/tidbyt/hdk) instead.

Power the panel from its own 5 V supply rather than through the board's USB
port: a lit panel can draw more than USB provides, and the voltage drop can
stop the board from being recognised over USB.

## Setup
This project uses PlatformIO to build, flash, and monitor the firmware.
To get started, you will need to download [PlatformIO Core][2] on your computer.

Additionally, this firmware is designed to work with [Pixlet][1]. Using
`pixlet serve`, you can serve a WebP on your local network. Take note of your
computer's IP address; you'll give the device this URL during setup below.
While we had pixlet in mind, you can point this firmware at any URL that hosts
a 64×32 WebP image.

## Getting Started
Flash the firmware (no WiFi details needed; the firmware contains no secrets):
```
pio run --environment adafruit_matrixportal_esp32s3 --target upload --upload-port /dev/ttyACM0
```
If the board stays in bootloader mode after flashing, press its RESET button.

Then set your WiFi network, password and image URL. They are stored on the
device and kept when you reflash, so this is only needed once:
```
~/.platformio/penv/bin/python tools/configure.py
```
The board is found automatically (pass `--port` if you have more than one).
The password is typed without being shown, and the device never prints it.
Use `--show` to see the current settings. You can also type `help` in a serial
monitor for the underlying commands.

### Pairing with a ByteBoard server
With a [ByteBoard API](https://github.com/verdantran/ByteBoardAPI) server, pair
the device instead of giving it an image URL. A paired device:
- talks to the server over HTTPS, trusting only that server's own certificate;
- identifies itself with its own token, which you can revoke from the dashboard;
- picks up brightness and playback changes, and skips or "show now" from the
  dashboard, within a second or two.

In the dashboard, open Settings → Devices, choose **Pair a device**, then run:
```
~/.platformio/penv/bin/python tools/configure.py --server https://<server>:3443
```
It shows the fingerprint of the certificate the server presented. Check it
matches the one in the dashboard before you accept: that's what stops anything
else on your network from posing as the server. Then paste the token when
asked; it isn't shown. Use `--unpair` to go back to the image URL.

## Display behaviour
- From power-on until the first image arrives (or while the device isn't
  configured), an animated splash plays: plasma, greyscale plasma, ripples,
  starfield or fire, or a random one each start. A paired device takes the
  style from the server (Settings → Playback) and keeps it for its next start;
  you can also set it with `set splash <style>` in a serial monitor.
- Once the device knows how it's connected, a padlock surfaces through the
  splash. If the connection is secure (a paired server's pinned certificate,
  or a verified `https://` image URL) it snaps shut and turns green, with a
  green pulse; over plain `http://` it stays open and turns red. Then the first
  image comes in. Type `demo secure` or `demo insecure` in a serial monitor to
  see either again.
- The first start after pairing shows the pairing animation instead of the
  splash: hex digits churn across the panel while the device connects. Once
  the server has accepted the device's token over the pinned certificate, the
  digits settle, column by column, into that certificate's SHA-256
  fingerprint (the one you checked when pairing), then dissolve into a green
  padlock and "PAIRED" before the first image comes in. If the server can't be
  reached or rejects the token, the digits keep churning. Later starts show
  the usual splash. Type `demo pairing` in a serial monitor to see it again.
- Unpaired, the device downloads the image URL every 10 seconds. A different
  image replaces the current one only after the current one has played through
  at least once (so long animations aren't cut short), up to a limit of 60
  seconds. Identical downloads are ignored, so a repeating animation isn't
  restarted.
- Paired, it asks the server for the next app once the current one has shown
  for the server's "time per app" and played through at least once. The time
  per app, the 60-second limit and the transition are all set in the
  dashboard.
- Images change with a short transition, by default picked at random:
  crossfade, push left, slide up or dissolve.

## Brightness
If the image URL's response includes an `X-Brightness` header (a whole number
from 0 to 100), the display fades to that brightness over two seconds: a
percentage of the panel's safe maximum, where 0 turns it off. The ByteBoard API
sends it on every response, following its brightness, quiet-hours and routine
settings. Without the header, the brightness stays at its default.

## Monitoring Logs
To check the output of your running firmware, run the following:
```
pio device monitor
```

## Contributing
See [CONTRIBUTING](docs/CONTRIBUTING.md), [SUPPORT](docs/SUPPORT.md) and
[SECURITY](docs/SECURITY.md).

[1]: https://github.com/tidbyt/pixlet
[2]: https://docs.platformio.org/en/latest/core/installation/index.html
[3]: https://www.adafruit.com/product/5778
