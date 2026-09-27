#!/usr/bin/env python3
"""Cold-boot sync repro: A first, C +2.5 s later (worst-case race), then
power-cycle order, then A-only.  Watch: C guard log, A retries, sync, banks."""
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
ck = ('SLOT_LIST', 'DISPATCH: SD_LOAD', '[SAMPLER] kit', 'load_info:')

def dump(name, idx, keys=None):
    for ln in bufs[name][idx:].decode(errors='replace').splitlines():
        ln = ln.strip()
        if keys is None or any(k in ln for k in keys):
            print(f"{name}> {ln}")

def reset(ser):
    ser.setDTR(False); ser.setRTS(True); time.sleep(0.15); ser.setRTS(False)

time.sleep(6)
print("=== SCENARIO 1: A reset now, C reset +2.5 s later (worst-case race) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(2.5)
reset(C)
time.sleep(16)
dump('A', a0, ak); dump('C', c0, ck)
A.write(b'n1\n'); time.sleep(2.0)
print()

print("=== SCENARIO 2: both reset together (C +0.3 s) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(C)
time.sleep(0.3)
reset(A)
time.sleep(14)
dump('A', a0, ak); dump('C', c0, ck)
print()

print("=== SCENARIO 3: A-only reset (C warm) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(10)
dump('A', a0, ak); dump('C', c0, ck)
print()

stop = True
A.close(); C.close()
print("=== DONE ===")
