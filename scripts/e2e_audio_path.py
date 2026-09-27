#!/usr/bin/env python3
"""Verify slot-based bank loads actually LOAD (C logs 'WAV bank N preset' on
success, 'WAV not found' on failure).  A-only reset, then both-boot race."""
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

ak = ('BEAT_SMP', 'SOUND_COMM: SLOT', 'SIM:')
ck = ('SLOT_BANK_LOAD', 'SD_BRIDGE: WAV', '[SAMPLER] kit', 'SD_LOAD')

def dump(name, idx, keys=None):
    for ln in bufs[name][idx:].decode(errors='replace').splitlines():
        ln = ln.strip()
        if keys is None or any(k in ln for k in keys):
            print(f"{name}> {ln}")

def reset(ser):
    ser.setDTR(False); ser.setRTS(True); time.sleep(0.15); ser.setRTS(False)

time.sleep(6)
print("=== 1. A-only reset (C warm) — expect real bank loads ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(12)
dump('A', a0, ak); dump('C', c0, ck)
print()

print("=== 2. n1 key press x2 (audio path live) ===")
A.write(b'n1\n'); time.sleep(1.0)
A.write(b'n1\n'); time.sleep(2.0)
print()

print("=== 3. Worst-case race: A reset, C +2.5 s ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(2.5)
reset(C)
time.sleep(16)
dump('A', a0, ak); dump('C', c0, ck)
A.write(b'n1\n'); time.sleep(2.0)
print()

stop = True
A.close(); C.close()
print("=== DONE ===")
