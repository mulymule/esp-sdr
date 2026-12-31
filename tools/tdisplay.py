#!/usr/bin/env python3
"""Read the standalone analyser status and optionally save its exact framebuffer."""
import argparse
from pathlib import Path
import struct
import time
import zlib

from check_spectrum import command, exact


def png(width, height, pixels):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))

    rows = bytearray()
    for index, (word,) in enumerate(struct.iter_unpack('<H', pixels)):
        if index % width == 0:
            rows.append(0)  # no PNG row filter
        rows.extend(((word >> 11) * 255 // 31, ((word >> 5) & 63) * 255 // 63, (word & 31) * 255 // 31))
    header = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + chunk(b'IDAT', zlib.compress(rows))
            + chunk(b'IEND', b''))


def main():
    import serial
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True)
    parser.add_argument('--png', type=Path)
    parser.add_argument('--mode', type=str.upper,
                        choices=('SPECTRUM', 'MENU', 'BLE', 'TYPES', 'MAKERS', 'CHANNELS', 'PEAKS', 'SUBGHZ',
                                 'SWEEP', 'PULSES', 'BURST', 'LOGIC', 'DC'))
    parser.add_argument('--radio', action='store_true', help='show aggregate BLE counters on radio-tools builds')
    args = parser.parse_args()
    port = serial.Serial(port=None, baudrate=2000000, timeout=3, write_timeout=2)
    port.dtr = port.rts = False
    port.port = args.port
    with port:
        # After reset the native USB FIFO may still contain a partial boot
        # log. Do not send SYNC: a normal host command suspends the display.
        time.sleep(0.1)
        port.reset_input_buffer()
        port.write(b'LCD?\n')
        response = port.read_until(b'\n', 512)
        status = response[response.rfind(b'LCD '):].decode('ascii', 'replace').split()
        if len(status) != 9 or status[0] != 'LCD':
            raise SystemExit(f'Expected T-Display firmware, got {response!r}')
        try:
            if args.mode:
                if command(port, 'LCDMODE ' + args.mode) != 'OK':
                    raise SystemExit('Mode unavailable. Check the firmware build.')
                command(port, 'RELEASE')
                time.sleep(0.4)
                status = command(port, 'LCD?').split()
            keys = ('error', 'local', 'MHz', 'span', 'frozen', 'frames', 'snapshots', 'failures')
            print(' '.join(f'{key}={value}' for key, value in zip(keys, status[1:])))
            if args.radio or args.mode:
                radio = command(port, 'RADIO?')
                if radio.startswith(('RADIO SUBGHZ ', 'RADIO SWEEP ', 'RADIO PULSES ')):
                    radio = command(port, 'SUB?')
                elif radio.startswith(('RADIO BURST ', 'RADIO LOGIC ', 'RADIO DC ')):
                    radio = command(port, 'PROBE?')
                print(radio)
            if args.png:
                header = command(port, 'LCDSHOT').split()
                if header[:3] != ['RGB565', '320', '170'] or len(header) != 4:
                    raise SystemExit(f'No standalone frame available ({header!r}). Release the viewer and retry.')
                data = exact(port, 320 * 170 * 2)
                if zlib.crc32(data) != int(header[3], 16):
                    raise SystemExit('Framebuffer CRC mismatch')
                args.png.write_bytes(png(320, 170, data))
        finally:
            command(port, 'RELEASE')


if __name__ == '__main__':
    main()
