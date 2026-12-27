import asyncio
from types import SimpleNamespace

import pytest
from bleak import BleakError

import flatpanel.client as client_module
from flatpanel.client import (
    DeviceNotFoundError,
    DiscoveredDevice,
    FlatPanelClient,
    FlatPanelError,
    MultipleDevicesFoundError,
    ProtocolError,
    _select_from,
    discover,
    run_sweep,
)
from flatpanel.protocol import CHARACTERISTIC_UUID, SERVICE_UUID


class FakeCharacteristic:
    def __init__(self, uuid):
        self.uuid = uuid


class FakeService:
    def __init__(self, uuid):
        self.uuid = uuid
        self.characteristics = [FakeCharacteristic(CHARACTERISTIC_UUID)]


class FakeBleakClient:
    def __init__(self, device, timeout=10.0):
        self.device = device
        self.timeout = timeout
        self.is_connected = False
        self.value = 0
        self.services = [FakeService(SERVICE_UUID)]
        self.writes = []
        self.fail_connect = False
        self.fail_read = False
        self.fail_write = False
        self.corrupt_readback = False
        self.corrupt_length = False
        self.disconnect_count = 0

    async def connect(self):
        if self.fail_connect:
            raise BleakError("connection failed")
        self.is_connected = True

    async def disconnect(self):
        self.disconnect_count += 1
        self.is_connected = False

    async def read_gatt_char(self, uuid):
        assert uuid == CHARACTERISTIC_UUID
        if self.fail_read:
            raise BleakError("read failed")
        if self.corrupt_length:
            return bytearray(b"\x00")
        return bytearray(self.value.to_bytes(2, "big"))

    async def write_gatt_char(self, uuid, data, response=False):
        assert uuid == CHARACTERISTIC_UUID
        assert response is True
        if self.fail_write:
            raise BleakError("write failed")
        payload = bytes(data)
        self.writes.append(payload)
        self.value = int.from_bytes(payload, "big")
        if self.corrupt_readback:
            self.value = 7


def _device(address="AA:BB:CC:DD:EE:FF", name="DarkSkyGeek Calibrator", rssi=-50):
    return DiscoveredDevice(address=address, name=name, rssi=rssi, _ble_device=object())


@pytest.fixture
def patched_ble(monkeypatch):
    created = []

    def factory(device, timeout=10.0):
        fake = FakeBleakClient(device, timeout=timeout)
        created.append(fake)
        return fake

    async def fake_select(identifier=None, timeout=6.0):
        return _device()

    monkeypatch.setattr(client_module, "BleakClient", factory)
    monkeypatch.setattr(client_module, "select_device", fake_select)
    return created


def test_connect_read_write_and_readback(patched_ble):
    async def scenario():
        panel = FlatPanelClient()
        await panel.connect()
        assert panel.connected
        assert panel.address == "AA:BB:CC:DD:EE:FF"
        assert panel.name == "DarkSkyGeek Calibrator"
        assert await panel.get_brightness() == 0

        assert await panel.set_brightness(512) == 512
        assert await panel.get_brightness() == 512
        assert patched_ble[0].writes == [b"\x02\x00"]

        assert await panel.on(1023) == 1023
        assert await panel.off() == 0
        assert patched_ble[0].writes == [b"\x02\x00", b"\x03\xff", b"\x00\x00"]

        await panel.disconnect()
        assert not panel.connected
        assert patched_ble[0].disconnect_count == 1

    asyncio.run(scenario())


def test_async_context_manager_disconnects(patched_ble):
    async def scenario():
        async with FlatPanelClient() as panel:
            await panel.set_brightness(100)
            assert panel.connected
        assert not panel.connected

    asyncio.run(scenario())


