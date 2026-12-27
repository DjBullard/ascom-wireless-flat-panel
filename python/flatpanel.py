#!/usr/bin/env python3
"""Quick BLE control script for the DarkSkyGeek wireless flat panel.

Protocol (from Arduino_Firmware/Arduino_Firmware.ino):
  Service UUID:         0d389e0f-25dc-4070-9135-400b81e543ce
  Characteristic UUID:  2a0f87c9-7270-4c3e-aaa3-647961dfffa3
  Value:                2 bytes, brightness 0..1023 (0 = off)

NOTE ON BYTE ORDER:
The stock firmware decodes the characteristic payload as big-endian:
    uint16_t value = (data[0] << 8) + data[1];
so this script sends big-endian by default. Use --byte-order le if your
panel has firmware/a driver that expects little-endian instead.

Examples:
    pip install -r requirements.txt
    python flatpanel.py scan
    python flatpanel.py scan --save
    python flatpanel.py on 512
    python flatpanel.py set 300
    python flatpanel.py off
    python flatpanel.py status
    python flatpanel.py --address <MAC-or-UUID> on 500
    python flatpanel.py repl
"""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import sys
from pathlib import Path

from bleak import BleakClient, BleakScanner

SERVICE_UUID = "0d389e0f-25dc-4070-9135-400b81e543ce"
CHAR_UUID = "2a0f87c9-7270-4c3e-aaa3-647961dfffa3"
DEVICE_NAME = "DarkSkyGeek Calibrator"
MAX_BRIGHTNESS = 1023
DEFAULT_BRIGHTNESS = 512

CONFIG_PATH = Path(
    os.environ.get(
        "WFP_CONFIG",
        Path.home() / ".config" / "darkskygeek-flatpanel.json",
    )
)


def load_config() -> dict:
    try:
        return json.loads(CONFIG_PATH.read_text())
    except (OSError, ValueError):
        return {}


def save_config(cfg: dict) -> None:
    try:
        CONFIG_PATH.parent.mkdir(parents=True, exist_ok=True)
        CONFIG_PATH.write_text(json.dumps(cfg, indent=2) + "\n")
    except OSError as exc:
        print(f"Warning: could not save config to {CONFIG_PATH}: {exc}", file=sys.stderr)


def encode_brightness(value: int, big_endian: bool) -> bytes:
    if not 0 <= value <= MAX_BRIGHTNESS:
        raise ValueError(f"brightness must be in [0, {MAX_BRIGHTNESS}]")
    return value.to_bytes(2, "big" if big_endian else "little")


def decode_brightness(raw: bytes, big_endian: bool) -> int | None:
    if len(raw) < 2:
        return None
    return int.from_bytes(raw[:2], "big" if big_endian else "little")


def advertised_service_uuids(device) -> list[str]:
    """Best-effort extraction of advertised service UUIDs from a BLEDevice."""
    uuids: list[str] = []
    metadata = getattr(device, "metadata", None) or {}
    for value in metadata.get("uuids", []) or []:
        uuids.append(str(value).lower())
    return uuids


def matches_panel(device) -> bool:
    if (device.name or "").strip() == DEVICE_NAME:
        return True
    return SERVICE_UUID in advertised_service_uuids(device)


async def scan_devices(timeout: float) -> list:
    # Try a service-filtered scan first (fast, less noisy). Fall back to an
    # unfiltered scan because OS/BlueZ versions differ in filter support.
    try:
        devices = await BleakScanner.discover(
            timeout=timeout, service_uuids=[SERVICE_UUID]
        )
        found = [d for d in devices if matches_panel(d)]
        if found:
            return found
    except Exception:
        pass

    devices = await BleakScanner.discover(timeout=timeout)
    return [d for d in devices if matches_panel(d)]


async def resolve_device(args) -> str:
    if args.address:
        return args.address.strip()

    cfg = load_config()
    if cfg.get("address"):
        return str(cfg["address"])

    print("Scanning for wireless flat panel...", file=sys.stderr)
    devices = await scan_devices(args.scan_timeout)
    if not devices:
        raise RuntimeError(
            "No wireless flat panel found. Make sure it is powered on and "
            "in range, or pass --address / run 'scan --save'."
        )
    if len(devices) > 1:
        print("Multiple panels found; using the first. Candidates:", file=sys.stderr)
        for dev in devices:
            print(f"  {dev.address}  {dev.name}", file=sys.stderr)
    print(f"Using {devices[0].address} ({devices[0].name})", file=sys.stderr)
    return devices[0].address


async def write_brightness(client: BleakClient, value: int, big_endian: bool) -> None:
    payload = encode_brightness(value, big_endian)
    await client.write_gatt_char(CHAR_UUID, payload, response=True)


async def get_status(client: BleakClient, big_endian: bool) -> int | None:
    raw = await client.read_gatt_char(CHAR_UUID)
    return decode_brightness(bytes(raw), big_endian)


