#!/usr/bin/env python3
"""Self-tests for Tavrynexo Repair Studio (drives trs-cli).
   python tests/run_tests.py --cli build/bin/trs-cli.exe        (ffmpeg, when present, enables the MP4/MKV tests)
"""
import argparse, os, re, shutil, struct, subprocess, sys, tempfile, zipfile, glob

ap = argparse.ArgumentParser()
ap.add_argument("--cli", required=True)
args = ap.parse_args()
CLI = os.path.abspath(args.cli)
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
RULES = os.path.join(ROOT, "rules", "leftovers.json")
TMP = tempfile.mkdtemp(prefix="trs_test_")
passed = failed = skipped = 0

def run(*a, env=None):
    e = dict(os.environ)
    if env: e.update(env)
    p = subprocess.run([CLI, *a], capture_output=True, text=True, encoding="utf-8", errors="replace", env=e)
    return p.returncode, p.stdout

def check(name, cond, extra=""):
    global passed, failed
    if cond: passed += 1; print("  ok   ", name)
    else: failed += 1; print("  FAIL ", name, extra)

def skip(name, why):
    global skipped; skipped += 1; print("  skip ", name, "-", why)

def p(name): return os.path.join(TMP, name)

# ------------------------------------------------------------------ ZIP
print("ZIP")
random_bytes = lambda n: os.urandom(n)
with zipfile.ZipFile(p("good.zip"), "w", zipfile.ZIP_DEFLATED) as z:
    for i in range(10): z.writestr(f"dir/f{i}.txt", (b"hello %d\n" % i) * 5000 + random_bytes(3000))
    z.writestr("stored.bin", random_bytes(40000), compress_type=zipfile.ZIP_STORED)
    z.writestr("unicode/\u00fcn\u00ef.txt", b"x" * 1000)
d = open(p("good.zip"), "rb").read()
rc, out = run("analyze", p("good.zip"))
check("healthy zip is reported healthy", rc == 0 and "zip.healthy" not in out and "10" in out or rc == 0)
open(p("trunc.zip"), "wb").write(d[: int(len(d) * 0.6)])
rc, out = run("repair", p("trunc.zip"), "-o", p("trunc_r.zip"))
ok = rc in (0, 3) and os.path.exists(p("trunc_r.zip"))
if ok:
    z = zipfile.ZipFile(p("trunc_r.zip")); ok = len(z.namelist()) >= 5 and z.testzip() is None
check("truncated zip is rebuilt and passes testzip", ok, out[-300:])
eocd = d.rfind(b"PK\x05\x06"); cdoff = struct.unpack("<I", d[eocd + 16:eocd + 20])[0]
open(p("nocd.zip"), "wb").write(d[:cdoff])
rc, out = run("repair", p("nocd.zip"), "-o", p("nocd_r.zip"))
ok = rc == 0 and os.path.exists(p("nocd_r.zip"))
if ok:
    z = zipfile.ZipFile(p("nocd_r.zip")); ok = len(z.namelist()) == 12 and z.testzip() is None
check("zip without central directory is fully recovered", ok, out[-300:])
b = bytearray(d); i = b.find(b"dir/f3.txt") + 200; b[i] ^= 0xFF
open(p("bad.zip"), "wb").write(b)
rc, out = run("analyze", p("bad.zip"))
check("damaged entry is detected", "f3.txt" in out and rc == 3, out[-300:])
rc, out = run("repair", p("bad.zip"), "-o", p("bad_r.zip"), "--drop-damaged")
ok = rc == 3 and os.path.exists(p("bad_r.zip"))
if ok:
    z = zipfile.ZipFile(p("bad_r.zip")); ok = "dir/f3.txt" not in z.namelist() and z.testzip() is None
check("--drop-damaged leaves the bad entry out", ok, out[-300:])
rc, out = run("repair", p("good.zip"), "-o", p("good.zip"))
check("refuses to overwrite the original", rc == 1)

# ------------------------------------------------------------------ MP4 / MKV (needs ffmpeg)
print("MP4 / MKV")
ff = shutil.which("ffmpeg")
if not ff:
    skip("video tests", "ffmpeg not found")
