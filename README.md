# Vudio

A virtual audio loopback device driver for macOS. It works as a Core Audio HAL plugin, enabling audio routing between applications.

## Features

- Appears as a virtual audio device in macOS Sound settings
- Loopback functionality — output audio can be read back as input
- 2ch stereo / 48 kHz / 32-bit float
- Volume control for both input and output
- Universal binary (Intel & Apple Silicon)

## Requirements

- macOS
- Xcode Command Line Tools (`clang`, `codesign`)

## Code Signing

The build requires a code signing identity. Create `codesign.env` in the project root:

```
CODESIGN_IDENTITY = Developer ID Application: Your Name (TEAM_ID)
```

Without `codesign.env`, the build falls back to ad-hoc signing (`-`).

> [!NOTE]
> Ad-hoc signed HAL plugins may not load under SIP-enabled environments.

## Build

```sh
make
```

## Install

```sh
make install
```

or

```sh
./scripts/install.sh
```

The driver is installed to `/Library/Audio/Plug-Ins/HAL/Vudio.driver`. After installation, "Vudio" will appear in System Settings > Sound.

## Uninstall

```sh
make uninstall
```

or

```sh
./scripts/uninstall.sh
```

## License

MIT
