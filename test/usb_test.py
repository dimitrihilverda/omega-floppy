"""Read the whole disk back from the real board: python usb_test.py [COMx] [adf]"""
import re, struct, sys, time
import serial
from serial.tools import list_ports
port = sys.argv[1] if len(sys.argv) > 1 else next(p.device for p in list_ports.comports() if (p.vid, p.pid) == (0x1209, 0x4D69))
adf = open(sys.argv[2] if len(sys.argv) > 2 else 'disk/test.adf', 'rb').read()
s = serial.Serial(port, 9600, timeout=2)
def stream():                        # fast: Windows drops packets when its 16 KB buffer fills
    r = bytearray()
    while not r.endswith(b'\0'):
        x = s.read(max(1, s.in_waiting))
        if not x: break
        r += x
    return bytes(r)
def cmd(c, *a, extra=0):
    s.write(bytes([c, 2 + len(a), *a]))
    r = s.read(2 + extra)
    assert len(r) == 2 + extra and r[0] == c, (c, r)
    return r[1], r[2:]
ack, info = cmd(0, 0, extra=32)
hz = struct.unpack_from('<I', info, 4)[0]
print(f'{port}: firmware {info[0]}.{info[1]}, {hz} Hz, model {info[8]}.{info[9]}')
cmd(16); cmd(14, 1); cmd(12, 1); cmd(6, 1, 1)
for _ in range(20):                  # after a swap the drive is empty until it was looked at, and 1 s more
    if cmd(20, 34, extra=1)[1][0]: break
    time.sleep(.2); cmd(2, 1); cmd(2, 0)
print('disk present', cmd(20, 34, extra=1)[1][0], 'write enabled', cmd(20, 28, extra=1)[1][0])
SYNC = f'{0x44894489:032b}'
def lng(bits, p, gap):
    return (int(bits[p:p+32], 2) & 0x55555555) << 1 | int(bits[p+gap:p+gap+32], 2) & 0x55555555
good = total = 0; t0 = time.time()
for t in range(160):
    cmd(2, t // 2); cmd(3, t & 1)
    s.write(bytes([7, 12]) + struct.pack('<IHI', 0, 1, int(hz * 0.21)))
    assert s.read(2) == b'\7\0'
    raw = stream(); total += len(raw)
    assert cmd(9)[0] == 0
    flux = re.sub(rb'\xff\x01....', b'', raw[:-1], flags=re.S)
    bits = ''.join('0' * (round(b * 500000 / hz) - 1) + '1' for b in flux)
    ok = set()
    for m in re.finditer(f'(?={SYNC})', bits):
        p = m.start() + 32
        if p + 512 + 8192 > len(bits): continue
        i = lng(bits, p, 32); n = i >> 8 & 255
        if i >> 16 != 0xFF00 | t or n > 10: continue
        d = b''.join(struct.pack('>I', lng(bits, p + 448 + 32 * k, 4096)) for k in range(128))
        if d == adf[(t * 11 + n) * 512:][:512]: ok.add(n)
    good += len(ok) == 11
    if len(ok) < 11: print(f'  at {time.time() - t0:.1f} s, {len(raw)} bytes, {sum(flux) // 48} cells')
    if len(ok) < 11: print('track', t, sorted(ok))
dt = time.time() - t0
cmd(6, 1, 0)
print(f'{good}/160 tracks good, {dt:.1f} s, {total/dt/1024:.0f} KB/s')
sys.exit(good != 160)
