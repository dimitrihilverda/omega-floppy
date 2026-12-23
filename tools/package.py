"""Collect everything a release and the web flasher need into one folder.

    python tools/package.py merged.bin dist v1.0

merged.bin is the complete image (flashed at 0x0). It is cut into parts for the web
flasher, so that an update leaves the saved settings alone."""
import json, pathlib, shutil, sys, zipfile
KIND, TITLE = 'floppy', 'OMEGA-Floppy'
# name, start, end (None: to the end); 0x9000-0xDFFF holds the settings and is never written
PARTS = [('bootloader', 0, 0x8000), ('partitions', 0x8000, 0x9000), ('otadata', 0xE000, 0x10000), ('app', 0x10000, None)]
image, out, tag = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3]
stick = pathlib.Path(__file__).resolve().parent.parent / 'stick'
out.mkdir(parents=True, exist_ok=True)

data = image.read_bytes()
assert data[0] == 0xE9 and data[0x8000:0x8002] == b'\xaa\x50' and data[0x10000] == 0xE9, 'not a merged ESP32-S3 image'
shutil.copy(image, out / f'omega-{KIND}.merged.bin')
parts = []
for name, start, end in PARTS:
    chunk = data[start:end]
    if name == 'bootloader': chunk = chunk.rstrip(b'\xff')
    chunk += b'\xff' * (-len(chunk) % 16)
    file = f'omega-{KIND}-{name}.bin'
    (out / file).write_bytes(chunk)
    parts.append({'path': f'{file}?v={tag}', 'offset': start})
manifest = {'name': TITLE, 'version': tag, 'new_install_prompt_erase': True,
            'builds': [{'chipFamily': 'ESP32-S3', 'parts': parts}]}
(out / f'manifest-{KIND}.json').write_text(json.dumps(manifest, indent=2) + '\n', newline='\n')

with zipfile.ZipFile(out / f'omega-{KIND}-stick.zip', 'w', zipfile.ZIP_DEFLATED) as z:
    for p in sorted(p for p in stick.rglob('*') if p.is_file()):
        rel = p.relative_to(stick).as_posix()
        z.writestr(rel, p.read_bytes().replace(b'\r\n', b'\n'))           # AmigaDOS and amiberry want LF
        if p.suffix == '.cfg': z.writestr(rel[:-4] + '.adf', bytes(901120))   # the empty disk that makes it a menu item
for p in sorted(out.iterdir()): print(f'{p.stat().st_size:>9}  {p.name}')
