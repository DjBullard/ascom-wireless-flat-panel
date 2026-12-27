import argparse
import asyncio
import json

import pytest

import flatpanel.cli as cli
from flatpanel.protocol import MAX_BRIGHTNESS


def test_parser_brightness_validation():
    parser = cli.build_parser()
    args = parser.parse_args(["on", "512"])
    assert args.command == "on"
    assert args.brightness == 512
    assert args.seconds is None

    with pytest.raises(SystemExit):
        parser.parse_args(["on", "1024"])
    with pytest.raises(SystemExit):
        parser.parse_args(["on", "-1"])
    with pytest.raises(SystemExit):
        parser.parse_args(["on", "abc"])


def test_parser_levels_and_seconds():
    parser = cli.build_parser()
    args = parser.parse_args(["test", "--levels", "0, 64,1023,0", "--dwell", "0", "--json"])
    assert args.levels == [0, 64, 1023, 0]
    assert args.dwell == 0
    assert args.json is True

    args = parser.parse_args(["on", "100", "--seconds", "2.5"])
    assert args.seconds == 2.5

    with pytest.raises(SystemExit):
        parser.parse_args(["on", "100", "--seconds", "-1"])
    with pytest.raises(SystemExit):
        parser.parse_args(["test", "--levels", ""])
    with pytest.raises(SystemExit):
        parser.parse_args(["test", "--levels", "0,2000"])


def test_parser_device_defaults_from_environment(monkeypatch):
    monkeypatch.setenv("FLAT_PANEL_DEVICE", "AA:BB:CC:DD:EE:FF")
    parser = cli.build_parser()
    assert parser.parse_args(["status"]).device == "AA:BB:CC:DD:EE:FF"
    assert parser.parse_args(["status", "--device", "other"]).device == "other"


class FakePanel:
    def __init__(self):
        self.address = "AA:BB:CC:DD:EE:FF"
        self.name = "DarkSkyGeek Calibrator"
        self.connected = False
        self.brightness = 0
        self.calls = []
        self.disconnect_count = 0
        self.fail_levels = set()

    async def __aenter__(self):
        await self.connect()
        return self

    async def __aexit__(self, exc_type, exc, tb):
        await self.disconnect()

    async def connect(self):
        self.connected = True
        self.calls.append(("connect",))
        return self

    async def disconnect(self):
        self.disconnect_count += 1
        self.connected = False
        self.calls.append(("disconnect",))

    async def get_brightness(self):
        return self.brightness

    async def set_brightness(self, value):
        self.calls.append(("set", value))
        if value in self.fail_levels:
            raise cli.FlatPanelError("simulated failure")
        self.brightness = value
        return value

    async def off(self):
        return await self.set_brightness(0)


def _patch_panel(monkeypatch, panel):
    monkeypatch.setattr(cli, "_client_from_args", lambda args: panel)


def test_on_holds_for_duration_then_turns_off(monkeypatch, capsys):
    panel = FakePanel()
    _patch_panel(monkeypatch, panel)
    args = cli.build_parser().parse_args(["on", "512", "--seconds", "0"])
    assert asyncio.run(cli._cmd_on(args)) == 0
    output = capsys.readouterr().out
    assert "Flat panel ON at brightness 512/1023 (50%)" in output
    assert ("set", 512) in panel.calls
    assert panel.brightness == 0
    assert panel.calls[-1] == ("disconnect",)


def test_on_cancellation_turns_off_and_disconnects(monkeypatch, capsys):
    panel = FakePanel()
    _patch_panel(monkeypatch, panel)
    args = cli.build_parser().parse_args(["on", "256"])

    async def scenario():
        task = asyncio.ensure_future(cli._cmd_on(args))
        for _ in range(100):
            if ("set", 256) in panel.calls:
                break
            await asyncio.sleep(0.01)
        task.cancel()
        return await task

    assert asyncio.run(scenario()) == 0
    assert panel.brightness == 0
    assert ("set", 0) in panel.calls
    assert panel.disconnect_count == 1
    assert "Press Ctrl+C to turn off and exit" in capsys.readouterr().out


