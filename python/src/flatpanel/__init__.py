"""Local Bluetooth control for the DarkSkyGeek ASCOM wireless flat panel."""

from .client import (
    DeviceNotFoundError,
    DiscoveredDevice,
    FlatPanelClient,
    FlatPanelError,
    MultipleDevicesFoundError,
    ProtocolError,
    discover,
    select_device,
)
from .protocol import (
    CHARACTERISTIC_UUID,
    DEVICE_NAME,
    MAX_BRIGHTNESS,
    MIN_BRIGHTNESS,
    SERVICE_UUID,
    decode_brightness,
    encode_brightness,
)

__all__ = [
    "CHARACTERISTIC_UUID",
    "DEVICE_NAME",
    "MAX_BRIGHTNESS",
    "MIN_BRIGHTNESS",
    "SERVICE_UUID",
    "DeviceNotFoundError",
    "DiscoveredDevice",
    "FlatPanelClient",
    "FlatPanelError",
    "MultipleDevicesFoundError",
    "ProtocolError",
    "decode_brightness",
    "discover",
    "encode_brightness",
    "select_device",
]

__version__ = "1.0.0"
