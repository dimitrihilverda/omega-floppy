"""The commands of the Gotek touchscreen against a real board: python test/fleet_test.py <address> <disk.adf>
Puts disks in the drive; the disk from the NAS that was in it goes back at the end."""
import json, socket, struct, sys, time, urllib.parse, urllib.request, zlib
ip, adf = sys.argv[1], open(sys.argv[2], 'rb').read()
assert len(adf) == 901120
def http(path, form=None):
    data = urllib.parse.urlencode(form).encode() if form is not None else None
    return json.load(urllib.request.urlopen(f'http://{ip}{path}', data, timeout=30))
def talk(data, want, wait=30):
    with socket.create_connection((ip, 3333), 8) as s:
        s.settimeout(wait); s.sendall(data); got = b''
        while len(got) < want:
            b = s.recv(want - len(got))
            if not b: break
            got += b
        return got, s
cmd = lambda c, more=b'': b'\xff' * 4 + bytes([c]) + more
def check(what, ok, more=''):
    print('ok  ' if ok else 'FAIL', what, more); bad.append(what) if not ok else None
bad = []
before = http('/api/drive/source')['df0']['nas']
udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); udp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); udp.bind(('', 51703)); udp.settimeout(1)
def hello(sec, disk=None):
    end = time.time() + sec; last = None
    while time.time() < end:
        try: b, a = udp.recvfrom(2000)
        except socket.timeout: continue
        if a[0] == ip: last = (len(b), json.loads(b))     # every one comes twice, so older ones wait here too
        if last and disk in (None, last[1]['disk']): return last
    return last
print('beacon:', hello(14))
check('claim', talk(cmd(0x0A, bytes(6) + b'\0\x04Test'), 1)[0] == b'\1')
check('name', talk(cmd(0x06, bytes([14]) + b'Fleet - Disk 1'), 1)[0] == b'\1')
t = time.time(); r, _ = talk(struct.pack('>I', len(adf)) + adf, 5); dt = time.time() - t
st = http('/status')
check('push', r[:1] == b'\1' and struct.unpack('<I', r[1:])[0] == st['load_id'], f'{len(adf)/dt/1000:.0f} KB/s')
check('name in the drive', st['name'] == 'Fleet - Disk 1.adf' and st['loaded'], st['name'])
b = hello(14, st['name']); check('beacon follows', bool(b) and b[1]['disk'] == st['name'] and b[1]['load_id'] == st['load_id'], b and f'{b[0]} bytes')
r, _ = talk(cmd(0x01) , 238); check('no saves', len(r) == 238 and r[:4] == b'SV1\0' and r[8:14] == struct.pack('<IH', 901120, 220) and not any(r[14:234]) and struct.unpack('<I', r[234:])[0] == zlib.crc32(r[14:234]))
r, _ = talk(cmd(0x02), 21); check('state', len(r) == 21 and r[:3] == b'ST\1' and struct.unpack('<I', r[3:7])[0] == st['load_id'])
check('stays protected', talk(cmd(0x10, b'\0'), 1)[0] == b'\0')
check('wrong size refused', talk(struct.pack('>I', 1000) + bytes(1000), 1)[0] == b'\0')
if http('/status').get('df1', {}).get('on'):
    a = http('/status')
    check('choose DF1', talk(cmd(0x11, b'\1'), 1)[0] == b'\1' and talk(cmd(0x11, b'\2'), 1)[0] == b'\0')
    talk(cmd(0x06, bytes([14]) + b'Fleet - Disk 2'), 1)
    r, _ = talk(struct.pack('>I', len(adf)) + adf, 5); s = http('/status')
    check('disk in DF1, DF0 untouched', r[:1] == b'\1' and struct.unpack('<I', r[1:])[0] == s['df1']['load_id'] and s['df1']['name'] == 'Fleet - Disk 2.adf' and s['load_id'] == a['load_id'] and s['name'] == a['name'])
    time.sleep(3); udp.settimeout(.01)
    try:
        while udp.recvfrom(2000): pass                    # older ones
    except socket.timeout: udp.settimeout(1)
    b = hello(14); j = b[1]
    check('its keys', j['df1'] == 1 and j['loaded1'] and j['disk1'] == s['df1']['name'] and j['load_id1'] == s['df1']['load_id'] and j['wp1'] and j['stored1'] and b[0] < 600, f'{b[0]} bytes')
    r, _ = talk(cmd(0x12, b'\1'), 238); check('no saves of DF1', len(r) == 238 and struct.unpack('<I', r[4:8])[0] == s['df1']['load_id'])
    check('eject DF1 only', talk(cmd(0x13, b'\1'), 1)[0] == b'\1' and not http('/status')['df1']['mounted'] and http('/status')['loaded'])
    r, _ = talk(struct.pack('>I', len(adf)) + adf, 5); st = http('/status'); check('the choice was for one disk', r[:1] == b'\1' and not st['df1']['mounted'] and st['load_id'] != a['load_id'])
else: check('no DF1', talk(cmd(0x11, b'\1'), 1)[0] == b'\0')
check('unknown command refused', talk(cmd(0x77, b'\1'), 1)[0] == b'\0')
with socket.create_connection((ip, 3333), 8) as s: s.sendall(struct.pack('>I', len(adf)) + adf[:200000])
time.sleep(3); s2 = http('/status'); half = not s2['loaded'] if s2.get('df1', {}).get('on') else s2['load_id'] == st['load_id'] and s2['name'] == st['name']
check('half a disk: with two drives an empty drive, with one the old disk', half)
r, _ = talk(struct.pack('>I', len(adf)) + adf, 5); check('and the next one comes in', r[:1] == b'\1')
check('eject', talk(cmd(0x03), 1)[0] == b'\1' and not http('/status')['loaded'])
if before: check('the disk of before is back', http('/api/dav/load', {'path': before})['loaded'], before.split('/')[-1])
s = http('/status'); print('heap', s['heap'], 'psram', s['psram'], 'fleet', s['fleet'], 'held', s['held'], 'up', s['uptime'])
print('FAILED: ' + ', '.join(bad) if bad else 'ALL OK'); sys.exit(bool(bad))
