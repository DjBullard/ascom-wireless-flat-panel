# INDI Driver Plan (Raspberry Pi)

## Goal

Build an INDI driver for the DarkSkyGeek wireless flat panel that runs on a
Raspberry Pi, controls the panel over Bluetooth LE through BlueZ, keeps the
link alive while the light is on, and behaves correctly when the link drops.

The Python package in [`python/`](python/) is the working reference
implementation and the hardware bring-up tool. The INDI driver should preserve
its protocol and reconnect behavior, not re-invent them.

## What the hardware requires

These are fixed by `Arduino_Firmware/Arduino_Firmware.ino`:

- Advertised name: `DarkSkyGeek Calibrator`
- Service UUID: `0d389e0f-25dc-4070-9135-400b81e543ce`
- Characteristic UUID: `2a0f87c9-7270-4c3e-aaa3-647961dfffa3`
- Characteristic: read + write with response, open security (no pairing)
- Payload: exactly 2 bytes, big-endian unsigned, `0..1023`
- **On BLE disconnect, firmware writes 0 and turns the LEDs off.**
- The firmware has no separate on/off register: brightness 0 is off.
- There is no arbitration between BLE centrals. Do not run the Python tool
  and the INDI driver against the panel at the same time.

Consequences for the driver:

1. INDI `CONNECT` must mean "BLE link is open and GATT is resolved". Keep the
   link open for the whole time the driver is connected, not only during a
   write.
2. The driver must keep a software copy of the desired state (`on/off` and
   brightness). Hardware cannot report the switch state, and after a reconnect
   the hardware is dark until the driver writes the brightness again.
3. If the link drops while the light was on, automatically reconnect, restore
   the brightness, verify read-back, and update INDI properties/logs.
4. Keep `0..1023` everywhere. Do not accidentally expose the 0..255 default
   from `LightBoxInterface`.

## Recommended architecture

Two layers, native C++ for production:

```text
KStars/Ekos or INDI client
          |
       indiserver
          |
indi_darkskygeek_flatpanel
  |-- FlatPanelDevice   : INDI::DefaultDevice + INDI::LightBoxInterface
  |-- LightBoxState     : desired on/off + brightness, last non-zero value
  `-- BleTransport      : interface (fake in tests, BlueZ GDBus on the Pi)
          |
     BlueZ over system D-Bus -> hci0 -> panel
