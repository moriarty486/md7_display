#!/usr/bin/env python3
"""Final: loader -> trim on 300 -> scan (suppression + dense envelope) -> close."""
import serial, time, threading

A = serial.Serial('/dev/cu.usbmodem124201', 115200, timeout=0.2)
C = serial.Serial('/dev/cu.usbmodem31201', 115200, timeout=0.2)
bufs = {'A': b'', 'C': b''}
stop = False

def reader(name, port):
    while not stop:
        try:
            d = port.read(4096)
            if d: bufs[name] += d
        except Exception: break

threading.Thread(target=reader, args=('A', A), daemon=True).start()
threading.Thread(target=reader, args=('C', C), daemon=True).start()

def dump(name, idx, keys=None):
    for ln in bufs[name][idx:].decode(errors='replace').splitlines():
        ln = ln.strip()
        if keys is None or any(k in ln for k in keys):
            print(f"{name}> {ln}")

time.sleep(0.5)
ak = ('SIM:', 'BEAT_SMP', 'SOUND_COMM', 'Board C (re)booted', 'timed out')

a0, c0 = len(bufs['A']), len(bufs['C'])
A.write(b'k1\n'); time.sleep(1.2)
A.write(b'j3\n'); time.sleep(0.6)
A.write(b't1\n'); time.sleep(13.0)
print("--- k1(loader) + j3 + t1: scan on slot 300 ---")
dump('A', a0, ak)
dump('C', c0, ('WAVEFORM', 'TRIM_SET'))
print()

a0 = len(bufs['A'])
A.write(b'k2\n'); time.sleep(2.0)
print("--- k2: close trim (back to loader) ---")
dump('A', a0, ak)

stop = True
A.close(); C.close()
print("=== DONE ===")
