#!/usr/bin/env python3
"""Trim v5 — clean scan + trim save + persistence (no state surprises)."""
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

ak = ('SIM:', 'BEAT_SMP', 'SOUND_COMM: TRIM', 'SOUND_COMM: WAVEFORM',
      'Board C (re)booted', 'WAVEFORM timed out')

def step(desc, cmd, wait, ckeys=('WAVEFORM', 'TRIM_SET', 'Guru', 'panic')):
    a0, c0 = len(bufs['A']), len(bufs['C'])
    if cmd: A.write((cmd + '\n').encode())
    time.sleep(wait)
    print(f"--- {desc} ---")
    dump('A', a0, ak); dump('C', c0, ckeys); print()

time.sleep(0.5)
# A is in TRIM on 300 (waveform failed from the interrupted scan) → k2 closes it.
step("0. k2: close trim -> loader", 'k2', 2.0, ckeys=None)
step("1. t1: TRIM enter on 300 — full long-file scan", 't1', 13.0)

a0 = len(bufs['A'])
A.write(b't2\n'); time.sleep(1.0)
A.write(b't3\n'); time.sleep(1.0)
print("--- 2. t2 + t3 nudges ---")
dump('A', a0, ak); print()

step("3. k1: save trim -> TRIM_SET ack", 'k1', 7.0)
step("4. n1: play trimmed", 'n1', 2.0, ckeys=('SAMPLER', 'Guru'))

print("=== 5. Reset C — trim persistence proof in JSON ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
C.setDTR(False); C.setRTS(True); time.sleep(0.15); C.setRTS(False)
time.sleep(12)
dump('A', a0, ak)
dump('C', c0, ('LOAD_INFO: slot 300', 'rst:'))
print()

stop = True
A.close(); C.close()
print("=== DONE ===")
