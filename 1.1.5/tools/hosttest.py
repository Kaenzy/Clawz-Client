"""Runs the 1.1.5 client (Dll\\build.bat dev) in the test host, opens every page and unloads it again.
  python tools/hosttest.py                        check: every module page opens, no lock or key text, config saved, clean unload
  python tools/hosttest.py shots <dir> <page> ... a screenshot per clawz.page command ("tab:6", "Zoom", ...)"""
import os, re, shutil, subprocess, sys, tempfile, time

GAME = os.path.expandvars(r"%APPDATA%\.minecraft_bedrock\versions\1.1.5.0\Minecraft.Windows.exe")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

class Host:
    def __init__(self, seconds=60):
        self.dir = tempfile.mkdtemp(prefix="clawz115-")  # laid out like the UWP package's data folder
        self.temp = os.path.join(self.dir, "AC", "Temp")
        self.state = os.path.join(self.dir, "LocalState")
        os.makedirs(self.temp), os.makedirs(self.state)
        dll = os.path.join(self.dir, "Clawz-test.dll")
        if b"clawz.page" not in open(os.path.join(ROOT, "bin", "Clawz115.dll"), "rb").read(): raise SystemExit("bin\\Clawz115.dll is a release build: run Dll\\build.bat dev first")
        shutil.copy(os.path.join(ROOT, "bin", "Clawz115.dll"), dll)
        self.p = subprocess.Popen([os.path.join(ROOT, "bin", "clawz-hosttest.exe"), dll, str(seconds), GAME],
                                  env=dict(os.environ, TMP=self.temp, TEMP=self.temp), stdout=subprocess.PIPE, text=True)
        self.wait(lambda: "hooks installed" in self.log())
        time.sleep(1)

    def log(self):
        try: return open(os.path.join(self.temp, "clawz.log"), encoding="utf-8", errors="replace").read()
        except OSError: return ""

    def wait(self, done, seconds=15):
        end = time.time() + seconds
        while not done():
            if time.time() > end or self.p.poll() is not None: self.p.kill(); raise SystemExit(f"timed out or ended ({self.p.returncode})\n{self.log()[-2500:]}\n{self.p.stdout.read()[-1500:]}")
            time.sleep(0.05)

    def page(self, command):
        path = os.path.join(self.temp, "clawz.page")
        with open(path + ".new", "w", encoding="utf-8") as f: f.write(command)
        os.replace(path + ".new", path)
        self.wait(lambda: not os.path.exists(path))

    def shot(self, out):
        from PIL import Image
        bmp, flag = os.path.join(self.temp, "clawz-shot.bmp"), os.path.join(self.temp, "clawz.shot")
        if os.path.exists(bmp): os.remove(bmp)
        open(flag, "w").close()
        self.wait(lambda: os.path.exists(bmp) and not os.path.exists(flag))
        time.sleep(0.2)
        Image.open(bmp).convert("RGB").save(out)

    def close(self):
        open(os.path.join(self.temp, "clawz.unload"), "w").close()
        out = self.p.communicate(timeout=30)[0].strip()
        log = self.log()
        shutil.rmtree(self.dir, ignore_errors=True)
        return self.p.returncode, out, log

if len(sys.argv) > 1 and sys.argv[1] == "shots":
    h = Host()
    for i, page in enumerate(sys.argv[3:]):
        h.page(page)
        time.sleep(1.2)
        h.shot(os.path.join(sys.argv[2], f"{i}.png"))
    print(h.close()[:2])
else:
    h = Host()
    modules = re.findall(r"module (.+?): (ready|NOT FOUND)", h.log())
    for name, _ in modules: h.page(name), time.sleep(0.05)
    for tab in range(9): h.page(f"tab:{tab}"), time.sleep(0.2)
    h.page("hudedit"), time.sleep(0.5) # draws every HUD element (hidden without a world)
    h.page("set:Zoom/Zoom level=7")
    cfg = os.path.join(h.state, "clawz.cfg")
    h.wait(lambda: os.path.exists(cfg) and "Zoom level=7" in open(cfg, encoding="utf-8").read())
    code, out, log = h.close()
    ready = sum(state == "ready" for _, state in modules)
    bad = [l for l in log.splitlines() if re.search(r"activation:|subscription|integrity|update:|exception|crash", l, re.I)]
    print(f"{len(modules)} modules ({ready} found in the game's code), {out}, exit {code}, bad log lines: {bad}")
    print("not found:", [name for name, state in modules if state != "ready"])
    print("OK" if modules and code == 0 and not bad else "FAILED")