async def run_command(args) -> int:
    big_endian = args.byte_order == "be"

    if args.command == "scan":
        print(f"Scanning for {timeout_str(args.scan_timeout)}...")
        devices = await scan_devices(args.scan_timeout)
        if not devices:
            print("No wireless flat panel devices found.")
            return 1
        for dev in devices:
            print(f"{dev.address}\t{dev.name or '(unnamed)'}")
        if args.save:
            # Prefer the saved address if present, otherwise the first match.
            chosen = next(
                (d for d in devices if d.address == args.address), devices[0]
            )
            cfg = load_config()
            cfg["address"] = chosen.address
            save_config(cfg)
            print(f"Saved {chosen.address} to {CONFIG_PATH}")
        return 0

    value = 0
    if args.command == "on":
        value = args.brightness if args.brightness is not None else DEFAULT_BRIGHTNESS
    elif args.command == "set":
        value = args.brightness if args.brightness is not None else DEFAULT_BRIGHTNESS
    elif args.command == "off":
        value = 0
    elif args.command in ("status", "repl"):
        value = -1  # do not write initially
    if value > MAX_BRIGHTNESS:
        print(
            f"Brightness {value} out of range (0..{MAX_BRIGHTNESS})", file=sys.stderr
        )
        return 2

    address = await resolve_device(args)
    async with BleakClient(address, timeout=15.0) as client:
        if not client.is_connected:
            raise RuntimeError(f"Could not connect to {address}")

        if args.command == "repl":
            return await repl(client, big_endian)

        if args.command == "status":
            reported = await get_status(client, big_endian)
            print(f"Connected: {address}")
            print(f"Characteristic raw value: {reported}")
            return 0

        await write_brightness(client, value, big_endian)
        reported = await get_status(client, big_endian)
        state = "off" if value == 0 else f"on at {value}/{MAX_BRIGHTNESS}"
        print(f"Panel {state} (wrote {value.to_bytes(2, 'big' if big_endian else 'little').hex()}; readback={reported})")
    return 0


def timeout_str(seconds: float) -> str:
    return f"{seconds:g}s"


async def repl(client: BleakClient, big_endian: bool) -> int:
    print("Connected. Commands: on [0-1023], off, set <0-1023>, get, quit")
    while True:
        try:
            line = await asyncio.to_thread(input, "wfp> ")
        except EOFError:
            print()
            return 0
        parts = line.strip().split()
        if not parts:
            continue
        cmd = parts[0].lower()
        try:
            if cmd in ("quit", "exit", "q"):
                return 0
            if cmd == "on":
                value = int(parts[1]) if len(parts) > 1 else DEFAULT_BRIGHTNESS
                await write_brightness(client, value, big_endian)
            elif cmd == "off":
                await write_brightness(client, 0, big_endian)
            elif cmd in ("set", "brightness"):
                value = int(parts[1])
                await write_brightness(client, value, big_endian)
            elif cmd in ("get", "status"):
                print(await get_status(client, big_endian))
            elif cmd in ("help", "?"):
                print("Commands: on [0-1023], off, set <0-1023>, get, quit")
            else:
                print(f"Unknown command: {parts[0]} (try 'help')")
        except (ValueError, IndexError) as exc:
            print(f"error: {exc}")
        except Exception as exc:
            print(f"error: {exc}")


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="Control a DarkSkyGeek wireless flat panel over Bluetooth LE."
    )
    p.add_argument(
        "--address",
        help="BLE address (MAC on Linux/Windows, CoreBluetooth UUID on macOS). "
        "Defaults to the saved address or auto-discovery.",
    )
    p.add_argument(
        "--byte-order",
        choices=("be", "le"),
        default="be",
        help="Payload byte order (default: be, matching the stock firmware).",
    )
    p.add_argument(
        "--scan-timeout",
        type=float,
        default=5.0,
        help="Discovery duration in seconds (default: 5).",
    )
    sub = p.add_subparsers(dest="command", required=True, metavar="COMMAND")

    scan = sub.add_parser("scan", help="Find nearby flat panels")
    scan.add_argument(
        "--save",
        action="store_true",
        help="Remember the selected address for future runs",
    )

    on = sub.add_parser("on", help="Turn the panel on")
    on.add_argument(
        "brightness",
        nargs="?",
        type=int,
        default=DEFAULT_BRIGHTNESS,
        help=f"Brightness 0..{MAX_BRIGHTNESS} (default: {DEFAULT_BRIGHTNESS})",
    )

    setp = sub.add_parser("set", help="Set brightness")
    setp.add_argument("brightness", type=int, help=f"Brightness 0..{MAX_BRIGHTNESS}")

    sub.add_parser("off", help="Turn the panel off")
    sub.add_parser("status", help="Connect and read the characteristic value")
    sub.add_parser("repl", help="Interactive control session")
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        return asyncio.run(run_command(args))
    except KeyboardInterrupt:
        return 130
    except Exception as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
