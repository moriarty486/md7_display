#!/usr/bin/env python3
"""E2E: slot/bank decoupling — Board A (console) + Board C (logs)."""
import serial, time, threading, re

A = serial.Serial('/dev/cu.usbmodem124201', 115200, timeout=0.2)
C = serial.Serial('/dev/cu.usbmodem31201', 115200, timeout=0.2)

bufs = {'A': b'', 'C': b''}
stop = False

def reader(name, port):
    global stop
    while not stop:
        try:
            d = port.read(4096)
            if d:
                bufs[name] += d
        except Exception:
            break

threading.Thread(target=reader, args=('A', A), daemon=True).start()
threading.Thread(target=reader, args=('C', C), daemon=True).start()

def mark(name):
    return name, len(bufs[name])

def dump(name, name0, filt):
    chunk = bufs[name][name0:].decode(errors='replace')
    for ln in chunk.splitlines():
        ln = ln.strip()
        if filt(ln):
            print(f"{name}> {ln}")

af = lambda ln: any(k in ln for k in ('BEAT_SMP', 'SIM:', 'APP', 'ensure', 'prune', 'NVS:'))
cf = lambda ln: any(k in ln for k in ('SLOT_SET', 'DISPATCH', 'SAMPLER', 'LOAD_INFO', 'SD_BRIDGE'))

def step(desc, cmd, wait, filt=None):
    m = mark('A')
    m2 = mark('C')
    if cmd:
        A.write((cmd + '\n').encode())
    time.sleep(wait)
    print(f"--- {desc} ---")
    dump('A', m[1], af)
    dump('C', m2[1], cf)
    print()

time.sleep(5)   # A boot
print("=== START (A booted) ===")
dump('A', 0, af)

step("1. bm: enter B&S mode (kit restore + bank ensure + kit map)",
     'bm', 4.0)

step("2. k1: open FX loader", 'k1', 1.5)

step("3. j3: jump to slot #300 (high slot, no bank)",
     'j3', 0.8)

step("4. k1: AUX1 -> SD picker for slot 300", 'k1', 2.5)

step("5. k1: load first file -> SLOT_SET (probe only!)", 'k1', 3.5)

step("6. k2: open ASSIGN picker", 'k2', 1.5)

step("7. j3: jump to #300 in picker", 'j3', 0.8)

step("8. k1: ASSIGN slot 300 -> key 0 (prune + ensure + kit)",
     'k1', 3.0)

step("9. n1: play key C (200 ms)", 'n1', 2.5)

print("=== 10. RESET BOARD C (re-arm test) ===")
C.setDTR(False); C.setRTS(True); time.sleep(0.15); C.setRTS(False)
time.sleep(9)
m = mark('A')
dump('A', 0, af)
dump('C', 0, cf)

step("11. n1 again: key C after C-reboot re-arm", 'n1', 2.5)

stop = True
A.close(); C.close()
print("=== DONE ===")
