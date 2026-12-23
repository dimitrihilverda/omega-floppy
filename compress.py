# The pages go into flash gzipped; edit web/*.html, not the .gz files.
Import("env")
import gzip, pathlib
for p in pathlib.Path(env.subst("$PROJECT_DIR"), "web").glob("*.html"):
    data = gzip.compress(p.read_bytes(), 9, mtime=0)
    out = p.with_name(p.name + ".gz")
    if not out.exists() or out.read_bytes() != data:
        out.write_bytes(data)
