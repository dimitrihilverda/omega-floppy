# One file to flash at 0x0.
Import("env")
def merge(source, target, env):
    out = env.subst("$BUILD_DIR/merged.bin")
    parts = [p for a, f in env["FLASH_EXTRA_IMAGES"] for p in (a, env.subst(f))]
    env.Execute(env.VerboseAction(" ".join(
        ['"$PYTHONEXE"', '"$OBJCOPY"', "--chip esp32s3 merge_bin -o", '"%s"' % out,
         "--flash_mode dio --flash_size 4MB"] + ['"%s"' % p for p in parts] +
        ["$ESP32_APP_OFFSET", '"$BUILD_DIR/${PROGNAME}.bin"']), "Merging " + out))
env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", merge)