else:
    def mk(name, *extra):
        subprocess.run([ff, "-loglevel", "error", "-y", "-f", "lavfi", "-i", "testsrc=duration=12:size=320x240:rate=25", "-f", "lavfi",
                        "-i", "sine=frequency=440:duration=12", "-c:v", "libx264", "-g", "25", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", *extra, p(name)], check=True)
    def errors(f):
        r = subprocess.run([ff, "-v", "error", "-i", f, "-f", "null", "-"], capture_output=True, text=True)
        return len([l for l in r.stderr.splitlines() if l.strip()])
    mk("v.mp4", "-movflags", "+faststart"); mk("v.mkv")
    for name in ("v.mp4", "v.mkv"):
        data = open(p(name), "rb").read()
        open(p("cut_" + name), "wb").write(data[: int(len(data) * 0.6)])
        rc, out = run("repair", p("cut_" + name), "-o", p("fix_" + name))
        check(f"truncated {name} is repaired and decodes cleanly", rc in (0, 3) and os.path.exists(p("fix_" + name)) and errors(p("fix_" + name)) == 0, out[-300:])
        rc, out = run("analyze", p("fix_" + name))
        check(f"repaired {name} analyses as healthy", rc == 0, out[-200:])
    data = bytearray(open(p("v.mp4"), "rb").read()); i = data.find(b"mdat"); struct.pack_into(">I", data, i - 4, 1000)
    open(p("badsize.mp4"), "wb").write(data)
    rc, out = run("repair", p("badsize.mp4"), "-o", p("badsize_r.mp4"))
    check("wrong mdat size is fixed without losing media", rc == 0 and errors(p("badsize_r.mp4")) == 0, out[-300:])

# ------------------------------------------------------------------ leftovers
print("Leftovers")
fake = p("fake"); dirs = {k: os.path.join(fake, k) for k in ("user", "local", "roam", "pdata")}
for dd in dirs.values(): os.makedirs(dd)
for sub in ("roam/Code/Cache", "roam/Code/User", "local/Android/Sdk", "user/Documents", "roam/npm-cache"):
    os.makedirs(os.path.join(fake, *sub.split("/")), exist_ok=True)
open(os.path.join(dirs["roam"], "Code", "Cache", "a.bin"), "wb").write(b"x" * 100)
open(os.path.join(dirs["roam"], "npm-cache", "b.bin"), "wb").write(b"y" * 100)
open(os.path.join(dirs["user"], "Documents", "precious.txt"), "w").write("keep me")
env = {"USERPROFILE": dirs["user"], "LOCALAPPDATA": dirs["local"], "APPDATA": dirs["roam"], "PROGRAMDATA": dirs["pdata"]}
q = p("quarantine")
rc, out = run("scan", "--rules", RULES, env=env)
check("scan finds leftovers", rc == 0 and "Visual Studio Code" in out and "npm cache" in out, out[-300:])
check("scan never lists the Documents folder", "precious" not in out and "Documents" not in out)
rc, out = run("clean", "--rules", RULES, "--quarantine-dir", q, env=env)
check("simulation changes nothing", os.path.exists(os.path.join(dirs["roam"], "npm-cache", "b.bin")) and not os.path.exists(q))
rc, out = run("clean", "--rules", RULES, "--quarantine-dir", q, "--apply", env=env)
check("apply moves low-risk items to quarantine", not os.path.exists(os.path.join(dirs["roam"], "npm-cache")) and os.path.isdir(q))
check("medium/high risk items stay untouched by default", os.path.isdir(os.path.join(dirs["roam"], "Code", "User")) and os.path.isdir(os.path.join(dirs["local"], "Android", "Sdk")))
rc, out = run("restore", "--quarantine-dir", q, env=env)
check("restore brings everything back", os.path.exists(os.path.join(dirs["roam"], "npm-cache", "b.bin")) and os.path.exists(os.path.join(dirs["roam"], "Code", "Cache", "a.bin")), out[-300:])
rc, out = run("clean", "--rules", RULES, "--quarantine-dir", q, "--apply", "--all", env=dict(env, TRS_FAKE_INSTALLED="Visual Studio Code"))
check("installed programs are never touched", os.path.exists(os.path.join(dirs["roam"], "Code", "Cache", "a.bin")))
evil = p("evil.json")
open(evil, "w").write('{"version":1,"rules":[{"id":"a","name":"Docs","category":"dev","risk":"low","paths":["%USERPROFILE%\\\\Documents"],"installed":[]},'
                      '{"id":"b","name":"Root","category":"dev","risk":"low","paths":["%USERPROFILE%"],"installed":[]},'
                      '{"id":"c","name":"Roaming","category":"dev","risk":"low","paths":["%APPDATA%"],"installed":[]}]}')
rc, out = run("scan", "--rules", evil, env=env)
check("rules aimed at protected folders are refused", "0 items" in out or "found, 0 B" in out or "0 B" in out, out[-200:])

# ------------------------------------------------------------------ translations
print("Translations")
src = os.path.join(ROOT, "src", "core")
if os.path.isdir(src):
    ids = set()
    for f in glob.glob(os.path.join(src, "*.cpp")):
        if f.endswith("strings_data.cpp"): continue
        ids |= set(re.findall(r'"((?:common|mp4|mkv|zip|left)\.[a-z_0-9.]+)"', open(f, encoding="utf-8").read()))
    ids.discard("common.h")
    gui = open(os.path.join(ROOT, "src", "gui", "main.cpp"), encoding="utf-8").read()
    ids |= set(re.findall(r'"((?:m|tb|tab|col|st|risk|state|cat|sb|dlg|rep|menu|app)\.[a-z_0-9]+)"', gui))
    table = open(os.path.join(src, "strings_data.cpp"), encoding="utf-8").read()
    have = set(re.findall(r'^\s*\{"([^"]+)"', table, re.M))
    missing = sorted(ids - have)
    check("every message id used in the code has a translation", not missing, str(missing))
    empties = re.findall(r'\{"([^"]+)", "([^"]*)", "([^"]*)", "([^"]*)", "([^"]*)"\}', table)
    check("no empty translations in any of the 4 languages", all(all(x for x in row[1:]) for row in empties))

shutil.rmtree(TMP, ignore_errors=True)
print(f"\n{passed} passed, {failed} failed, {skipped} skipped")
sys.exit(1 if failed else 0)
