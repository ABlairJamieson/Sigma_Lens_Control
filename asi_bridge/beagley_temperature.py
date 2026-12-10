"""Optional TMP117 temperature readout for BeagleY-AI hosts."""

import os


DEFAULT_BUS = 1
DEFAULT_ADDRESS = 0x48


def read_tmp117():
    """Return TMP117 temperature in Celsius, or raise a useful read error."""
    from smbus import SMBus

    bus_number = int(os.environ.get("BEAGLEY_I2C_BUS", DEFAULT_BUS))
    address = int(os.environ.get("BEAGLEY_TMP117_ADDRESS", "0x48"), 0)
    bus = SMBus(bus_number)
    try:
        data = bus.read_i2c_block_data(address, 0x00, 2)
    finally:
        bus.close()

    raw = (data[0] << 8) | data[1]
    if raw & 0x8000:
        raw -= 0x10000
    return raw * 0.0078125
