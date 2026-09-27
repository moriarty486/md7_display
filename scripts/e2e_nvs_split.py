#!/usr/bin/env python3
"""NVS-split verification: map in NVS v5, names synced from SD via SLOT_LIST."""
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

ak = ('BEAT_SMP', 'SOUND_COMM: SLOT', 'SIM:', 'restored mode', 'NVS')
ck = ('SLOT_LIST', 'DISPATCH: SD_LOAD', 'DISPATCH: SAMPLER_KIT', '[SAMPLER] kit', 'LOAD_INFO: load_info')

def dump(name, idx, keys=None):
    for ln in bufs[name][idx:].decode(errors='replace').splitlines():
        ln = ln.strip()
        if keys is None or any(k in ln for k in keys):
            print(f"{name}> {ln}")

def reset(ser):
    ser.setDTR(False); ser.setRTS(True); time.sleep(0.15); ser.setRTS(False)

time.sleep(6)   # both boards boot after flash
print("=== 0. baseline after flash ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
time.sleep(2)
dump('A', a0, ak); dump('C', c0, ck); print()

print("=== 1. RESET A — boot: NVS map restore + SD name sync ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(9)
dump('A', a0, ak); dump('C', c0, ck); print()

print("=== 2. Assign key0 to its slot again (forces v5 NVS save) ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
A.write(b'k2\n'); time.sleep(2.0)      # kit -> picker
A.write(b'k1\n'); time.sleep(2.0)      # assign
dump('A', a0, ak); dump('C', c0, ck); print()

print("=== 3. RESET A — expect 'kit map restored (v5)' + sync + bank loads ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(A)
time.sleep(9)
dump('A', a0, ak); dump('C', c0, ck); print()

print("=== 4. RESET C — A re-arm + name re-sync + bank reload ===")
a0, c0 = len(bufs['A']), len(bufs['C'])
reset(C)
time.sleep(11)
dump('A', a0, ak); dump('C', c0, ck); print()

stop = True
A.close(); C.close()
print("=== DONE ===")
