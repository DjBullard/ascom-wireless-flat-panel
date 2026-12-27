# Python control for the Wireless Flat Panel

A small, cross-platform Bluetooth LE client and CLI for the DarkSkyGeek ASCOM
wireless flat panel. It talks directly to the Arduino firmware's BLE service,
so it works on macOS, Linux (including Raspberry Pi), and Windows without the
Windows-only ASCOM driver.

This is also the reference implementation for a future INDI driver.

## Install

From the repository root:

```bash
python3 -m venv .venv
.venv/bin/pip install -e ./python
```

On Linux/Raspberry Pi, install BlueZ and the D-Bus development/runtime pieces
first (for example `sudo apt install bluetooth bluez`), and make sure the user
running the tool can access the Bluetooth daemon. On Raspberry Pi OS, running
as a user in the `bluetooth` group is usually enough:

```bash
sudo usermod -aG bluetooth "$USER"
# log out and back in, or reboot
```

On macOS, grant Bluetooth permission to the terminal app the first time it is
used. On Windows, Bluetooth LE must be enabled.

## Turn it on

```bash
.venv/bin/flatpanel on 512
```

`512` is roughly half brightness (the valid range is `0` to `1023`). The
command verifies the value by reading it back from the panel, prints the
result, and **keeps the Bluetooth connection open** until you press `Ctrl+C`.

This hold is required by the firmware: when the BLE connection closes (for
example, because the panel goes out of range or the computer sleeps), the
firmware resets brightness to 0 and turns the LEDs off. On macOS you can wrap
the command with `caffeinate -i` to prevent idle sleep while it is holding.
While holding, `flatpanel on` checks the link every second; if it drops, it
rescans, reconnects, restores the requested brightness, and verifies read-back
again. `Ctrl+C` explicitly sets brightness to 0 before disconnecting.

Other examples:

```bash
.venv/bin/flatpanel scan                 # list advertising panels (5 s)
.venv/bin/flatpanel status               # connect, read brightness, disconnect
.venv/bin/flatpanel off                  # set brightness 0 and disconnect
.venv/bin/flatpanel on 256 --seconds 10  # hold for 10 s, then turn off
.venv/bin/flatpanel test                 # sweep levels, verify read-back, finish off
.venv/bin/flatpanel test --levels 0,1,64,256,512,1023,0 --dwell 0.5
```

Add `--json` to `scan`, `status`, or `test` for machine-readable output.

Do not run two controllers against the panel at once (for example, this tool
plus the Windows ASCOM driver, or two copies of `flatpanel on`). The firmware
has no arbitration between controllers, so another connection can overwrite
your brightness and make read-back checks fail.

## Device selection

By default the tool auto-discovers the first advertising `DarkSkyGeek
Calibrator` (matched by its name or BLE service UUID). To select a specific
unit, pass its address/UUID or name, or set an environment variable:

```bash
.venv/bin/flatpanel on 300 --device 9DACC23B-65BB-F6B8-E4AF-71E90D2C796E
FLAT_PANEL_DEVICE=9DACC23B-65BB-F6B8-E4AF-71E90D2C796E .venv/bin/flatpanel status
```

The identifier format depends on the OS: macOS uses a CoreBluetooth UUID,
Linux uses a BlueZ address or D-Bus path, and Windows uses a MAC address.
`flatpanel scan` prints the exact identifier to use.

## Python API

```python
import asyncio
from flatpanel import FlatPanelClient

async def main():
    # The panel turns off if the connection closes, so keep this block open
    # for as long as you want the light on.
    async with FlatPanelClient() as panel:
        print(await panel.get_brightness())   # 0
        await panel.on(256)                   # verify read-back
        await asyncio.sleep(10)
        await panel.off()

asyncio.run(main())
```

`FlatPanelClient` exposes async `connect()`, `disconnect()`, `get_brightness()`,
`set_brightness(value)`, `on(value)`, `off()`, and the `connected` property.
`discover(timeout=...)` returns advertising devices with address, name, and
RSSI.

## BLE protocol

These values come from `Arduino_Firmware/Arduino_Firmware.ino` and
`ASCOM_Driver/WirelessFlatPanel.cs`:

| Item | Value |
| --- | --- |
| Advertised name | `DarkSkyGeek Calibrator` |
| Service UUID | `0d389e0f-25dc-4070-9135-400b81e543ce` |
| Characteristic UUID | `2a0f87c9-7270-4c3e-aaa3-647961dfffa3` |
| Properties | Read, Write (with response); open security, no pairing required |
| Value | 2 bytes, big-endian unsigned integer, `0` to `1023` |
| On disconnect | Firmware resets brightness to `0` |

The firmware decodes writes as `(data[0] << 8) + data[1]`, so payloads must be
big-endian: `1` is `00 01`, `256` is `01 00`, `512` is `02 00`, and `1023` is
`03 FF`.

Every `set_brightness()` performs a GATT write with response and then reads the
characteristic back. A mismatch raises `ProtocolError`.

## Run the tests

```bash
.venv/bin/pip install -e './python[dev]'
.venv/bin/pytest python/tests
```

The tests use a fake BLE transport and do not require the panel.

## Notes toward a Raspberry Pi INDI driver

The Python package is intentionally split into three layers so the protocol and
workflow can be reused when writing the INDI driver:

1. **Protocol** (`protocol.py`): UUIDs, validation, and big-endian
   encode/decode. This is the whole device contract.
2. **Transport/client** (`client.py`): BlueZ/CoreBluetooth discovery, connect,
   read, write, read-back verification, and keeping the link open while lit.
3. **Front end** (`cli.py`): user-facing on/off/status/test commands.

For the INDI driver on Raspberry Pi, the main things to preserve are:

- Keep the BLE connection open for the entire time the flat light should be on;
  closing it (or losing it) turns the light off in firmware. INDI's
  `CONNECT`/`DISCONNECT` should therefore map directly to the BLE link.
- Write exactly two bytes, big-endian, and keep values in `0..1023`.
- Handle reconnects and report an alert/disconnected state if the link drops.
- libindi's `INDI::LightBoxInterface` is a good fit. Initialise it with
  `CAN_DIM` and override `EnableLightBox(bool)` and
  `SetLightBoxBrightness(uint16_t)`, which back the standard
  `FLAT_LIGHT_CONTROL` and `FLAT_LIGHT_INTENSITY` properties. The interface
  initialises intensity to `0..255`, so raise its maximum to `1023` after
  `initProperties()` and keep a cached non-zero level so turning the light back
  on restores the previous brightness. `EnableLightBox(false)` writes `0`.
- Avoid multiple controllers: firmware does not arbitrate between BLE centrals.
- The characteristic is open (no pairing/bonding), so a native BlueZ D-Bus
  implementation in C++ is feasible; alternatively, a small Python helper
  process using this package can sit behind the INDI driver during prototyping.
  Bleak on Linux uses BlueZ over D-Bus and can be exercised on the Pi before
  writing the C++ transport.
