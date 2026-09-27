#!/usr/bin/env python3
"""USB mic page E2E: k1(loader) + k3(mic) + k1(start/stop) + k2(back)."""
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

ak = ('BEAT_SMP', 'SIM:')
ck = ('MIC_REC', 'microphone', 'SLOT_SET', 'SLOT_BANK_LOAD', 'SD_BRIDGE: WAV bank')

def dump(name, idx, keys=None):
    for ln in bufs[name][idx:].decode(errors='replace').splitlines():
        ln = ln.strip()
        if keys is None or any(k in ln for k in keys):
            print(f"{name}> {ln}")

time.sleep(6)
print("=== 0. C boot: mic/USB status ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
dump('C', c0, ('MIC_REC', 'microphone', 'USB audio', 'usb_audio'))
print()

print("=== 1. k1: FX loader -> k3: USB mic page ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
A.write(b'k1\n'); time.sleep(1.2)
A.write(b'k3\n'); time.sleep(1.5)
dump('A', a0, ak); dump('C', c0, ck)
print()

print("=== 2. k1: START REC (+ status polls) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
A.write(b'k1\n'); time.sleep(1.0)
dump('A', a0, ak); dump('C', c0, ck)
print()

print("=== 3. record 5 s ... ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
time.sleep(5)
print()

print("=== 4. k1: STOP & SAVE -> auto bind + trim editor ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
A.write(b'k1\n'); time.sleep(5)
dump('A', a0, ak); dump('C', c0, ck)
print()

print("=== 5. k2: close trim -> loader (take should show) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
A.write(b'k2\n'); time.sleep(2.0)
dump('A', a0, ak); dump('C', c0, ck)
print()

stop = True
A.close(); C.close()
print("=== DONE ===")
