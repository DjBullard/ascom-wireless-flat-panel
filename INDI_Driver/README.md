# INDI Driver for the DarkSkyGeek Wireless Flat Panel

An INDI driver (Linux / BlueZ) for the wireless flat panel. It speaks directly
to the panel's BLE GATT service over the BlueZ D-Bus API, so no `gatttool` or
other helper binaries are needed — only a running `bluetoothd`.

- Driver executable: `indi_darkskygeek_flatpanel`
- INDI device name: `DarkSkyGeek Wireless Flat Panel`
- Interfaces: `LIGHTBOX_INTERFACE | AUX_INTERFACE`
- Driver version: `1.2`

## Protocol

From `Arduino_Firmware/Arduino_Firmware.ino`:

| Item | Value |
| --- | --- |
| Service UUID | `0d389e0f-25dc-4070-9135-400b81e543ce` |
| Characteristic UUID | `2a0f87c9-7270-4c3e-aaa3-647961dfffa3` |
| Payload | 2-byte unsigned brightness, `0` (off) .. `1023` (max) |

### Byte order note

The stock firmware decodes the write callback as big-endian:

```cpp
uint16_t value = (data[0] << 8) + data[1];
```

The original ASCOM driver writes `UInt16` little-endian. This driver therefore
defaults to **big-endian** (correct for stock firmware: 300 -> `01 2C`). If you
patch the firmware (or use a different firmware) to decode little-endian, flip
the `BYTE_ORDER` switch in the INDI driver to `LITTLE_ENDIAN`.

## Build (Linux)

Tested against INDI 1.9.9 and INDI 2.2.6.

Dependencies (Debian/Ubuntu/Raspberry Pi OS):

```bash
sudo apt install build-essential cmake pkg-config libindi-dev libglib2.0-dev
```

Build and install:

```bash
cmake -S INDI_Driver -B INDI_Driver/build -DCMAKE_BUILD_TYPE=Release
cmake --build INDI_Driver/build -j
sudo cmake --install INDI_Driver/build          # installs to /usr/local/bin
# or: sudo cmake --install INDI_Driver/build --prefix /usr
```

If you want the driver in the standard `/usr/bin` location used by many INDI
clients:

```bash
cmake -S INDI_Driver -B INDI_Driver/build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX=/usr
cmake --build INDI_Driver/build -j
sudo cmake --install INDI_Driver/build
```

### One-command Pi install / upgrade

`INDI_Driver/install.sh` builds, runs the C++ state tests, installs to
`/usr/bin`, merges the `flatpanel` entry into Pi'n'Stars'
`~/Documents/INDI/3rdparty.json` (with a timestamped backup, preserving all
existing entries), and leaves `pins.service` untouched unless `--restart-pins`
is passed:

```bash
./INDI_Driver/install.sh --install-deps                  # first time on a fresh Pi
./INDI_Driver/install.sh --restart-pins                  # upgrade and restart Pi'n'Stars
./INDI_Driver/install.sh                                # upgrade; restart PINS yourself later
```

### State tests

```bash
cmake -S INDI_Driver -B INDI_Driver/build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build INDI_Driver/build -j
ctest --test-dir INDI_Driver/build --output-on-failure
```

The C++ tests exercise `FlatPanelState` (on/off, zero brightness, last non-zero
restore, reconnect targets) without INDI or Bluetooth dependencies. The
`install.sh` script runs them before installing.

## Running

Standalone:

```bash
indiserver indi_darkskygeek_flatpanel
```

