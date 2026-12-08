<p align="right">
  <a href="manual-build-and-flash.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# Manual Build and Flash Quickstart

This page is the human-oriented one-page flow from a checkout to a running device, without an AI agent. It is a quick reference, not a second source of truth: installation, validation rules, and data policy stay authoritative in [environment-setup.md](environment-setup.md), [build-and-test.md](build-and-test.md), and [firmware-layout.md](firmware-layout.md). When this page and those documents disagree, follow those documents and update this page.

## Prerequisites

- **ESP-IDF v5.5.3** for ESP32-C3, installed and working. `idf.py --version` must print `ESP-IDF v5.5.3`. A clean machine should start with [environment-setup.md](environment-setup.md).
- A **data-capable USB cable**, not a charge-only cable.
- Serial-port permission for your user. On Linux this is commonly the `dialout` group, and a new login session is required after changing it.
- The device connected to the computer. ESP32-C3 exposes the native **USB Serial/JTAG** interface, so the port usually appears as `/dev/ttyACM*` on Linux or `cu.usb*` on macOS.

Close any other serial monitor, WebSerial page, or IDE terminal that holds the port before flashing.

## Activate ESP-IDF

Activation applies only to the current shell. Use `source` (or the leading dot), never execute `export.sh` directly, or the current shell stays unconfigured:

```bash
source <path-to-esp-idf-v5.5.3>/export.sh
idf.py --version
```

Do not continue unless the version is exactly `ESP-IDF v5.5.3`. Install another version side by side rather than replacing it.

## Build the firmware

From the repository root, the preferred path is the repository gate. It builds in an isolated directory from the tracked defaults and verifies the merged image and configured layout:

```bash
./tools/validate.sh            # static checks, host tests, firmware build, layout checks
./tools/validate.sh --firmware # firmware build and image/layout verification only
./tools/validate.sh --static   # repository checks and host tests only
```

A passing gate leaves these artifacts:

| Artifact | Purpose |
| --- | --- |
| `build/FoloToy-AI-Passport-full.bin` | Verified merged image; flash from `0x0` |
| `build/FoloToy-AI-Passport.bin` | Application-only image; belongs at `0x10000`, never at `0x0` |
| `build/firmware/<sha256>/` | Debug bundle: ELF, MAP, bootloader, partition table, and `flash_args` |

An incremental `idf.py build` is useful while iterating, but it is not the delivery path and it depends on the local, Git-ignored `sdkconfig`. Use the gate for the image you intend to flash or hand off.

## Verify the artifact

Do not flash a file left over from an earlier or failed build. Check the bundle and record its identity:

```bash
python3 tools/archive_firmware.py verify build/firmware/<sha256>
sha256sum build/FoloToy-AI-Passport-full.bin
```

The directory name, `manifest.json`, and the printed hash must agree. Keep the matching ELF from that bundle for decoding a crash later; do not substitute an ELF from another rebuild.

## Find the port

```bash
# Linux
ls /dev/ttyACM* /dev/ttyUSB* 2>/dev/null
# macOS
ls /dev/cu.* 2>/dev/null
```

On Windows, use Device Manager or the port list printed by `python -m serial.tools.list_ports -v` in the activated ESP-IDF environment. If several ports exist, identify the intended device before writing; never assume the first port is correct.

## Flash the firmware

### Option A: complete refresh

Use the verified merged image for a blank device or an intentional full refresh:

```bash
python -m esptool --chip esp32c3 -p <port> -b 460800 \
    write_flash 0x0 build/FoloToy-AI-Passport-full.bin
```

> [!WARNING]
> A merged image pads the gaps between images, so flashing it from `0x0` can **reset NVS and PHY data**. Existing Wi-Fi credentials, settings, and application records may be lost. Export anything you need to keep first. A merged flash is not a chip erase, and it does not authorize `erase-flash`.

### Option B: keep existing settings

When NVS state must survive, write only the component images at their configured offsets and leave the data regions untouched:

```bash
python -m esptool --chip esp32c3 -p <port> -b 460800 write_flash \
    0x0     build/firmware/<sha256>/bootloader/bootloader.bin \
    0x8000  build/firmware/<sha256>/partition_table/partition-table.bin \
    0x10000 build/firmware/<sha256>/FoloToy-AI-Passport.bin
```

Before relying on this:

- Confirm the offsets in that bundle's `manifest.json` or `flash_args`; a custom partition layout may use different offsets. Treat `flash_args` as data, never execute it as a shell script.
- Confirm the partition layout on the device matches the new table, so the preserved NVS region is the one the new firmware expects. If the layouts differ, stop and save the data first, or use Option A with the user's explicit consent.
- Do not run a rebuild-and-flash command that silently replaces the artifact you just verified.

### Option C: incremental development flash

`idf.py -p <port> flash` is acceptable for quick iteration with an activated environment and a compatible local `sdkconfig`, but it is not the delivery or acceptance path. Do not use it to produce a release image.

## Watch the startup log

```bash
idf.py -p <port> monitor
```

The monitor resets the device when it opens. Exit with `Ctrl+]`, then release the port before handing it back. For a crash, decode the log with the matching ELF from the verified bundle; otherwise addresses and line numbers can be wrong.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| `idf.py: command not found` | Activate the correct ESP-IDF with `source .../export.sh` in this shell. |
| Version is not `v5.5.3` | Stop; activate or install v5.5.3 side by side. Do not build with another version. |
| `Permission denied` on the port | Add your user to the serial group and start a new login session. |
| Port is missing | Check the cable is data-capable, the device is on, and USB forwarding works in a VM or WSL. |
| Port is busy | Close `idf.py monitor`, WebSerial, IDE terminals, and other serial clients. |
| `Failed to connect` while flashing | Recheck the port, hold the device in download mode if required by the board, and retry after correcting the cause. Do not erase Flash as a first repair. |
| Build succeeds but old behavior runs | The flash and the running image disagree, or the app was written to the wrong offset. Re-verify the bundle and flash the intended image. |

## Report the result

Report these fields separately instead of reducing everything to "it works":

```text
Build: PASS / FAIL / NOT RUN
Host tests: PASS / FAIL / NOT RUN
Device tests: PASS / FAIL / NOT RUN
Unverified: remaining board, instrument, or user checks
```

A successful build and a clean startup log are not hardware acceptance. Screen rendering, audio quality, button behavior, RF performance, and sleep current still require observed device checks. See the [hardware guide](../../hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.md) for the applicable matrix, and the [flashing and stored data](firmware-layout.md#flashing-and-stored-data) policy for data impact.
