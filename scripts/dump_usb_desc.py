#!/usr/bin/env python3
"""Dump the full USB descriptor tree of the AB13X mic (001f:0b21).

Run with the mic plugged into the Mac:
    DYLD_LIBRARY_PATH=/opt/homebrew/lib \
        ~/.espressif/python_env/idf5.5_py3.9_env/bin/python3 \
        scripts/dump_usb_desc.py

Prints every configuration / interface (incl. alternate settings) /
endpoint with its raw bytes so the interface numbers, alt layout and
endpoint addresses are all visible.
"""

import sys

try:
    import usb.core
except ImportError:
    sys.exit("pyusb required")

VID, PID = 0x001F, 0x0B21

dev = usb.core.find(idVendor=VID, idProduct=PID)
if dev is None:
    sys.exit("mic 001f:0b21 not found on this Mac — plug it in first")

print(f"Device {VID:04x}:{PID:04x}")
print(f"  bcdUSB     : 0x{dev.bcdUSB:04x}")
print(f"  bDeviceClass: 0x{dev.bDeviceClass:02x} "
      f"sub=0x{dev.bDeviceSubClass:02x} proto=0x{dev.bDeviceProtocol:02x}")
print(f"  bNumConfigurations: {dev.bNumConfigurations}")
print(f"  Manufacturer: {dev.manufacturer!r}  Product: {dev.product!r}")
print()

for cfg in dev:
    total = cfg.wTotalLength
    print(f"Configuration {cfg.bConfigurationValue}: total {total} bytes, "
          f"{cfg.bNumInterfaces} interfaces, self-powered={cfg.bmAttributes & 0x40 != 0}")
    print()
    # interface numbers may repeat with different alt settings
    for intf in cfg:
        class_names = {1: "AUDIO", 3: "HID", 0xEF: "MISC"}
        sub_names = {
            (1, 1): "AUDIO_CONTROL", (1, 2): "AUDIO_STREAMING",
            (1, 3): "MIDI_STREAMING",
        }
        cname = class_names.get(intf.bInterfaceClass, str(intf.bInterfaceClass))
        sname = sub_names.get((intf.bInterfaceClass, intf.bInterfaceSubClass),
                              str(intf.bInterfaceSubClass))
        print(f"  Interface {intf.bInterfaceNumber} alt {intf.bAlternateSetting}: "
              f"class={cname} sub={sname} proto=0x{intf.bInterfaceProtocol:02x} "
              f"endpoints={intf.bNumEndpoints}")
        for ep in intf:
            xfer = ep.bmAttributes & 0x03
            xfer_name = {0: "CTRL", 1: "ISOC", 2: "BULK", 3: "INTR"}.get(xfer, "?")
            direction = "IN " if ep.bEndpointAddress & 0x80 else "OUT"
            print(f"      EP 0x{ep.bEndpointAddress:02x} [{direction}] "
                  f"{xfer_name} MPS={ep.wMaxPacketSize} interval={ep.bInterval} "
                  f"usage=0x{(ep.bmAttributes >> 4) & 0x03:02x}")
    print()

# Raw config bytes for anything pyusb doesn't surface (class-specific
# descriptors like UAC AC header / AS general / format type).
cfg = dev[0]
raw = cfg.extra_descriptors if hasattr(cfg, "extra_descriptors") else None
try:
    raw = dev.ctrl_transfer(0x80, 6, 0x0200, 0, cfg.wTotalLength)
    print(f"Raw configuration descriptor ({len(raw)} bytes):")
    for off in range(0, len(raw), 16):
        chunk = raw[off:off + 16]
        print("  " + " ".join(f"{b:02x}" for b in chunk))
except Exception as exc:  # noqa: BLE001
    print(f"raw descriptor read failed: {exc}")
