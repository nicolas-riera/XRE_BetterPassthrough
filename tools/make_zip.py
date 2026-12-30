"""Packs module/ + the native library into a Magisk zip (LF endings, forward slashes)."""
import pathlib, sys, zipfile
root = pathlib.Path(__file__).resolve().parent.parent
lib = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else root / "native/out/libscene_api.so"
out = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else root / "out/xre_better_passthrough.zip"
out.parent.mkdir(exist_ok=True)
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    for f in sorted((root / "module").rglob("*")):
        if f.is_file():
            z.writestr(f.relative_to(root / "module").as_posix(), f.read_bytes().replace(b"\r\n", b"\n"))
    apk = root / "out/BetterPassthrough.apk"
    if apk.exists():
        z.write(apk, "app.apk")
    z.write(lib, "system/vendor/lib64/libscene_api.so")
print(out)
