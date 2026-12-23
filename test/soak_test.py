"""Restart the board a few times and read tracks fast and slowly: python soak_test.py [restarts] [image]
Any lost packet or stall fails. Read fast: Windows itself drops packets when a
program lets its 16 KB buffer fill (also seen with the chip's USB-Serial-JTAG unit). With an image, that is flashed at the first restart."""
import collections, struct, subprocess, sys, time
import serial
from serial.tools import list_ports
def find(vid, wait=12):
    end = time.time() + wait
    while time.time() < end:
        for p in list_ports.comports():
            if p.vid == vid: return p.device
        time.sleep(.05)
    sys.exit(f'FAIL no board {vid:04x}')
def bootloader():
    for _ in range(4):
        if any(p.vid == 0x303A for p in list_ports.comports()): break
        try:
            p = serial.Serial(find(0x1209), 1200); time.sleep(.7); p.close()
        except serial.SerialException: pass
        time.sleep(.8)
    p = find(0x303A); time.sleep(.5); return p
def tool(*a):
    r = subprocess.run(['esptool', '--chip', 'esp32s3', '--port', bootloader(), '--after', 'watchdog-reset', *a], capture_output=True, text=True)
    if r.returncode: sys.exit('FAIL esptool\n' + r.stdout[-400:])
fails = 0; first = {}
for boot in range(int(sys.argv[1]) if len(sys.argv) > 1 else 3):
    tool('write-flash', '0x0', sys.argv[2]) if boot == 0 and len(sys.argv) > 2 else tool('flash-id')
    port = find(0x1209)
    for _ in range(40):
        try: s = serial.Serial(port, 9600, timeout=.7); s.set_buffer_size(rx_size=262144); break
        except serial.SerialException: time.sleep(.05)
    def cmd(c, *a, extra=0):
        s.write(bytes([c, 2 + len(a), *a])); r = s.read(2 + extra)
        if len(r) != 2 + extra or r[0] != c: raise IOError(f'command {c}: {r}')
        return r[2:]
    t0 = time.time(); n = lost = 0; speed = []; kinds = [0, 0]
    try:
        cmd(0, 0, extra=32); cmd(16); cmd(12, 1); cmd(6, 1, 1)
        while time.time() - t0 < 9:
            t = n % 6; slow = 0; n += 1
            cmd(2, t // 2); cmd(3, t & 1)
            s.write(bytes([7, 12]) + struct.pack('<IHI', 0, 1, int(24e6 * .21)))
            if s.read(2) != b'\7\0': raise IOError('no answer to ReadFlux')
            q = time.time()
            if slow: raw = s.read_until(b'\0', 200000)
            else:
                raw = bytearray()
                while not raw.endswith(b'\0'):
                    x = s.read(max(1, s.in_waiting))
                    if not x: break
                    raw += x
                speed.append(len(raw) / (time.time() - q) / 1024)
            if not raw.endswith(b'\0'): raise IOError(f'stall after {len(raw)} bytes')
            cmd(9)
            if first.setdefault(t, bytes(raw)) != bytes(raw): lost += 1; kinds[slow] += 1
        print(f'restart {boot + 1}: {n} tracks, {lost} differ (fast {kinds[0]}, slow {kinds[1]}), {sorted(speed)[len(speed) // 2]:.0f} KB/s'); fails += lost
    except IOError as e: print(f'restart {boot + 1}: {time.time() - t0:.1f} s, track {n}: {e}'); fails += 1
    s.close()
print('PASS' if not fails else 'FAIL'); sys.exit(fails != 0)
