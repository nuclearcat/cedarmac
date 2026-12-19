"""Read a private log or reset and sample one ESP32 over a serial port."""
import time
from contextlib import contextmanager


def read_port(port, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        yield port.readline().decode(errors="replace")


@contextmanager
def lines(args):
    if args.log:
        with open(args.log, encoding="utf-8", errors="replace") as log:
            yield log
    else:
        import serial
        with serial.Serial(args.port, 115200, exclusive=True, timeout=0.5) as port:
            port.dtr = False
            port.reset_input_buffer()
            port.rts = True
            time.sleep(0.12)
            port.rts = False
            yield read_port(port, args.timeout)
