"""Capture the board UART without changing DTR/RTS on open."""
import argparse
import sys
import time
import serial

parser = argparse.ArgumentParser()
parser.add_argument('--port', default='COM3')
parser.add_argument('--seconds', type=float, default=60)
parser.add_argument('--log', default='build/device-monitor.log')
parser.add_argument('--reset', action='store_true')
args = parser.parse_args()
sys.stdout.reconfigure(encoding='utf-8', errors='replace')
uart = serial.Serial()
uart.port = args.port
uart.baudrate = 115200
uart.timeout = 0.2
uart.dtr = False
uart.rts = False
uart.open()
try:
    if args.reset:
        uart.dtr = False
        uart.rts = True
        time.sleep(0.1)
        uart.rts = False
    with open(args.log, 'ab') as output:
        until = time.monotonic() + args.seconds
        while time.monotonic() < until:
            chunk = uart.read(8192)
            if chunk:
                output.write(chunk)
                output.flush()
                print(chunk.decode('utf-8', errors='replace'), end='', flush=True)
finally:
    uart.close()
