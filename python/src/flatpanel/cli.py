"""Command-line interface for the DarkSkyGeek wireless flat panel."""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import sys
import time
from typing import Any, List, Optional, Sequence

from .client import FlatPanelClient, FlatPanelError, discover, run_sweep
from .protocol import MAX_BRIGHTNESS, MIN_BRIGHTNESS, validate_brightness


def _brightness_arg(text: str) -> int:
    try:
        return validate_brightness(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(str(exc)) from None


def _levels_arg(text: str) -> List[int]:
    parts = [part.strip() for part in text.split(",") if part.strip()]
    if not parts:
        raise argparse.ArgumentTypeError(
            "Provide comma-separated brightness levels, e.g. 0,64,256,512,1023,0."
        )
    levels: List[int] = []
    for part in parts:
        try:
            levels.append(validate_brightness(part))
        except ValueError as exc:
            raise argparse.ArgumentTypeError(str(exc)) from None
    return levels


def _positive_arg(text: str) -> float:
    try:
        value = float(text)
    except ValueError:
        raise argparse.ArgumentTypeError("Expected a number.") from None
    if value <= 0:
        raise argparse.ArgumentTypeError("Value must be greater than zero.")
    return value


def _non_negative_arg(text: str) -> float:
    try:
        value = float(text)
    except ValueError:
        raise argparse.ArgumentTypeError("Expected a number.") from None
    if value < 0:
        raise argparse.ArgumentTypeError("Value cannot be negative.")
    return value


def _percent(value: int) -> int:
    return int(round(value * 100.0 / MAX_BRIGHTNESS))


def _default_device() -> Optional[str]:
    value = os.environ.get("FLAT_PANEL_DEVICE", "").strip()
    return value or None


def _add_connection_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--device",
        "-d",
        default=_default_device(),
        metavar="ID",
        help=(
            "BLE address/UUID or device name to use. Defaults to auto-discovering "
            "the first DarkSkyGeek Calibrator (or $FLAT_PANEL_DEVICE)."
        ),
    )
    parser.add_argument(
        "--scan-timeout",
        type=_positive_arg,
        default=6.0,
        metavar="SECONDS",
        help="How long to scan for the panel when connecting (default: 6).",
    )
    parser.add_argument(
        "--connect-timeout",
        type=_positive_arg,
        default=20.0,
        metavar="SECONDS",
        help="BLE connection timeout (default: 20).",
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="flatpanel",
        description=(
            "Control a DarkSkyGeek ASCOM wireless flat panel over Bluetooth LE. "
            "Brightness is 0 (off) to 1023 (maximum). The panel turns off when "
            "the Bluetooth connection closes, so 'on' holds the connection open."
        ),
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    scan = subparsers.add_parser(
        "scan", help="List advertising flat panels (waits for the full timeout)."
    )
    scan.add_argument(
        "--timeout",
        type=_positive_arg,
        default=5.0,
        metavar="SECONDS",
        help="How long to scan (default: 5).",
    )
    scan.add_argument("--json", action="store_true", help="Print JSON output.")

    status = subparsers.add_parser(
        "status", help="Connect, read the current brightness, and disconnect."
    )
    _add_connection_args(status)
    status.add_argument("--json", action="store_true", help="Print JSON output.")

    on = subparsers.add_parser(
        "on",
        help="Turn the panel on and keep the BLE connection open until Ctrl+C.",
    )
    _add_connection_args(on)
    on.add_argument("brightness", type=_brightness_arg, metavar="BRIGHTNESS")
    on.add_argument(
        "--seconds",
        type=_non_negative_arg,
        default=None,
        metavar="SECONDS",
        help="Optional hold time; turn off and exit automatically after this long.",
    )

    off = subparsers.add_parser(
        "off", help="Connect, set brightness to 0, and disconnect."
    )
    _add_connection_args(off)

    test = subparsers.add_parser(
        "test",
        help="Sweep brightness levels, verify BLE read-back, and finish off.",
    )
    _add_connection_args(test)
    test.add_argument(
        "--levels",
        type=_levels_arg,
        default=_levels_arg("0,1,64,256,512,1023,0"),
        metavar="LIST",
        help="Comma-separated levels (default: 0,1,64,256,512,1023,0).",
    )
    test.add_argument(
        "--dwell",
        type=_non_negative_arg,
        default=0.5,
        metavar="SECONDS",
        help="Pause at each level before reading it back (default: 0.5).",
    )
    test.add_argument("--json", action="store_true", help="Print JSON output.")

    return parser


def _client_from_args(args: argparse.Namespace) -> FlatPanelClient:
    return FlatPanelClient(
        device=args.device,
        scan_timeout=args.scan_timeout,
        connect_timeout=args.connect_timeout,
    )


async def _cmd_scan(args: argparse.Namespace) -> int:
    devices = await discover(timeout=args.timeout)
    if args.json:
        print(json.dumps([device.to_dict() for device in devices], indent=2))
        return 0
    if not devices:
        print(
            "No DarkSkyGeek Calibrator found. Make sure the panel is powered on and "
            "not connected to another computer or phone."
        )
        return 0
    print("{0:<40} {1:>5}  {2}".format("ADDRESS", "RSSI", "NAME"))
    for device in devices:
        print(
            "{0:<40} {1:>4} dBm  {2}".format(
                device.address, device.rssi, device.name
            )
        )
    return 0


async def _cmd_status(args: argparse.Namespace) -> int:
    async with _client_from_args(args) as panel:
        brightness = await panel.get_brightness()
        payload = {
            "address": panel.address,
            "name": panel.name,
            "brightness": brightness,
            "max_brightness": MAX_BRIGHTNESS,
            "percent": _percent(brightness),
            "on": brightness > MIN_BRIGHTNESS,
        }
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        state = "ON" if payload["on"] else "OFF"
        print(
            "Flat panel {0} at brightness {1}/{2} ({3}%) [{4}]".format(
                state,
                payload["brightness"],
                payload["max_brightness"],
                payload["percent"],
                payload["address"],
            )
        )
    return 0


async def _cmd_off(args: argparse.Namespace) -> int:
    async with _client_from_args(args) as panel:
        await panel.off()
        address = panel.address
    print(
        "Flat panel OFF at brightness {0}/{1} [{2}]".format(
            MIN_BRIGHTNESS, MAX_BRIGHTNESS, address
        )
    )
    return 0


async def _hold_on(
    panel: Any,
    brightness: int,
    deadline: Optional[float],
    *,
    poll_interval: float = 1.0,
    reconnect_delay: float = 1.0,
) -> None:
    """Keep the panel lit until the deadline, reconnecting and restoring it on drops.

    A Bluetooth drop makes the firmware reset brightness to 0, so after every
    reconnect the requested brightness is written and verified again.
    """
    backoff = reconnect_delay
    while deadline is None or time.monotonic() < deadline:
        if not panel.connected:
            print("Bluetooth connection lost; reconnecting...", flush=True)
            await panel.disconnect()
            while deadline is None or time.monotonic() < deadline:
                try:
                    await panel.connect()
                    actual = await panel.set_brightness(brightness)
                    print(
                        "Reconnected; flat panel ON at brightness {0}/{1} ({2}%)".format(
                            actual, MAX_BRIGHTNESS, _percent(actual)
                        ),
                        flush=True,
                    )
                    backoff = reconnect_delay
                    break
                except FlatPanelError as exc:
                    print(
                        "Reconnect failed: {0}. Retrying...".format(exc),
                        flush=True,
                    )
                    await panel.disconnect()
                    wait = backoff
                    if deadline is not None:
                        wait = min(wait, max(0.0, deadline - time.monotonic()))
                    backoff = min(backoff * 2.0, 5.0)
                    if wait > 0:
                        await asyncio.sleep(wait)
            continue

        wait = poll_interval
        if deadline is not None:
            wait = min(wait, max(0.0, deadline - time.monotonic()))
            if wait <= 0:
                break
        await asyncio.sleep(wait)


async def _cmd_on(args: argparse.Namespace) -> int:
    panel = _client_from_args(args)
    try:
        await panel.connect()
        actual = await panel.set_brightness(args.brightness)
        print(
            "Flat panel ON at brightness {0}/{1} ({2}%) [{3}]".format(
                actual, MAX_BRIGHTNESS, _percent(actual), panel.address
            ),
            flush=True,
        )
        hold_note = (
            "Holding the Bluetooth connection for {0:g}s...".format(args.seconds)
            if args.seconds is not None
            else (
                "Holding the Bluetooth connection. Press Ctrl+C to turn off and "
                "exit. If the link drops, it will reconnect and restore brightness."
            )
        )
        print(hold_note, flush=True)

        deadline = (
            None
            if args.seconds is None
            else time.monotonic() + args.seconds
        )
        await _hold_on(panel, args.brightness, deadline)
    except (KeyboardInterrupt, asyncio.CancelledError):
        print("\nTurning off and disconnecting...", flush=True)
    finally:
        if panel.connected:
            try:
                await panel.off()
            except Exception:
                pass
        await panel.disconnect()
    return 0


async def _cmd_test(args: argparse.Namespace) -> int:
    async with _client_from_args(args) as panel:
        if not args.json:
            print(
                "Testing flat panel [{0}] at levels {1}...".format(
                    panel.address, ",".join(str(level) for level in args.levels)
                )
            )
            print("{0:>9} {1:>8} {2:>8}  {3}".format("REQUEST", "WRITTEN", "READBACK", "RESULT"))
        results = await run_sweep(panel, args.levels, dwell=args.dwell)
        payload = {
            "address": panel.address,
            "name": panel.name,
            "levels": results,
            "passed": all(step["ok"] for step in results),
            "final_brightness": 0,
        }
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        for step in results:
            print(
                "{0:>9} {1:>8} {2:>8}  {3}".format(
                    step["requested"],
                    step["written"],
                    step["readback"],
                    "OK" if step["ok"] else "FAIL",
                )
            )
        print(
            "{0}. Panel returned to brightness 0.".format(
                "PASS" if payload["passed"] else "FAIL"
            )
        )
    return 0 if payload["passed"] else 1


async def _run(args: argparse.Namespace) -> int:
    if args.command == "scan":
        return await _cmd_scan(args)
    if args.command == "status":
        return await _cmd_status(args)
    if args.command == "on":
        return await _cmd_on(args)
    if args.command == "off":
        return await _cmd_off(args)
    if args.command == "test":
        return await _cmd_test(args)
    raise AssertionError("Unhandled command: {0}".format(args.command))


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return asyncio.run(_run(args))
    except FlatPanelError as exc:
        print("error: {0}".format(exc), file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
