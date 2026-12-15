# logicfu
This tool reads a firmware image file (raw payload), offers it to a device and passes the firmware to it.  The tool is also capable of searching for the device based on the protocol settings and requesting/printing FW Version information.
The settings files are optional. For each setting, the first source that supplies a value takes precedence.

1. An explicit command-line option, where available.
2. The INI file specified by `-c` or `--config`. This file must exist.
3. `logicfu.ini` in the current working directory, if present.
4. The built-in default.

The `[Offer]` section sets `ComponentId` (8-bit, default `0x40`), `CompatVariantMask` (32-bit, default `0x01000000`), and `Token` (8-bit, default `0x55`). `ComponentId` and `Token` accept decimal values from 0 to 255 or hexadecimal values from `0x00` to `0xFF`. For example, `ComponentId=64` and `ComponentId=0x40` are equivalent, as are `Token=85` and `Token=0x55`. `CompatVariantMask` requires the `0x` prefix. `CompatVariantMask` describes the hardware variants supported by the image. Use the mask from the firmware package or the target device's CFU implementation.

`[Offer]` also accepts `PlatformId` (16-bit). When omitted, the tool uses the USB PID parsed from the selected device's HID path, falling back to the effective PID filter if the path cannot be parsed. Set `ForceImageVersion=0.3.768` in `[Offer]` to use that version in the Offer. The format is decimal `Major.Minor.Build`, with Major and Minor in the range 0–255 and Build in the range 0–65535. The command-line option `--force-image-version` takes precedence. When neither is specified, the tool requires a readable `VERSIONMAGIC` version in the firmware image.

Set `ForceImmediateReset=1` or `ForceImmediateReset=0x1` in `[Offer]` to ask the device to reset after the update. Use `0` or `0x0` to disable the request (the default). The command-line flag `--force-immediate-reset` overrides the INI value and enables the request.

Set `ForceIgnoreVersion=1` or `ForceIgnoreVersion=0x1` in `[Offer]` to ask the device to bypass version checking. Use `0` or `0x0` to disable the request (the default). The command-line flag `--force-ignore-version` overrides the INI value and enables the request.

## Usage
&nbsp;&nbsp;&nbsp;&nbsp;logicfu.exe \<binfile\> [options]<br>
&nbsp;&nbsp;&nbsp;&nbsp;logicfu.exe --show-device [options]<br>
The update sends the raw payload to the first matching device. File offsets become the destination addresses. If the source file contains CFU records with address and length headers, extract the payload at the corresponding offsets before using it here.

## Options
&nbsp;&nbsp;&nbsp;&nbsp;-c, --config \<protocolSettingsPath\>: protocol settings file, applied over logicfu.ini and the built-in defaults<br>
&nbsp;&nbsp;&nbsp;&nbsp;--show-device: show the version of the device<br>
&nbsp;&nbsp;&nbsp;&nbsp;-j, --jsonl: emit messages as JSON Lines on stdout<br>
&nbsp;&nbsp;&nbsp;&nbsp;-f, --force-image-version \<Major\>.\<Minor\>.\<Build\>: use this version instead of the one read from the firmware image<br>
&nbsp;&nbsp;&nbsp;&nbsp;-v, --force-ignore-version: ask the device to bypass version checking<br>
&nbsp;&nbsp;&nbsp;&nbsp;-i, --force-immediate-reset: ask the device to reset right after the update completes<br>
&nbsp;&nbsp;&nbsp;&nbsp;-t, --token \<Token\>: override the offer token (0-255, decimal or 0x hex, built-in default 0x55)<br>
&nbsp;&nbsp;&nbsp;&nbsp;--vid \<Vid\>: override the USB vendor ID filter (hex starting with 0x, e.g. --vid 0x046D). Use 0x0 to allow any vendor ID.<br>
&nbsp;&nbsp;&nbsp;&nbsp;-p, --pid \<Pid\>: override the USB product ID filter (hex starting with 0x, e.g. --pid 0x0999). Use 0x0 to allow any product ID.<br>
&nbsp;&nbsp;&nbsp;&nbsp;-s, --serial-number \<SerialNumber\>: only use the device with this serial number (exact match, e.g. -s ABC12345); any serial number if not specified<br>
&nbsp;&nbsp;&nbsp;&nbsp;-w, --wait-for-device \<Seconds\>: wait up to this many seconds (decimal) for a device to appear; stops waiting as soon as one is found. Default 0: do not wait<br><br>
&nbsp;&nbsp;&nbsp;&nbsp;--block-delay \<Milliseconds\>: wait after each CFU content acknowledgement before sending the next block. Use decimal milliseconds (0–4294967294, default 0). No delay applies before the first block or after the last. For example, `logicfu.exe --block-delay 10 firmware.bin` adds 10 ms between blocks.<br>
&nbsp;&nbsp;&nbsp;&nbsp;--stop-at \<Percentage\>: terminate the process with exit code 1223 when acknowledged payload progress reaches or exceeds the given integer percentage (0–100). At 0, the offer has been accepted and the first content packet is still pending. At 100, the device has acknowledged the last content packet and the tool has yet to report update success.<br><br>
  
