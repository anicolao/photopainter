#!/usr/bin/env python3
"""Capture the device's USB-serial console for N seconds (optionally resetting it first).
Usage: serial_log.py PORT SECONDS [--reset]"""
import sys, time, serial
port, secs = sys.argv[1], float(sys.argv[2])
s = serial.Serial(port, 115200, timeout=0.2)
if "--reset" in sys.argv:
    s.dtr = False; s.rts = True; time.sleep(0.1); s.rts = False
end = time.time() + secs
while time.time() < end:
    try:
        d = s.read(4096)
    except serial.SerialException:
        time.sleep(0.5); s.close(); s = serial.Serial(port, 115200, timeout=0.2); continue
    if d:
        sys.stdout.write(d.decode("utf-8", "replace")); sys.stdout.flush()