```

### Why native BlueZ instead of a Python sidecar

A Python helper behind the driver would be quicker to prototype, but native
C++ with GDBus (`gio-2.0`) is the better long-term fit:

- No Python virtualenv/runtime dependency for an INDI driver.
- Same process, one build, one install.
- No extra IPC protocol or orphaned helper processes to manage.
- BlueZ's D-Bus API is small for this device: scan, connect, resolve GATT
  paths, read two bytes, write two bytes, disconnect.

Still validate the Python package on the Pi first. It proves BlueZ scanning,
permissions, GATT paths, and reconnect behavior before any C++ is written.

## INDI interface and property behavior

Use `INDI::LightBoxInterface` with `CAN_DIM` and set
`LIGHTBOX_INTERFACE` as the driver interface. Do not implement a dust cap:
this panel has no cover.

| INDI property / hook | Driver behavior |
| --- | --- |
| `CONNECTION` / `Connect()` | Scan (unless saved address is used), connect BLE, wait for `ServicesResolved`, resolve characteristic, read initial value. |
| `DISCONNECT` / `Disconnect()` | Best-effort write `0`, close BLE, stop any reconnect loop. |
| `FLAT_LIGHT_CONTROL` / `EnableLightBox(bool)` | ON writes the current non-zero brightness and verifies read-back; OFF writes `0`. If the link is currently down, fail the request / mark ALERT rather than pretending success. |
| `FLAT_LIGHT_INTENSITY` / `SetLightBoxBrightness(uint16_t)` | Range `0..1023`, step 1. While light is ON, write immediately and verify. While OFF, update the cached value without lighting the panel. |
| `saveConfigItems()` | Save dimmer value, last non-zero brightness, and selected device address/name. |
| `updateProperties()` | Define light properties only when connected; delete them on disconnect. |
| `TimerHit()` | Poll worker-thread state and update BLE status, switch/intensity state, and alerts. |

### Intensity edge cases

The hardware has only one brightness register, so define the software state
carefully and keep it consistent:

- If the user sets a non-zero intensity while OFF, save it but do not write it
  to the panel. When ON is requested, write that intensity.
- If ON is requested while intensity is 0, restore the saved last non-zero
  brightness (default: 512, or a sensible saved value), update the intensity
  property, and write it.
- If intensity is changed to 0 while ON, write 0 and mark the switch OFF.
- Every write is followed by a read and checked. A mismatch is an alert, not a
  silent success.
- Persist the last non-zero value so reconnecting or restarting restores what
  the user expects.

The exact order Ekos uses for intensity versus on/off must be checked on the
Pi. Handle both orders (intensity then ON, ON then intensity) so either works.

## Device selection

Default to auto-selecting the first advertising `DarkSkyGeek Calibrator`
(match by advertised name or service UUID). For multiple panels, add a
configuration property (text) for BLE address; blank means auto.

Suggested custom properties:

- `BLE_DEVICE_ADDRESS` (text, saved): optional address; blank = auto-select.
- `BLE_STATUS` (light or text): Disconnected / Scanning / Connecting /
  Connected / Reconnecting / Error, plus the selected address and RSSI in the
  log for diagnostics.

Keep it minimal. Do not add scan buttons until needed; auto-scan on `Connect()`
is the normal workflow. If scanning finds multiple panels and no address is
configured, fail with a clear log message listing the addresses rather than
silently choosing one.

## BlueZ transport details

Use GIO GDBus on the system bus (`G_BUS_TYPE_SYSTEM`, service `org.bluez`).
Do not shell out to `bluetoothctl` or depend on `bleak` in the final driver.

1. **Adapter**: find `org.bluez.Adapter1` under `/org/bluez` (default
   `/org/bluez/hci0`), via `GetManagedObjects` on `/`.
2. **Discovery**: set filter (`Transport: "le"`, `DuplicateData` as needed),
   call `StartDiscovery`, listen for `InterfacesAdded` on
   `org.freedesktop.DBus.ObjectManager`. Match `org.bluez.Device1.Name` or a
   configured address. Stop discovery after selecting the device. Treat
   `org.bluez.Error.InProgress` as "someone else is already discovering" and
   handle/retry instead of crashing.
3. **Connect**: call `org.bluez.Device1.Connect` on
   `/org/bluez/hci0/dev_XX_XX_XX_XX_XX_XX`, then wait (bounded timeout) for
   `Connected == true` and `ServicesResolved == true`. No `Pair()` is needed.
4. **Resolve GATT**: call `GetManagedObjects` and find the
   `org.bluez.GattCharacteristic1` object whose `UUID` matches the
   characteristic UUID and which is under the selected device's path. Do not
   hard-code `service0013/char0014`; BlueZ numbering varies.
5. **Read**: `org.bluez.GattCharacteristic1.ReadValue({})` returns `ay`.
   Require exactly two bytes and decode big-endian.
6. **Write**: `WriteValue([hi, lo], {"type": "request"})`. Use `"request"`
   (write with response); the firmware characteristic is not write-without-
   response. Then call `ReadValue` again and verify the value.
7. **Disconnect**: best-effort write `[0, 0]`, call `Device1.Disconnect`, drop
   proxies. Always do this on INDI disconnect and shutdown.

### Threading and state machine

Do not block INDI's main loop with scans, connects, or GATT timeouts.

- One worker thread owns the GDBus connection and all BLE calls.
- Main thread (`Connect`, `Disconnect`, `EnableLightBox`,
  `SetLightBoxBrightness`, `TimerHit`) sends commands through a small mutex +
  condition-variable queue and reads state snapshots.
- Connection state machine:
  `Disconnected -> Scanning -> Connecting -> ResolvingGatt -> Connected`,
  plus `Reconnecting` after an unexpected link loss.
- On a write, wait for the result with a bounded timeout (for example 5 s).
  Do not hold the INDI main lock while waiting on Bluetooth.
- Poll `Device1.Connected` periodically (for example every 1–2 s) or subscribe
  to `PropertiesChanged` to detect link loss promptly.
- On unexpected loss while INDI is connected: stay logically connected from
  INDI's point of view, set BLE status ALERT/log a warning, and reconnect with
  capped backoff (for example 1, 2, 4, 5, 5... seconds). After reconnect,
  restore the cached light state if it was ON and verify read-back.
- On explicit INDI disconnect: stop reconnect attempts immediately and do a
  best-effort zero write before closing the link.
- Writes while reconnecting fail cleanly (return false / alert) rather than
  waiting indefinitely for the link.

Useful logs: selected address/name/RSSI, each state transition, every
brightness write/read-back, reconnect attempts and reasons. Never log a
success before read-back has verified it.

## Suggested source layout

```text
indi/
  CMakeLists.txt
  config.h.cmake
  indi_darkskygeek_flatpanel.xml.cmake
  src/
    indi_darkskygeek_flatpanel.h
    indi_darkskygeek_flatpanel.cpp   # INDI device + LightBoxInterface
    lightbox_state.h
    lightbox_state.cpp               # pure desired-state logic, unit-testable
    ble_transport.h                  # abstract transport + result types
    bluez_transport.h
    bluez_transport.cpp              # GDBus implementation (Linux only)
    main.cpp
  test/
    fake_ble_transport.h
    test_lightbox_state.cpp
    test_device_flow.cpp
