"""Wire protocol shared by the Arduino firmware and the ASCOM driver.

The BLE characteristic carries one 16-bit unsigned brightness value in the
range 0..1023. The firmware decodes it as ``(data[0] << 8) + data[1]``, so the
wire format is big-endian. This matches the ASCOM driver, whose DataWriter
uses big-endian byte order by default.
"""

from __future__ import annotations

from typing import Union

SERVICE_UUID = "0d389e0f-25dc-4070-9135-400b81e543ce"
CHARACTERISTIC_UUID = "2a0f87c9-7270-4c3e-aaa3-647961dfffa3"
DEVICE_NAME = "DarkSkyGeek Calibrator"

MIN_BRIGHTNESS = 0
MAX_BRIGHTNESS = 1023

ValueLike = Union[int, float, str]


def validate_brightness(value: ValueLike) -> int:
    """Return ``value`` as an int, or raise ValueError if it is not 0..1023."""
    if isinstance(value, bool):
        raise ValueError("Brightness must be an integer between 0 and 1023.")
    if isinstance(value, int):
        brightness = value
    elif isinstance(value, float):
        if not value.is_integer():
            raise ValueError("Brightness must be a whole number between 0 and 1023.")
        brightness = int(value)
    elif isinstance(value, str):
        text = value.strip()
        try:
            brightness = int(text, 10)
        except ValueError:
            raise ValueError(
                "Brightness must be an integer between 0 and 1023."
            ) from None
    else:
        raise ValueError("Brightness must be an integer between 0 and 1023.")

    if not MIN_BRIGHTNESS <= brightness <= MAX_BRIGHTNESS:
        raise ValueError(
            "Brightness must be between {0} and {1} (got {2}).".format(
                MIN_BRIGHTNESS, MAX_BRIGHTNESS, brightness
            )
        )
    return brightness


def encode_brightness(value: ValueLike) -> bytes:
    """Encode a brightness value as the two-byte big-endian BLE payload."""
    brightness = validate_brightness(value)
    return brightness.to_bytes(2, byteorder="big", signed=False)


def decode_brightness(data: bytes) -> int:
    """Decode a two-byte big-endian brightness value read from the device."""
    raw = bytes(data)
    if len(raw) != 2:
        raise ValueError(
            "Expected a 2-byte brightness value, got {0} byte(s): {1}".format(
                len(raw), raw.hex() or "<empty>"
            )
        )
    return int.from_bytes(raw, byteorder="big", signed=False)
