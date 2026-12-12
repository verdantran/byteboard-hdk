<!-- Modified by ByteBoard contributors, 2026: rewritten for the MatrixPortal S3 fork -->
# Contributing

Contributions are welcome. Everyone participating is expected to follow the
[Code of Conduct](CODE_OF_CONDUCT.md).

## Making a change

1. Open an issue first for anything bigger than a small fix, so we can agree
   on the approach.
2. Build with `pio run` before opening a pull request. CI runs the same build
   on every pull request and must pass.
3. Test on hardware (Adafruit MatrixPortal S3) where you can, and say in the
   pull request what you tested.

## Licensing

This project is licensed under the [Apache License 2.0](../LICENSE), and is a
fork of [tidbyt/hdk](https://github.com/tidbyt/hdk). By contributing, you
agree that your contribution is licensed under the same terms (section 5 of
the license). There is no separate contributor agreement to sign.

To meet the license's requirements:

- When you change an existing file, add a line at the top saying so, in the
  file's comment style, e.g.
  `// Modified by ByteBoard contributors, 2026: <what changed>`.
- Don't remove existing copyright, license or attribution notices, including
  those in third-party code under `lib/`.
- Only add dependencies or copied code whose license is compatible with
  Apache 2.0 (e.g. MIT, BSD, Apache 2.0). Not GPL.

## Secrets

Never commit WiFi credentials, URLs with tokens, or firmware builds made with
them. Device settings belong on the device (`tools/configure.py`), not in the
code.
