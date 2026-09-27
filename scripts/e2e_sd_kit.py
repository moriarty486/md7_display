#!/usr/bin/env python3
"""SD-kit verification: NVS rollback + kit lives in load_info.json.
1) A reset → kit GET → (first time: NVS→SD migration + NVS retire) → banks.
2) Assign (k2/k1) → KIT_SET saved.
3) C reset → boot parse prints 'kit: ...' (persistence proof) → A re-syncs."""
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

ak = ('BEAT_SMP', 'SOUND_COMM: KIT', 'SOUND_COMM: SLOT', 'NVS')
ck = ('KIT_GET', 'KIT_SET', 'kit:', 'SLOT_BANK_LOAD', 'SD_BRIDGE: WAV bank', 'SD_BRIDGE: WAV not')

def dump(name, idx, keys=None):
    for ln in bufs[name][idx:].decode(errors='replace').splitlines():
        ln = ln.strip()
        if keys is None or any(k in ln for k in keys):
            print(f"{name}> {ln}")

def reset(ser):
    ser.setDTR(False); ser.setRTS(True); time.sleep(0.15); ser.setRTS(False)

time.sleep(6)
print("=== 1. RESET A — kit from SD (first run: NVS migration) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(11)
dump('A', a0, ak); dump('C', c0, ck)
print()

print("=== 2. Assign key0 -> its slot (KIT_SET to SD) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
A.write(b'k2\n'); time.sleep(1.5)
A.write(b'k1\n'); time.sleep(2.5)
dump('A', a0, ak); dump('C', c0, ck)
print()

print("=== 3. RESET C — boot parse shows persisted kit ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(C)
time.sleep(12)
dump('C', c0, ck); dump('A', a0, ak)
A.write(b'n1\n'); time.sleep(2.0)
print()

print("=== 4. RESET A again — pure SD kit, no NVS ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(10)
dump('A', a0, ak); dump('C', c0, ck)
print()

stop = True
A.close(); C.close()
print("=== DONE ===")