```

Target standalone first; once stable, structure it for upstream contribution
to INDI (or a third-party driver repository). Executable name:
`indi_darkskygeek_flatpanel`; device name: `DarkSkyGeek Flat Panel`; XML group:
`Auxiliary`.

### INDI build/API notes

- Target libindi 2.x, where `LightBoxInterface` uses
  `LI::initProperties(group, CAN_DIM)` / `LI::updateProperties()` and
  `LI::processSwitch()` / `LI::processNumber()`. Current master also has the
  `FLAT_LIGHT_CONTROL` and `FLAT_LIGHT_INTENSITY` property names.
- Raspberry Pi OS's packaged libindi may be older than the current interface.
  Check `pkg-config --modversion libindi` on the Pi first; use the INDI PPA or
  build libindi from source if the package does not match. Older 1.9.x APIs
  (`initLightBoxProperties`, constructor differences) are not drop-in
  compatible, so pin the API in the build check.
- Build dependencies on the Pi: `libindi-dev`, `libglib2.0-dev`, `cmake`,
  `g++`, `pkg-config`; runtime: `bluez`, `dbus`, `indi-bin`.
- Install executable to `bin` and driver XML to `${INDI_DATA_DIR}`. Test
  standalone with `indiserver -vv ./indi_darkskygeek_flatpanel` before relying
  on Ekos profile discovery.
- Run `indiserver` as a user that can talk to BlueZ on the system bus (normally
  the desktop user; avoid requiring root if possible). Verify with
  `busctl tree org.bluez` and `bluetoothctl` first.

## Milestones

1. **Pi bring-up with Python** (before C++)
   - Install the Python package on the Pi, run `flatpanel scan`, `on`, `off`,
     `test`, and the reconnect hold.
   - Confirm BlueZ exposes the characteristic and the Pi's Bluetooth range at
     the telescope. Note any adapter/Wi-Fi coexistence issues.
2. **Pure state logic + tests**
   - Implement `LightBoxState` (desired on/off, intensity, last non-zero,
     restore after reconnect) against a fake transport.
   - Test all edge cases: on at 0, intensity while off, intensity to 0 while
     on, link drop while on, reconnect with restore, explicit disconnect.
3. **BlueZ transport**
   - Implement scan/adapter selection, connect + GATT resolve, read/write/
     read-back, disconnect, and link-loss detection.
   - Validate with a small standalone C++ test binary or the driver itself.
4. **INDI driver shell**
   - Inherit `DefaultDevice` + `LightBoxInterface`, expose the standard
     properties with range 0..1023, wire connect/disconnect and worker thread.
   - Test with `indiserver -vv`, `indi_getprop`, `indi_setprop`.
5. **Hardware + Ekos validation**
   - Run the scenario matrix below on the Pi against the real panel.
   - Test from Ekos/KStars Flat Panel / capture module, including saved config.
6. **Hardening and packaging**
   - Soak test, document install/run, add udev/group notes, then package or
     propose upstream.

## Test matrix for the Pi

Python reference (Mac already verified scan, on/off, read-back at
`0, 1, 64, 256, 512, 1023`, and Ctrl+C cleanup; the only caveat observed is
that a long hold can lose the BLE link, which the reconnect logic is meant to
handle):

- `scan` sees the panel; auto-select and explicit address both work.
- `on 1000 --seconds 30` holds and releases cleanly; status returns off after.
- Link drop test: walk out of range or power-cycle the panel while ON.
  Verify reconnect, restored brightness (e.g. 1000), and read-back; verify
  Ctrl+C during reconnect still exits and leaves the panel off.
- Multiple panels: with two advertising, auto-select fails clearly; configured
  address selects the right one.

INDI driver:

- `CONNECT` -> properties appear; `DISCONNECT` -> properties removed, panel off.
- Set intensity while OFF (no light), then ON (light at saved value).
- Change intensity while ON; read-back matches at 1, 64, 256, 512, 1023.
- ON while intensity is 0 restores the saved non-zero value.
- Set intensity to 0 while ON -> panel off, switch reflects OFF.
- Range loss while ON -> BLE status ALERT, reconnect, brightness restored.
- Range loss while OFF -> reconnect, panel stays off.
- Panel power-cycle while connected -> reconnects when it advertises again.
- Explicit disconnect during reconnect -> no further reconnect attempts.
- Restart driver -> saved intensity/address are restored; panel is off until
  connected and ON is requested.
- Soak: 30–60 minutes ON with periodic writes, count drops and reconnects,
  watch RSS/fd growth.
- Ekos/KStars: driver is selectable, Flat Panel controls work, and a flats
  sequence can set brightness and toggle the light.

## Risks / things to verify on the Pi

- **Link stability**: a long Bluetooth hold has dropped at least once during
  Mac testing at high brightness. Auto-reconnect and restore are therefore
  required, not optional. Also check Pi power/Bluetooth range and whether
  high LED current causes battery brownouts.
- **BlueZ version differences**: D-Bus object layout and `InterfacesAdded`
  details vary slightly across BlueZ releases; always resolve the
  characteristic dynamically and test on the actual Pi image.
- **libindi version differences**: the lightbox interface API changed between
  1.9 and 2.x; pin the target and verify headers on the Pi.
- **Bluetooth permission/polkit**: non-root access to BlueZ must work for the
  user running `indiserver`; AppArmor/polkit can interfere.
- **Shared adapter**: onboard Pi Bluetooth is shared with Wi-Fi; test range
  and consider a USB BLE dongle if the panel is far from the Pi.
- **No multi-central arbitration**: the driver cannot stop another phone or
  the Python tool from writing to the panel. Document this and keep the
  Python tool disconnected in normal use.
