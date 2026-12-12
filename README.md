# Hardware Development Kit

> **This is an unofficial fork of [tidbyt/hdk](https://github.com/tidbyt/hdk)** that adds support for the Adafruit MatrixPortal S3. It is not affiliated with or endorsed by Tidbyt. The badges and links below refer to the upstream project. Changes made in this fork are marked with a "Modified by ByteBoard contributors" notice at the top of each affected file.
[![Docs](https://img.shields.io/badge/docs-tidbyt.dev-blue?style=flat-square)](https://tidbyt.dev)
[![Build Status](https://img.shields.io/github/actions/workflow/status/tidbyt/hdk/main.yaml?style=flat-square)](https://github.com/tidbyt/hdk/actions/workflows/main.yaml)
[![Discourse](https://img.shields.io/discourse/status?server=https%3A%2F%2Fdiscuss.tidbyt.com&style=flat-square)](https://discuss.tidbyt.com/)
[![Discord Server](https://img.shields.io/discord/928484660785336380?style=flat-square)](https://discord.gg/r45MXG4kZc)

This repository contains a community supported firmware for the Tidbyt hardware 🤓. 

![social banner](./docs/assets/social.png)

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
~/.platformio/penv/bin/python tools/configure.py --port /dev/ttyACM0
```
The password is typed without being shown, and the device never prints it.
Use `--show` to see the current settings. You can also type `help` in a serial
monitor for the underlying commands.

## Display behaviour
- From power-on until the first image arrives (or while the device isn't
  configured), an animated colour splash plays.
- The device downloads the image URL every 10 seconds. A different image
  replaces the current one only after the current one has played through at
  least once (so long animations aren't cut short), up to a limit of 60
  seconds. Identical downloads are ignored, so a repeating animation isn't
  restarted.
- Images change with a short transition, picked at random: crossfade, push
  left, slide up or dissolve.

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

[1]: https://github.com/tidbyt/pixlet
[2]: https://docs.platformio.org/en/latest/core/installation/index.html
[3]: https://www.adafruit.com/product/5778