def test_on_reconnects_and_restores_brightness_after_link_drop(monkeypatch, capsys):
    class DroppingPanel(FakePanel):
        def __init__(self):
            super().__init__()
            self.drops_left = 1
            self.connect_count = 0

        async def connect(self):
            self.connect_count += 1
            return await super().connect()

        async def set_brightness(self, value):
            result = await super().set_brightness(value)
            if value == 100 and self.drops_left:
                # Simulate the BLE link dropping right after the first write.
                self.drops_left -= 1
                self.connected = False
            return result

    panel = DroppingPanel()
    _patch_panel(monkeypatch, panel)
    args = cli.build_parser().parse_args(["on", "100", "--seconds", "0.05"])

    async def fast_hold():
        original = cli._hold_on

        async def wrapped(p, brightness, deadline):
            return await original(
                p, brightness, deadline, poll_interval=0.01, reconnect_delay=0.01
            )

        monkeypatch.setattr(cli, "_hold_on", wrapped)
        return await cli._cmd_on(args)

    assert asyncio.run(fast_hold()) == 0
    output = capsys.readouterr().out
    assert "Bluetooth connection lost; reconnecting" in output
    assert "Reconnected; flat panel ON at brightness 100/1023" in output
    assert panel.connect_count == 2
    assert ("set", 100) in panel.calls
    assert panel.calls[-1] == ("disconnect",)
    assert panel.brightness == 0


def test_hold_on_retries_until_reconnect_succeeds():
    class SlowToReconnectPanel(FakePanel):
        def __init__(self):
            super().__init__()
            self.connect_failures = 2
            self.connect_count = 0

        async def connect(self):
            self.connect_count += 1
            if self.connect_failures > 0:
                self.connect_failures -= 1
                self.calls.append(("connect_fail",))
                raise cli.FlatPanelError("panel not advertising yet")
            return await super().connect()

    panel = SlowToReconnectPanel()
    panel.connected = False

    async def scenario():
        deadline = __import__("time").monotonic() + 0.12
        await cli._hold_on(
            panel, 300, deadline, poll_interval=0.005, reconnect_delay=0.005
        )

    asyncio.run(scenario())
    assert panel.connected
    assert panel.brightness == 300
    assert panel.connect_count == 3  # two failures, then success
    assert panel.calls.count(("connect_fail",)) == 2


def test_hold_on_deadline_stops_retrying_when_panel_missing():
    class MissingPanel(FakePanel):
        async def connect(self):
            self.calls.append(("connect_fail",))
            raise cli.FlatPanelError("not found")

    panel = MissingPanel()

    async def scenario():
        deadline = __import__("time").monotonic() + 0.04
        await cli._hold_on(
            panel, 300, deadline, poll_interval=0.005, reconnect_delay=0.005
        )

    asyncio.run(scenario())
    assert panel.calls.count(("connect_fail",)) >= 1
    assert not panel.connected


def test_off(monkeypatch, capsys):
    panel = FakePanel()
    panel.brightness = 100
    _patch_panel(monkeypatch, panel)
    args = cli.build_parser().parse_args(["off"])
    assert asyncio.run(cli._cmd_off(args)) == 0
    assert panel.brightness == 0
    assert "Flat panel OFF" in capsys.readouterr().out


def test_status_json(monkeypatch, capsys):
    panel = FakePanel()
    panel.brightness = 256
    _patch_panel(monkeypatch, panel)
    args = cli.build_parser().parse_args(["status", "--json"])
    assert asyncio.run(cli._cmd_status(args)) == 0
    payload = json.loads(capsys.readouterr().out)
    assert payload == {
        "address": "AA:BB:CC:DD:EE:FF",
        "name": "DarkSkyGeek Calibrator",
        "brightness": 256,
        "max_brightness": MAX_BRIGHTNESS,
        "percent": 25,
        "on": True,
    }
    assert panel.disconnect_count == 1


def test_test_command_pass_and_failure(monkeypatch, capsys):
    panel = FakePanel()
    _patch_panel(monkeypatch, panel)
    args = cli.build_parser().parse_args(
        ["test", "--levels", "0,64,512,0", "--dwell", "0"]
    )
    assert asyncio.run(cli._cmd_test(args)) == 0
    output = capsys.readouterr().out
    assert "PASS. Panel returned to brightness 0." in output
    assert panel.brightness == 0

    for extra in ([], ["--json"]):
        panel = FakePanel()
        panel.fail_levels = {64}
        _patch_panel(monkeypatch, panel)
        failing_args = cli.build_parser().parse_args(
            ["test", "--levels", "64,512", "--dwell", "0"] + extra
        )
        with pytest.raises(cli.FlatPanelError):
            asyncio.run(cli._cmd_test(failing_args))
        assert panel.brightness == 0
        assert ("set", 0) in panel.calls


def test_main_reports_errors_without_traceback(monkeypatch, capsys):
    async def failing_run(args):
        raise cli.FlatPanelError("No DarkSkyGeek Calibrator found.")

    monkeypatch.setattr(cli, "_run", failing_run)
    assert cli.main(["status"]) == 1
    captured = capsys.readouterr()
    assert captured.out == ""
    assert "error: No DarkSkyGeek Calibrator found." in captured.err
