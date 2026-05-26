#!/usr/bin/env python3
"""
Decode hex-encoded BMP streamed from ESP32 over serial.

Usage:
    # Option A: Pipe from idf.py monitor (capture all output, then decode)
    idf.py monitor 2>&1 | tee serial.log
    python3 scripts/screen_capture_decode.py serial.log screenshot.bmp

    # Option B: Read directly from serial port (UART passthrough)
    python3 scripts/screen_capture_decode.py /dev/ttyUSB0 screenshot.bmp

    # Option C: Read from stdin
    cat serial_capture.txt | python3 scripts/screen_capture_decode.py - screenshot.bmp
"""

import sys
import re
import time

MARKER_START = b"<<<BMP_START>>>"
MARKER_END   = b"<<<BMP_END>>>"

def extract_bmp_hex(data: bytes):
    """Find markers and extract the hex-encoded BMP between them."""
    start = data.find(MARKER_START)
    if start == -1:
        return None

    end = data.find(MARKER_END, start + len(MARKER_START))
    if end == -1:
        return None

    # Extract content between markers (excluding the markers themselves)
    content = data[start + len(MARKER_START):end]

    # First line is the size in hex (8 chars)
    lines = content.strip().split(b'\n')
    if len(lines) < 2:
        return None

    try:
        expected_size = int(lines[0].strip(), 16)
    except ValueError:
        return None

    # Remaining lines are hex-encoded BMP data
    hex_data = b''.join(line.strip() for line in lines[1:])

    try:
        bmp_data = bytes.fromhex(hex_data.decode('ascii'))
    except (ValueError, UnicodeDecodeError):
        return None

    if len(bmp_data) != expected_size:
        print(f"Warning: expected {expected_size} bytes, got {len(bmp_data)}", file=sys.stderr)

    return bmp_data


def decode_from_file(input_path: str, output_path: str):
    """Read from a captured log file and extract BMP."""
    with open(input_path, 'rb') as f:
        data = f.read()

    bmp = extract_bmp_hex(data)
    if bmp is None:
        print("Error: No valid BMP frame found in input.", file=sys.stderr)
        sys.exit(1)

    with open(output_path, 'wb') as f:
        f.write(bmp)

    print(f"Saved {len(bmp)} bytes → {output_path}")


def decode_from_serial(port: str, output_path: str, timeout: float = 15.0):
    """Read from serial port until a complete BMP frame is received."""
    try:
        import serial
    except ImportError:
        print("Error: pyserial not installed. Run: pip3 install pyserial", file=sys.stderr)
        print("Or decode from a file instead: python3 screen_capture_decode.py <file> <output>", file=sys.stderr)
        sys.exit(1)

    ser = serial.Serial(port, baudrate=115200, timeout=1.0)
    print(f"Connected to {port}, waiting for BMP capture...")
    print("(Trigger screen_capture() on the ESP32 within {:.0f}s)".format(timeout))

    buffer = b""
    start_time = time.time()

    while time.time() - start_time < timeout:
        chunk = ser.read(4096)
        if chunk:
            buffer += chunk

        # Check for marker end
        if MARKER_END in buffer:
            bmp = extract_bmp_hex(buffer)
            if bmp:
                with open(output_path, 'wb') as f:
                    f.write(bmp)
                print(f"Saved {len(bmp)} bytes → {output_path}")
                ser.close()
                return

    ser.close()
    print("Error: Timed out waiting for BMP frame.", file=sys.stderr)
    if buffer:
        print(f"Captured {len(buffer)} bytes of serial data without finding markers.", file=sys.stderr)
    sys.exit(1)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)

    source = sys.argv[1]
    output = sys.argv[2]

    if source == '-':
        # Read from stdin
        data = sys.stdin.buffer.read()
        bmp = extract_bmp_hex(data)
        if bmp is None:
            print("Error: No valid BMP frame found on stdin.", file=sys.stderr)
            sys.exit(1)
        with open(output, 'wb') as f:
            f.write(bmp)
        print(f"Saved {len(bmp)} bytes → {output}")
    elif source.startswith('/dev/') or source.startswith('COM'):
        # Serial port
        decode_from_serial(source, output)
    else:
        # File
        decode_from_file(source, output)


if __name__ == '__main__':
    main()
