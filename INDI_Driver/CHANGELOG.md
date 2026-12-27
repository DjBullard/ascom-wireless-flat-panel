# Changelog

## 1.2

Rollout/hardening release; validated on the development Pi (`.121`).

### Added

- `BLE_STATUS` read-only text property (`STATUS`) in the Connection tab:
  `Disconnected`, `Connecting...`, `Connected <address>`,
  `Reconnecting...`, `Reconnecting: <last error>`, or `Error: <reason>`.
- `FlatPanelState` (`flatpanel_state.h/.cpp`): pure desired-state logic used by
  the driver (on/off, brightness, last non-zero, reconnect target/restore) with
  a standalone C++ unit-test executable (`tests/test_flatpanel_state.cpp`),
  registered with CTest.
- `INDI_Driver/install.sh`: configure, build, run CTest, install to `/usr/bin`,
  merge the PINS `flatpanel` registry entry with backup (preserving other
  entries), and optionally `--install-deps` / `--restart-pins`. It never
  restarts `pins.service` unless `--restart-pins` is passed.

### Changed / fixed

- INDI DISCONNECT during an active reconnect no longer waits for the worker's
  in-flight BlueZ call. It sets the stop flag, bumps `m_reconnectGeneration`,
  marks the status Disconnected, and returns immediately; the worker notices
  the stop flag, closes any BLE link it opened, and exits without publishing
  success. `connectDevice()` and the destructor join an old worker before
  starting a new connection/thread.
- Worker completion flags are generation-checked, so a cancelled reconnect
  cannot later overwrite state or refresh properties.
- Reconnect worker no longer touches `FlatPanelState`; the INDI main thread
  commits the restore after the worker's read-back-verified success.
- Version bumped to `1.2`.

### Validation on `.121` (real panel, INDI 2.2.6, BlueZ)

- CTest: `flatpanel_state` passed (all checks).
- Explicit `BLE_ADDRESS` path with `DEVICE_AUTO_SEARCH=Disabled`: connected to
  `E2:02:A5:1C:47:27`, status `Connected E2:02:A5:1C:47:27`, ON wrote/verified
  300, OFF wrote/verified 0, disconnect reported `Disconnected`.
- Invalid explicit address: connect failed after scan and `BLE_STATUS` reported
  `Error: Bluetooth device 11:22:33:44:55:66 was not found while scanning.`
- Forced adapter loss (`rfkill block bluetooth`) while ON: `BLE_STATUS` showed
  `Reconnecting: Failed to connect ... Input/output error` while
  `CONNECTION.CONNECT` stayed On. INDI `DISCONNECT` completed in ~3 ms while the
  reconnect worker was active; properties showed Disconnected; after unblocking
  Bluetooth no further reconnect occurred.
- Normal forced link drop after the refactor: detected, reconnected in ~1 s,
  restored 300 with read-back verification, status returned to `Connected ...`.
- User power-cycle check on 1.1: cutting and restoring panel power caused the
  driver to reconnect and turn the light back on.

## 1.1

Hardening release; v1.0 stays on the production controller (`.21`) until 1.1 is
validated on the development Pi (`.121`).

### Added

- GATT read-back verification after every brightness write (`applyOutput`).
  A failed read or a value mismatch is logged and reported as `ALERT`/reverted
  instead of silently succeeding.
- Automatic BLE reconnect while the INDI connection stays open:
  - `TimerHit()` polls BlueZ's `Device1.Connected` property once per polling
    period.
  - On link loss a worker thread retries with backoff (1, 2, 4, then 5 s).
  - After reconnect the cached state is restored and verified: cached
    brightness with light ON, or `0` with light OFF.
  - INDI properties are updated on the main thread after the worker finishes;
    `FLAT_LIGHT_CONTROL` is `BUSY` while reconnecting and returns to `OK` after
    a successful restore.
  - Client light/brightness commands fail cleanly while reconnecting or while
    the BLE mutex is busy, so the INDI main loop is never stalled by reconnects.
- `LAST_BRIGHTNESS` (`Options`, default `512`, persisted) tracks the last
  non-zero brightness.

### Changed / fixed

- `FLAT_LIGHT_INTENSITY = 0` while ON now writes/verifies `0` and marks
  `FLAT_LIGHT_CONTROL` OFF instead of leaving the switch showing ON with the
  panel dark.
- `FLAT_LIGHT_ON` while intensity is `0` restores `LAST_BRIGHTNESS`, updates
  `FLAT_LIGHT_INTENSITY`, and verifies the write.
- Setting a non-zero intensity while OFF updates `LAST_BRIGHTNESS` without
  lighting the panel.
- Configuration is loaded for `BLE_ADDRESS`, `DEVICE_AUTO_SEARCH`,
  `BYTE_ORDER`, and `LAST_BRIGHTNESS`; `LAST_BRIGHTNESS` is saved with the
  driver configuration. (`LAST_BRIGHTNESS` is `IP_RW` because libindi's config
  loader skips `IP_RO` properties; client writes to it are not handled.)
- Explicit INDI `DISCONNECT` stops/joins the reconnect worker and closes the BLE
  link with no further reconnect attempts.
- Driver version bumped to `1.1`.

### Hardware validation on `.121` (Raspberry Pi, INDI 2.2.6, BlueZ, real panel)

- Brightness writes at 256 and 512 while ON verified by hardware GATT read.
- Setting 256 while OFF: panel stayed at 0; ON produced 256.
- Setting 0 while ON: switch became OFF, hardware 0, `LAST_BRIGHTNESS=512`;
  subsequent ON restored 512 and read-back confirmed it.
- Persistence: saved `LAST_BRIGHTNESS=333`; after driver/indiserver restart it
  loaded as 333 and ON produced 333.
- Link loss while ON at 512: BlueZ disconnect detected, logged, reconnected,
  restored 512, verified; INDI connection and switch remained ON.
- Link loss while OFF: two reconnect attempts failed with
  `le-connection-abort-by-local`; third succeeded, restored 0, light stayed OFF.
- Explicit INDI DISCONNECT while ON: worker stopped, BLE disconnected, no
  reconnect.
- Pi'n'Stars UI: v1.1 connected and displayed; light toggle ON set 1023,
  verified by hardware read; forced link drop recovered automatically and
  UI still showed On/1023; toggle OFF produced verified 0.

## 1.0

First working release.

- Native BlueZ GDBus transport, auto-discovery or `BLE_ADDRESS`, big-endian
  payload.
- Standard LightBox properties `FLAT_LIGHT_CONTROL` and
  `FLAT_LIGHT_INTENSITY` (`0..1023`).
- `CONNECTION_MODE.CONNECTION_SERIAL` and `DEVICE_AUTO_SEARCH` so
  N.I.N.A./Pi'n'Stars can connect without extra configuration.
- Installed and validated on `.21` and `.121` with Pi'n'Stars.
