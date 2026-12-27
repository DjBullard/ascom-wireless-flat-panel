"""Async BLE client and device discovery for the wireless flat panel."""

from __future__ import annotations

import asyncio
import time
from dataclasses import dataclass, field
from typing import Any, Callable, Dict, List, Optional

from bleak import BleakClient, BleakError, BleakScanner
from bleak.backends.device import BLEDevice
from bleak.backends.scanner import AdvertisementData

from .protocol import (
    CHARACTERISTIC_UUID,
    DEVICE_NAME,
    SERVICE_UUID,
    decode_brightness,
    encode_brightness,
    validate_brightness,
)


class FlatPanelError(Exception):
    """Base class for errors raised by this package."""


class DeviceNotFoundError(FlatPanelError):
    """No matching flat panel was found while scanning."""


class MultipleDevicesFoundError(FlatPanelError):
    """More than one flat panel is advertising; the caller must choose one."""


class ProtocolError(FlatPanelError):
    """The BLE device returned an unexpected value or payload."""


@dataclass
class DiscoveredDevice:
    """A flat panel found during a BLE scan."""

    address: str
    name: str
    rssi: int
    _ble_device: Optional[BLEDevice] = field(default=None, repr=False, compare=False)

    def to_dict(self) -> Dict[str, Any]:
        return {"address": self.address, "name": self.name, "rssi": self.rssi}


def _matches(device: BLEDevice, advertisement: AdvertisementData) -> bool:
    name = advertisement.local_name or device.name
    if name == DEVICE_NAME:
        return True
    return any(str(uuid).lower() == SERVICE_UUID for uuid in advertisement.service_uuids)


def _new_scanner(callback: Callable[[BLEDevice, AdvertisementData], None]) -> BleakScanner:
    return BleakScanner(detection_callback=callback)


async def discover(
    timeout: float = 6.0,
    *,
    stop_when_found: bool = False,
    identifier: Optional[str] = None,
    scanner_factory: Callable[
        [Callable[[BLEDevice, AdvertisementData], None]], BleakScanner
    ] = _new_scanner,
) -> List[DiscoveredDevice]:
    """Scan for advertising flat panels for up to ``timeout`` seconds.

    Results are deduplicated by address and sorted from strongest to weakest
    RSSI. With ``stop_when_found`` the scan ends shortly after the first match
    (or the first match for ``identifier``), which keeps connections fast.
    On macOS, CoreBluetooth occasionally reports the radio as off for the
    first instant after a new process starts, so scanner creation is retried
    briefly.
    """
    if timeout <= 0:
        raise ValueError("Scan timeout must be greater than zero.")

    found: Dict[str, DiscoveredDevice] = {}
    found_event: Optional[asyncio.Event] = None
    wanted = identifier.strip().lower() if identifier is not None else None

    def on_detection(device: BLEDevice, advertisement: AdvertisementData) -> None:
        if not _matches(device, advertisement):
            return
        name = advertisement.local_name or device.name or DEVICE_NAME
        previous = found.get(device.address)
        rssi = int(advertisement.rssi)
        if previous is None or rssi > previous.rssi:
            found[device.address] = DiscoveredDevice(
                address=device.address,
                name=name,
                rssi=rssi,
                _ble_device=device,
            )
        if found_event is not None:
            if wanted is None or wanted in (device.address.lower(), name.lower()):
                found_event.set()

    scanner: Optional[BleakScanner] = None
    last_error: Optional[Exception] = None
    for attempt in range(3):
        try:
            scanner = scanner_factory(on_detection)
            await scanner.start()
            last_error = None
            break
        except BleakError as exc:
            last_error = exc
            # This is usually the transient macOS CoreBluetooth state race.
            if "turned off" not in str(exc).lower() or attempt == 2:
                raise FlatPanelError(
                    "Could not start Bluetooth scanning: {0}".format(exc)
                ) from exc
            await asyncio.sleep(0.75)
        except Exception as exc:
            raise FlatPanelError(
                "Could not start Bluetooth scanning: {0}".format(exc)
            ) from exc

    if scanner is None or last_error is not None:
        raise FlatPanelError("Could not start Bluetooth scanning.")

    try:
        if stop_when_found:
            found_event = asyncio.Event()
            # The event is created after start(); set it immediately if an
            # advertisement already arrived during scanner startup.
            if found and (
                wanted is None
                or any(
                    wanted in (d.address.lower(), d.name.lower())
                    for d in found.values()
                )
            ):
                found_event.set()
            try:
                await asyncio.wait_for(found_event.wait(), timeout=timeout)
                # Give CoreBluetooth a moment to deliver the scan response name.
                await asyncio.sleep(0.15)
            except asyncio.TimeoutError:
                pass
        else:
            await asyncio.sleep(timeout)
    finally:
        try:
            await scanner.stop()
        except Exception:
            pass

    return sorted(found.values(), key=lambda item: item.rssi, reverse=True)


