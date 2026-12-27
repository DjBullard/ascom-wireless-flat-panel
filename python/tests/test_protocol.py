import pytest

from flatpanel.protocol import (
    decode_brightness,
    encode_brightness,
    validate_brightness,
)


@pytest.mark.parametrize(
    "value, expected",
    [
        (0, "0000"),
        (1, "0001"),
        (64, "0040"),
        (100, "0064"),
        (256, "0100"),
        (512, "0200"),
        (1023, "03ff"),
        ("512", "0200"),
        (512.0, "0200"),
    ],
)
def test_encode_brightness_is_big_endian(value, expected):
    payload = encode_brightness(value)
    assert payload.hex() == expected
    assert len(payload) == 2


@pytest.mark.parametrize("value", [0, 1, 64, 100, 256, 512, 1023])
def test_decode_round_trip(value):
    assert decode_brightness(encode_brightness(value)) == value


def test_decode_known_wire_values():
    # The firmware computes (data[0] << 8) + data[1].
    assert decode_brightness(bytes.fromhex("0001")) == 1
    assert decode_brightness(bytes.fromhex("0064")) == 100
    assert decode_brightness(bytes.fromhex("0200")) == 512
    assert decode_brightness(bytes.fromhex("03ff")) == 1023
    assert decode_brightness(bytearray(b"\x01\x00")) == 256


@pytest.mark.parametrize("payload", [b"", b"\x00", b"\x00\x01\x02", bytes(10)])
def test_decode_rejects_wrong_length(payload):
    with pytest.raises(ValueError):
        decode_brightness(payload)


def test_decode_accepts_any_two_byte_value():
    assert decode_brightness(b"\xff\xff") == 65535


@pytest.mark.parametrize(
    "value", [-1, 1024, 25600, 1.5, True, False, None, "abc", "", "1.5", [], b"\x00\x00"]
)
def test_validate_rejects_invalid_values(value):
    with pytest.raises(ValueError):
        validate_brightness(value)


def test_validate_error_mentions_valid_range():
    with pytest.raises(ValueError, match="0 and 1023"):
        validate_brightness(1024)
