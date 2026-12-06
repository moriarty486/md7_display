#!/usr/bin/env python3
"""
cascade_probe.py — capture a comparable Drum Looper cascade snapshot from one
MD-7 unit, for A/B comparison between units with different phase wiring.

Runs the same sequence on any unit and writes a single text file:

  0. MAC of each board (identity)
  1. Board B boot log  (CAL: sensor_dir=/FOC offsets, zero snap, detents)
  2. Board B console probe 'A'  (dir / sign / raw / foc_cal / user / v_user)
  3. M1 -> M0 link   (A drives M1 through 8 steps, B logged)
  4. M0 scrub -> M1  (A drives M0 through 4 notches, B logged)
  5. Board A looper lines during 3 and 4

Usage:
    python3 cascade_probe.py <A_port> <B_port> <C_port> <label>

Example:
    python3 cascade_probe.py /dev/cu.usbmodem101 \\
        /dev/cu.usbserial-212310 /dev/cu.usbmodem31201 working

Requires pyserial (the ESP-IDF python env has it) and esptool on PATH for MACs.
Board A must be in (or enter) Drum Looper so the cascade is enabled — the
script checks Board B's log for "Looper cascade ENABLED" and warns if absent.
"""
import re
import subprocess
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial missing — use the ESP-IDF python env")

BAUD = 115200
BOOT_CAPTURE_S = 14.0


def read_mac(port):
    try:
        out = subprocess.run(
            ["esptool.py", "--port", port, "--connect-attempts", "2",
             "read_mac"],
            capture_output=True, text=True, timeout=60).stdout
        m = re.search(r"^MAC:\s*(\S+)", out, re.M)
        return m.group(1) if m else "?"
    except Exception:
        return "?"


def drain(port, seconds):
    s = serial.Serial(port, BAUD, timeout=0.25)
    t = time.time()
    buf = []
    while time.time() - t < seconds:
        buf.append(s.read(8192).decode("utf8", "replace"))
    s.close()
    return "".join(buf)


def capture_boot(port):
    s = serial.Serial(port, BAUD, timeout=0.25)
    time.sleep(0.4)
    s.reset_input_buffer()
    s.setDTR(False)
    s.setRTS(True)
    time.sleep(0.15)
    s.setRTS(False)
    t = time.time()
    buf = []
    while time.time() - t < BOOT_CAPTURE_S:
        buf.append(s.read(8192).decode("utf8", "replace"))
    s.close()
    return "".join(buf)


def probe_frames(port):
    s = serial.Serial(port, BAUD, timeout=0.25)
    time.sleep(0.4)
    s.reset_input_buffer()
    for _ in range(2):
        s.write(b"A\n")
        time.sleep(1.2)
    txt = s.read(20000).decode("utf8", "replace")
    s.close()
    return txt


def run_cascade(a_port, b_port):
    """Drive M1 then M0 from Board A while logging Board B."""
    a = serial.Serial(a_port, BAUD, timeout=0.25)
    b = serial.Serial(b_port, BAUD, timeout=0.25)
    time.sleep(0.4)
    a.reset_input_buffer()
    b.reset_input_buffer()
    rec = []

    rec.append("--- M1 sweep (link M1->M0) ---\n")
    for deg in (22, 45, 67, 90, 112, 135, 157, 180):
        a.write(f"mb{deg}\r\n".encode())
        time.sleep(0.9)
        rec.append(b.read(20000).decode("utf8", "replace"))
    rec.append(b.read(20000).decode("utf8", "replace"))

    rec.append("\n--- M0 scrub (M0->M1) ---\n")
    for deg in (90, 180, 270, 0):
        a.write(f"ma{deg}\r\n".encode())
        time.sleep(1.6)
        rec.append(b.read(30000).decode("utf8", "replace"))
    rec.append(b.read(20000).decode("utf8", "replace"))

    a.close()
    b.close()
    return "".join(rec)


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    a_port, b_port, c_port, label = sys.argv[1:]
    out_path = f"/Users/steve/Desktop/cascade_units/{label}_unit.txt"

    parts = [f"=== {label.upper()} UNIT ===\n"]
    parts.append(f"A {a_port}  MAC {read_mac(a_port)}\n")
    parts.append(f"B {b_port}  MAC {read_mac(b_port)}\n")
    parts.append(f"C {c_port}  MAC {read_mac(c_port)}\n\n")

    print("1/5 boot log ...", flush=True)
    boot = capture_boot(b_port)
    parts.append("--- B boot ---\n" + boot + "\n")

    print("2/5 frame probe ...", flush=True)
    parts.append("--- B probe A ---\n" + probe_frames(b_port) + "\n")

    print("3/5 cascade sweeps (needs Drum Looper) ...", flush=True)
    parts.append("--- Board B cascade ---\n" + run_cascade(a_port, b_port) + "\n")

    print("4/5 Board A looper output ...", flush=True)
    parts.append("--- Board A ---\n" + drain(a_port, 4.0) + "\n")

    text = "".join(parts)
    with open(out_path, "w") as f:
        f.write(text)

    print(f"\nsaved {out_path}\n")
    print("--- key lines ---")
    keys = ("CAL:", "A: M0", "A: M1", "CASCADE:", "Looper cascade",
            "LOOPER: Step", "MAG INIT", "READY", "zero settled")
    for line in text.splitlines():
        if any(k in line for k in keys):
            print(line[:150])

    if "Looper cascade ENABLED" not in boot:
        print("\nWARNING: cascade was not enabled at boot — put Board A in "
              "Drum Looper and re-run so the sweep results are meaningful.")
    if not re.search(r"CASCADE: (link|M0 scrub)", text):
        print("\nWARNING: Board B logged no cascade activity — the sweep "
              "produced nothing to compare.")


if __name__ == "__main__":
    main()