def _select_from(
    devices: List[DiscoveredDevice], identifier: Optional[str] = None
) -> DiscoveredDevice:
    if not devices:
        raise DeviceNotFoundError(
            "No DarkSkyGeek Calibrator found. Make sure the panel is powered on, "
            "not connected to another computer or phone, and within Bluetooth range."
        )
    if identifier is None:
        if len(devices) > 1:
            listing = ", ".join(
                "{0} ({1}, {2} dBm)".format(d.address, d.name, d.rssi) for d in devices
            )
            raise MultipleDevicesFoundError(
                "Found {0} flat panels: {1}. Pass --device with one of these "
                "addresses, or set FLAT_PANEL_DEVICE.".format(len(devices), listing)
            )
        return devices[0]

    wanted = identifier.strip().lower()
    matches = [
        d for d in devices if d.address.lower() == wanted or d.name.lower() == wanted
    ]
    if not matches:
        listing = ", ".join("{0} ({1})".format(d.address, d.name) for d in devices)
        raise DeviceNotFoundError(
            "Flat panel {0!r} was not found. Advertising devices: {1}.".format(
                identifier, listing or "none"
            )
        )
    return sorted(matches, key=lambda item: item.rssi, reverse=True)[0]


async def select_device(
    identifier: Optional[str] = None, timeout: float = 6.0
) -> DiscoveredDevice:
    """Scan and return the single matching panel (or the one named by identifier)."""
    devices = await discover(
        timeout=timeout, stop_when_found=True, identifier=identifier
    )
    return _select_from(devices, identifier)