Then connect your INDI client (Ekos/KStars, etc.) to `localhost:7624` and
select **DarkSkyGeek Wireless Flat Panel**. If your client only lists bundled
drivers, start `indiserver` manually as above (or add the executable to your
client's driver list / `drivers.xml`).

## INDI properties

Standard LightBox properties (in the `Main Control` tab when connected):

- `FLAT_LIGHT_CONTROL` — `FLAT_LIGHT_ON` / `FLAT_LIGHT_OFF`
- `FLAT_LIGHT_INTENSITY` — brightness `0..1023`

Driver options:

- `CONNECTION_MODE` (`Connection` tab) — `CONNECTION_SERIAL`. INDI defines this
  mode as covering regular serial and Bluetooth connections; N.I.N.A. and
  Pi'n'Stars' generic INDI client select it automatically before connecting.
  The transport remains BlueZ GATT over D-Bus.
- `DEVICE_AUTO_SEARCH` (`Connection` tab) — enabled by default. This is the
  standard serial-plugin property that N.I.N.A./Pi'n'Stars enable during
  pre-connect; here it means auto-discover the first panel when `BLE_ADDRESS`
  is empty. If disabled, `BLE_ADDRESS` must be set.
- `BLE_STATUS` (`Connection` tab, read-only) — human-readable link state:
  `Disconnected`, `Connecting...`, `Connected <address>`,
  `Reconnecting...`, `Reconnecting: <last error>`, or `Error: <reason>`.
- `BLE_ADDRESS` (`Connection` tab) — optional Bluetooth MAC address of the panel
  (e.g. `AA:BB:CC:DD:EE:FF`). Leave empty to auto-discover the first device
  advertising the flat panel service UUID. Find the address with:
  ```bash
  bluetoothctl scan on
  # or: python3 python/flatpanel.py scan
  ```
  The value is saved in the driver configuration.
- `BYTE_ORDER` (`Options` tab) — `BIG_ENDIAN` (default) or `LITTLE_ENDIAN`.
  Changing it takes effect on the next brightness command.
- `LAST_BRIGHTNESS` (`Options` tab) — driver-maintained, persisted last
  non-zero brightness (default `512`). It is restored after a reconnect and
  used when `FLAT_LIGHT_ON` is requested while intensity is `0`.

## Behaviour (v1.1)

- **Verified writes:** every brightness write is followed by a GATT read-back
  and compared with the requested value. A mismatch or read failure is logged
  and the INDI property is marked `ALERT`/reverted instead of reporting success.
- On connect, the driver writes `0` (off) and verifies it, starting from a
  known state.
- `FLAT_LIGHT_INTENSITY` set while OFF is remembered for the next ON and does
  not light the panel. Setting a non-zero value while OFF updates
  `LAST_BRIGHTNESS`.
- Setting `FLAT_LIGHT_INTENSITY` to `0` while ON writes/verifies `0` and marks
  `FLAT_LIGHT_CONTROL` OFF. `LAST_BRIGHTNESS` is kept, so a later ON restores
  the last non-zero brightness.
- ON requested while intensity is `0` restores `LAST_BRIGHTNESS`, updates the
  intensity property, writes it, and verifies read-back.
- Switching off writes/verifies `0` and keeps the desired intensity for the next
  ON. Switching on writes/verifies the desired intensity.
- **Automatic reconnect:** while INDI stays connected, the driver polls the
  BlueZ `Device1.Connected` property once per polling period. If the BLE link
  drops, it logs a warning, sets `FLAT_LIGHT_CONTROL` to `BUSY`, and a worker
  thread retries with backoff (1s, 2s, 4s, capped at 5s). On reconnect it
  restores the previous state — cached brightness if the light was ON, `0` if
  it was OFF — verifies it by read-back, and returns the properties to `OK`.
  For the firmware this means a brief darkness during the drop (it resets to 0
  on disconnect), followed by automatic restoration.
- Explicit INDI `DISCONNECT` stops the reconnect worker immediately and closes
  the BLE link; no reconnect is attempted afterward. If a reconnect attempt is
  in progress, DISCONNECT returns right away instead of waiting for the worker:
  it cancels the worker in the background, bumps a reconnect generation so the
  worker cannot publish stale success, and the worker closes the BLE link before
  exiting. The next `connectDevice()` or driver shutdown joins the old worker.
- Client commands issued while reconnecting fail cleanly with `ALERT` instead of
  blocking the INDI main loop. Brightness is clamped to `0..1023`.
- `BLE_STATUS` is updated on the INDI main thread from connection events,
  reconnect retries (including the last BlueZ error), and final state.
- `LAST_BRIGHTNESS`, `BLE_ADDRESS`, `DEVICE_AUTO_SEARCH`, and `BYTE_ORDER` are
  loaded from and saved to the driver config file.

## Troubleshooting

- **"No Bluetooth adapter found via BlueZ"** — make sure `bluetoothd` is
  running (`systemctl status bluetooth`) and the user running `indiserver` has
  permission to use Bluetooth (usually `sudo usermod -aG bluetooth $USER`, then
  log out/in; on some systems running as root or adding a D-Bus policy rule is
  needed).
- **Panel not found while scanning** — verify the panel is powered on, in
  range, and not connected to another host (e.g. a phone or N.I.N.A. PC). A
  connected panel stops advertising. Enter its MAC in `BLE_ADDRESS` if discovery
  is unreliable.
- **Very bright / wrong brightness for every value** — check `BYTE_ORDER`. On
  stock firmware it must be `BIG_ENDIAN`; if left on `LITTLE_ENDIAN`, values
  above 3 decode as huge numbers and saturate.
- **`Failed to connect`** — try `bluetoothctl` to confirm the adapter can
  connect to the device, and make sure no other host holds the BLE connection.
