"""Capture the board UART without changing DTR/RTS on open."""
import argparse
from contextlib import contextmanager
import sys
import time


@contextmanager
def board_uart(port, reset=False):
    import serial
    uart = serial.Serial()
    uart.port = port
    uart.baudrate = 115200
    uart.timeout = 0.2
    uart.dtr = False
    uart.rts = False
    uart.open()
    try:
        if reset:
            uart.rts = True
            time.sleep(0.1)
            uart.rts = False
        yield uart
    finally:
        uart.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', default='COM3')
    parser.add_argument('--seconds', type=float, default=60)
    parser.add_argument('--log', default='build/device-monitor.log')
    parser.add_argument('--reset', action='store_true')
    args = parser.parse_args()
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    with board_uart(args.port, args.reset) as uart, open(args.log, 'ab') as output:
        until = time.monotonic() + args.seconds
        while time.monotonic() < until:
            chunk = uart.read(8192)
            if chunk:
                output.write(chunk)
                output.flush()
                print(chunk.decode('utf-8', errors='replace'), end='', flush=True)


if __name__ == '__main__':
    main()