def test_connect_wraps_ble_errors(patched_ble, monkeypatch):
    async def fake_select(identifier=None, timeout=6.0):
        return _device()

    async def scenario():
        panel = FlatPanelClient()
        await panel.connect()
        await panel.disconnect()
        # A fresh client whose BLE connect fails.
        patched_ble[0].fail_connect = True
        monkeypatch.setattr(client_module, "BleakClient", lambda *a, **k: patched_ble[0])
        failing = FlatPanelClient()
        with pytest.raises(FlatPanelError, match="Could not connect"):
            await failing.connect()
        assert not failing.connected

    asyncio.run(scenario())


def test_missing_characteristic_is_a_protocol_error(patched_ble):
    class EmptyServicesClient(FakeBleakClient):
        def __init__(self, device, timeout=10.0):
            super().__init__(device, timeout=timeout)
            self.services = []

    async def scenario():
        failing = EmptyServicesClient("dev")
        client_module.BleakClient = lambda *a, **k: failing
        panel = FlatPanelClient()
        with pytest.raises(ProtocolError, match="was not found"):
            await panel.connect()
        assert not panel.connected
        assert failing.disconnect_count == 1

    asyncio.run(scenario())


def test_readback_mismatch_raises_protocol_error(patched_ble):
    async def scenario():
        async with FlatPanelClient() as panel:
            patched_ble[0].corrupt_readback = True
            with pytest.raises(ProtocolError, match="read back"):
                await panel.set_brightness(100)

    asyncio.run(scenario())


def test_wrong_read_length_raises_protocol_error(patched_ble):
    async def scenario():
        async with FlatPanelClient() as panel:
            patched_ble[0].corrupt_length = True
            with pytest.raises(ProtocolError, match="2-byte"):
                await panel.get_brightness()

    asyncio.run(scenario())


def test_operations_require_connection(patched_ble):
    async def scenario():
        panel = FlatPanelClient()
        with pytest.raises(FlatPanelError, match="not connected"):
            await panel.get_brightness()
        with pytest.raises(FlatPanelError, match="not connected"):
            await panel.set_brightness(100)

    asyncio.run(scenario())


def test_set_brightness_validates_before_talking_to_device(patched_ble):
    async def scenario():
        async with FlatPanelClient() as panel:
            with pytest.raises(ValueError, match="0 and 1023"):
                await panel.set_brightness(1024)
            assert patched_ble[0].writes == []

    asyncio.run(scenario())


def test_invalid_brightness_type_raises_value_error(patched_ble):
    async def scenario():
        async with FlatPanelClient() as panel:
            with pytest.raises(ValueError):
                await panel.set_brightness(True)

    asyncio.run(scenario())


def test_run_sweep_reports_each_level_and_finishes_off():
    class RecordingPanel:
        def __init__(self):
            self.calls = []
            self.state = 0

        async def set_brightness(self, value):
            self.calls.append(value)
            self.state = value
            return value

        async def get_brightness(self):
            return self.state

    panel = RecordingPanel()

    async def scenario():
        results = await run_sweep(panel, [0, 64, 512, 1023], dwell=0)
        assert [step["requested"] for step in results] == [0, 64, 512, 1023]
        assert all(step["ok"] for step in results)
        assert panel.state == 0
        assert panel.calls == [0, 64, 512, 1023, 0]

    asyncio.run(scenario())


def test_run_sweep_turns_off_even_after_failure():
    class FailingPanel:
        def __init__(self):
            self.calls = []
            self.state = 0

        async def set_brightness(self, value):
            self.calls.append(value)
            if value == 256:
                raise FlatPanelError("write failed")
            self.state = value
            return value

        async def get_brightness(self):
            return self.state

    panel = FailingPanel()

    async def scenario():
        with pytest.raises(FlatPanelError, match="write failed"):
            await run_sweep(panel, [64, 256, 512], dwell=0)
        assert panel.state == 0
        assert panel.calls == [64, 256, 0]

    asyncio.run(scenario())


