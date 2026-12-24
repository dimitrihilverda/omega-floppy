"""Both drives of one board at the same time: python test/two_drives_test.py COMx a.adf COMy b.adf [rounds]"""
import os, subprocess, sys
pa, a, pb, b = sys.argv[1:5]; bad = 0
for _ in range(int(sys.argv[5]) if len(sys.argv) > 5 else 1):
    test = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'usb_test.py')
    both = [subprocess.Popen([sys.executable, test, p, f], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) for p, f in ((pa, a), (pb, b))]
    for p in both:
        try: out = p.communicate(timeout=50)[0]
        except subprocess.TimeoutExpired: p.kill(); out = p.communicate()[0] + 'hangs'
        print(' | '.join(out.strip().splitlines()[-2:])[-300:]); bad += p.returncode != 0
print('FAILED' if bad else 'ALL OK'); sys.exit(bad > 0)