## Version encoding (Logitech)
Firmware images carry a version and project marker in the form `VERSIONMAGIC<Major.Minor.Build>ProjectName`. Build date and time may follow as annotations.

```text
VERSIONMAGIC<1.0.323>Gauguin, Apr 26 2023, 19:44:53
```

The marker requires a project name immediately after `>`. The parser reads letters, digits, underscores, and hyphens as the project name. The example yields version `1.0.323` and project `Gauguin`. The date and time document when the firmware was built.

The project name identifies the intended product and can be used to prevent cross-project updates. Currently, `logicfu` logs the parsed project name and uses the numeric version in the CFU OFFER. Project matching is outside the current host-side validation.

A Logitech version is Major (1 byte), Minor (1 byte), Build Number (2 bytes). The CFU version is Major (1 byte), Minor (2 bytes), Variant (1 byte). To avoid overflow, the Logitech Build Number is stored in CFU.Minor and the Logitech Minor in CFU.Variant:<br>
&nbsp;&nbsp;&nbsp;&nbsp;Logi.Major = CFU.Major<br>
&nbsp;&nbsp;&nbsp;&nbsp;Logi.Minor = CFU.Variant<br>
&nbsp;&nbsp;&nbsp;&nbsp;Logi.Build = CFU.Minor<br>
The tool prints a version read from a device as LogiVersion, in the order CFU.Major.CFU.Variant.CFU.Minor, and sends the version of the firmware image the same way.<br><br>

## Protocol settings and defaults
The settings file is a standard INI file with `[Device]`, `[Reports]`, and `[Offer]` sections. All settings are optional. Numeric settings use 0x-prefixed hexadecimal values, with decimal values also accepted for `ComponentId`, `Token`, `ForceImmediateReset`, and `ForceIgnoreVersion`. `ForceImageVersion` uses decimal `Major.Minor.Build`. Set `VID`, `PID`, or `UsageCollection` to `0x0` to disable that filter. Built-in defaults for `[Device]` and `[Reports]` follow.<br>
&nbsp;&nbsp;&nbsp;&nbsp;[Device]: VID=any, PID=any, UsagePage=0xFF07, UsageCollection=0x31<br>
&nbsp;&nbsp;&nbsp;&nbsp;[Reports]: VersionFeatureUsage=0x62, ContentOutputUsage=0x61, ContentResponseInputUsage=0x66<br>
&nbsp;&nbsp;&nbsp;&nbsp;[Reports]: OfferOutputUsage=0x8E, OfferResponseInputUsage=0x8A<br>
Key and section names are not case sensitive. Lines starting with `;` or `#` are comments.<br><br>

## Example protocol settings doc
```ini
[Device]
VID=0x046D
PID=0x0999
UsagePage=0xFF07
UsageCollection=0x31

[Reports]
VersionFeatureUsage=0x62
ContentOutputUsage=0x61
ContentResponseInputUsage=0x66
OfferOutputUsage=0x8E
OfferResponseInputUsage=0x8A
```