def test_select_from_errors_and_matching():
    with pytest.raises(DeviceNotFoundError, match="No DarkSkyGeek"):
        _select_from([])

    one = _device()
    assert _select_from([one]) is one
    assert _select_from([one], one.address.lower()) is one
    assert _select_from([one], "darkskygeek calibrator") is one

    other = _device(address="11:22:33:44:55:66", rssi=-70)
    with pytest.raises(MultipleDevicesFoundError, match="Found 2 flat panels"):
        _select_from([other, one])
    with pytest.raises(DeviceNotFoundError, match="not found"):
        _select_from([other], one.address)


def test_discover_filters_dedupes_and_sorts():
    class FakeScanner:
        def __init__(self, callback):
            self.callback = callback
            self.stopped = False

        async def start(self):
            other = SimpleNamespace(address="00:00:00:00:00:01", name="Other")
            weak = SimpleNamespace(address="AA:AA:AA:AA:AA:AA", name=None)
            strong = SimpleNamespace(address="BB:BB:BB:BB:BB:BB", name="DarkSkyGeek Calibrator")
            self.callback(other, SimpleNamespace(service_uuids=[], local_name="Other", rssi=-10))
            self.callback(weak, SimpleNamespace(service_uuids=[SERVICE_UUID.upper()], local_name=None, rssi=-70))
            self.callback(strong, SimpleNamespace(service_uuids=[], local_name="DarkSkyGeek Calibrator", rssi=-40))
            self.callback(strong, SimpleNamespace(service_uuids=[], local_name="DarkSkyGeek Calibrator", rssi=-35))
            self.callback(weak, SimpleNamespace(service_uuids=[SERVICE_UUID], local_name=None, rssi=-80))

        async def stop(self):
            self.stopped = True

    scanners = []

    def factory(callback):
        scanner = FakeScanner(callback)
        scanners.append(scanner)
        return scanner

    async def scenario():
        found = await discover(timeout=0.01, scanner_factory=factory)
        assert [(d.address, d.rssi) for d in found] == [
            ("BB:BB:BB:BB:BB:BB", -35),
            ("AA:AA:AA:AA:AA:AA", -70),
        ]
        assert found[1].name == "DarkSkyGeek Calibrator"
        assert scanners[0].stopped

    asyncio.run(scenario())


def test_discover_stops_early_when_found():
    class FakeScanner:
        def __init__(self, callback):
            self.callback = callback

        async def start(self):
            device = SimpleNamespace(address="BB:BB:BB:BB:BB:BB", name="DarkSkyGeek Calibrator")
            self.callback(device, SimpleNamespace(service_uuids=[SERVICE_UUID], local_name=None, rssi=-40))

        async def stop(self):
            pass

    async def scenario():
        # A long scan timeout should still return quickly because the panel answered.
        found = await asyncio.wait_for(
            discover(timeout=30.0, stop_when_found=True, scanner_factory=FakeScanner),
            timeout=2.0,
        )
        assert len(found) == 1

    asyncio.run(scenario())


def test_discover_retries_transient_scanner_start_failure(monkeypatch):
    calls = {"count": 0}

    class FakeScanner:
        def __init__(self, callback):
            self.callback = callback

        async def start(self):
            calls["count"] += 1
            if calls["count"] == 1:
                raise BleakError("Bluetooth device is turned off")

        async def stop(self):
            pass

    async def no_sleep(_delay):
        return None

    monkeypatch.setattr(client_module.asyncio, "sleep", no_sleep)

    async def scenario():
        found = await discover(timeout=0.01, scanner_factory=FakeScanner)
        assert found == []
        assert calls["count"] == 2

    asyncio.run(scenario())


def test_discover_does_not_retry_unrelated_errors():
    calls = {"count": 0}

    class FakeScanner:
        def __init__(self, callback):
            self.callback = callback

        async def start(self):
            calls["count"] += 1
            raise BleakError("BLE is not authorized")

        async def stop(self):
            pass

    async def scenario():
        with pytest.raises(FlatPanelError, match="not authorized"):
            await discover(timeout=0.01, scanner_factory=FakeScanner)
        assert calls["count"] == 1

    asyncio.run(scenario())