class FlatPanelClient:
    """Async BLE connection to one wireless flat panel.

    Usage::

        async with FlatPanelClient() as panel:
            await panel.set_brightness(256)
            print(await panel.get_brightness())
    """

    def __init__(
        self,
        device: Optional[str] = None,
        *,
        connect_timeout: float = 20.0,
        scan_timeout: float = 6.0,
        command_timeout: float = 10.0,
    ) -> None:
        self.device = device
        self.connect_timeout = connect_timeout
        self.scan_timeout = scan_timeout
        self.command_timeout = command_timeout
        self.address: Optional[str] = None
        self.name: Optional[str] = None
        self._client: Optional[BleakClient] = None

    @property
    def connected(self) -> bool:
        return self._client is not None and bool(self._client.is_connected)

    async def __aenter__(self) -> "FlatPanelClient":
        await self.connect()
        return self

    async def __aexit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        await self.disconnect()

    async def connect(self) -> "FlatPanelClient":
        """Discover (if needed), connect, and verify the GATT characteristic."""
        if self.connected:
            return self
        if self._client is not None:
            await self.disconnect()

        try:
            target = await select_device(self.device, timeout=self.scan_timeout)
        except FlatPanelError:
            raise
        except Exception as exc:
            raise FlatPanelError(
                "Bluetooth scan failed while looking for the flat panel: {0}".format(exc)
            ) from exc

        self.address = target.address
        self.name = target.name
        ble_device = target._ble_device or target.address

        client = BleakClient(ble_device, timeout=self.connect_timeout)
        try:
            await client.connect()
            characteristic_found = False
            for service in client.services:
                for characteristic in service.characteristics:
                    if characteristic.uuid.lower() == CHARACTERISTIC_UUID:
                        characteristic_found = True
                        break
                if characteristic_found:
                    break
            if not characteristic_found:
                raise ProtocolError(
                    "Connected, but characteristic {0} was not found on {1}.".format(
                        CHARACTERISTIC_UUID, target.address
                    )
                )
            self._client = client
            # Reading once validates the characteristic and syncs the real state.
            await self.get_brightness()
        except FlatPanelError:
            self._client = None
            await self._safe_disconnect(client)
            raise
        except Exception as exc:
            self._client = None
            await self._safe_disconnect(client)
            raise FlatPanelError(
                "Could not connect to flat panel {0} ({1}): {2}".format(
                    target.address, target.name, exc
                )
            ) from exc
        return self

    async def disconnect(self) -> None:
        """Disconnect from the device, if connected."""
        client = self._client
        self._client = None
        if client is not None:
            await self._safe_disconnect(client)

    @staticmethod
    async def _safe_disconnect(client: BleakClient) -> None:
        try:
            if client.is_connected:
                await client.disconnect()
        except Exception:
            pass

    def _require_client(self) -> BleakClient:
        if not self.connected or self._client is None:
            raise FlatPanelError("The flat panel is not connected.")
        return self._client

    async def get_brightness(self) -> int:
        """Read the current brightness (0..1023) from the panel."""
        client = self._require_client()
        try:
            data = await asyncio.wait_for(
                client.read_gatt_char(CHARACTERISTIC_UUID),
                timeout=self.command_timeout,
            )
        except asyncio.TimeoutError as exc:
            raise FlatPanelError("Timed out reading brightness from the flat panel.") from exc
        except Exception as exc:
            raise FlatPanelError(
                "Could not read brightness from the flat panel: {0}".format(exc)
            ) from exc
        try:
            return decode_brightness(bytes(data))
        except ValueError as exc:
            raise ProtocolError(str(exc)) from exc

    async def set_brightness(self, value: int) -> int:
        """Set brightness (0..1023), wait for the write, and verify read-back.

        Returns the value read back from the device. Raises ProtocolError if
        the read-back does not match the requested value.
        """
        try:
            payload = encode_brightness(value)
        except ValueError as exc:
            raise ValueError(str(exc)) from exc
        wanted = validate_brightness(value)
        client = self._require_client()
        try:
            await asyncio.wait_for(
                client.write_gatt_char(CHARACTERISTIC_UUID, payload, response=True),
                timeout=self.command_timeout,
            )
        except asyncio.TimeoutError as exc:
            raise FlatPanelError("Timed out writing brightness to the flat panel.") from exc
        except Exception as exc:
            raise FlatPanelError(
                "Could not write brightness to the flat panel: {0}".format(exc)
            ) from exc

        actual = await self.get_brightness()
        if actual != wanted:
            raise ProtocolError(
                "Flat panel read back brightness {0}, expected {1}.".format(actual, wanted)
            )
        return actual

    async def on(self, brightness: int) -> int:
        """Turn the panel on at the given brightness (0..1023)."""
        return await self.set_brightness(brightness)

    async def off(self) -> int:
        """Turn the panel off."""
        return await self.set_brightness(0)


async def run_sweep(
    client: FlatPanelClient, levels: List[int], dwell: float = 0.5
) -> List[Dict[str, Any]]:
    """Write each brightness level, dwell, read it back, and always finish off."""
    for level in levels:
        validate_brightness(level)
    if dwell < 0:
        raise ValueError("Dwell time cannot be negative.")

    results: List[Dict[str, Any]] = []
    try:
        for level in levels:
            written = await client.set_brightness(level)
            await asyncio.sleep(dwell)
            readback = await client.get_brightness()
            results.append(
                {
                    "requested": level,
                    "written": written,
                    "readback": readback,
                    "ok": written == level and readback == level,
                }
            )
    finally:
        # Leave the panel dark, including when a write or read fails midway.
        try:
            await client.set_brightness(0)
        except Exception:
            pass
    return results
