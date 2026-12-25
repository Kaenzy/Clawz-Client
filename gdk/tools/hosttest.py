"""Checks the client in the test host (tools/hosttest.cpp), without the game. Needs "<version>\\Dll\\build.bat host" and
"gdk\\tools\\hosttest.bat" first. The client's data folder is a temporary one, the user's config is never touched.
  python gdk/tools/hosttest.py <version> blur [shots dir]      the motion blur world pass: UI pixels, all styles, frame shapes, resize, unload
  python gdk/tools/hosttest.py <version> modules               every module's page and switch, and the saved config
  python gdk/tools/hosttest.py <version> resolution            the resolution changes while the menu is open: picture, cursor, dragging, new swap chain
  python gdk/tools/hosttest.py <version> exit                  closing the game while the client is loaded
  python gdk/tools/hosttest.py <version> shots <dir> <name=cmd;cmd;...> ...   clawz.page commands, then a screenshot per name"""
import glob, os, re, subprocess, sys, tempfile, time
import numpy as np
from PIL import Image

GDK = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION = sys.argv.pop(1)  # game version = folder
BIN = os.path.join(os.path.dirname(GDK), VERSION, "bin")


class Host:
    def __init__(self, debug=False):
        self.tmp = tempfile.TemporaryDirectory(prefix="clawz-host-", ignore_cleanup_errors=True)
        self.dir = os.path.join(self.tmp.name, "Clawz", VERSION)
        os.makedirs(self.dir)
        env = dict(os.environ, LOCALAPPDATA=self.tmp.name)
        exe = os.path.join(GDK, "bin", "clawz-hosttest.exe")
        self.p = subprocess.Popen([exe, glob.glob(os.path.join(BIN, "Clawz*-host.dll"))[0], VERSION] + (["debug"] if debug else []), env=env)
        end = time.time() + 20
        while "hooks installed" not in self.log() and time.time() < end and self.p.poll() is None:
            time.sleep(0.1)
        time.sleep(1.0)

    def text(self, name):
        try:
            return open(os.path.join(self.dir, name), encoding="utf-8", errors="replace").read()
        except OSError:
            return ""

    def log(self): return self.text("clawz.log")

    def put(self, name, text, wait):
        path = os.path.join(self.dir, name)
        with open(path + ".tmp", "w", encoding="utf-8") as f:
            f.write(text)
        os.replace(path + ".tmp", path)
        end = time.time() + 5
        while os.path.exists(path) and time.time() < end:
            time.sleep(0.03)
        time.sleep(wait)

    def page(self, cmd, wait=0.1): self.put("clawz.page", cmd, wait)
    def mode(self, mode, yaw=90, forward=0, wait=0.6): self.put("host.cmd", f"{mode} {yaw} {forward}", wait)

    def shot(self, save=None):
        bmp = os.path.join(self.dir, "clawz-shot.bmp")
        if os.path.exists(bmp):
            os.remove(bmp)
        self.put("clawz.shot", "", 0.15)
        for _ in range(40):
            if os.path.exists(bmp) and "screenshot saved" in self.log():
                break
            time.sleep(0.1)
        im = Image.open(bmp).convert("RGB")
        im.load()
        if save:
            im.save(save)
        return np.asarray(im).astype(int)

    def close(self):
        self.put("clawz.unload", "", 2.5)
        self.put("host.cmd", "quit 0 0", 0)
        try:
            code = self.p.wait(10)
        except subprocess.TimeoutExpired:
            self.p.kill()  # our own process
            code = "hung"
        return code


def ui_errors(a):
    """Pixels that break "UI untouched, nothing of it in the world": opaque parts exact, translucent = half world
    + half magenta, and no red outside the UI (the world never has more red than green)."""
    h, w, _ = a.shape
    m = np.zeros((h, w), bool)
    m[h // 2 - 1:h // 2 + 1, w // 2 - 10:w // 2 + 10] = m[h // 2 - 10:h // 2 + 10, w // 2 - 1:w // 2 + 1] = m[h - 60:h - 10, w // 2 - 200:w // 2 + 200] = True
    glass = np.zeros((h, w), bool)
    y0, y1 = int(h / 2 - 150 + .5), int(h / 2 + 150 + .5)
    glass[y0:y1, 100:500] = True
    red = a[..., 0] - a[..., 1]
    edge = np.zeros((h, w), bool)  # half-pixel edges of the panel at odd heights
    edge[y0 - 1:y0 + 1, 100:500] = edge[y1 - 1:y1 + 1, 100:500] = True
    opaque = (np.abs(a - [255, 0, 255]).max(-1) > 1) & m
    leak = (red > 6) & ~m & ~glass & ~edge
    thin = glass & ~edge & (a[..., 0] < 126)  # the panel is at least half magenta everywhere
    return int(opaque.sum()), int(leak.sum()), int(thin.sum())


def detail(a):
    """Steepness of the ground's edges, 0..58 (its checkerboard is 58 levels apart): sharp > 40, blurred < 35."""
    h, w, _ = a.shape
    return float(np.percentile(np.abs(np.diff(a[int(h * .6):int(h * .92), int(w * .3):int(w * .97), 1], axis=1)), 99.8))


def blur(part, out):
    host, bad = Host(debug=True), 0
    if out:
        os.makedirs(out, exist_ok=True)
    for m in ("Watermark", "Module List"):
        host.page(f"set:{m}/Enabled=0", 0)
    host.page("close", 0), host.page("set:Motion Blur/Amount=100", 0)

    def check(name, low=0.0, high=200.0, ui=True):
        nonlocal bad
        time.sleep(0.4)
        a = host.shot(os.path.join(out, name + ".png") if out else None)
        e, d = ui_errors(a), detail(a)
        ok = (e == (0, 0, 0) or not ui) and low <= d <= high
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {name:18} " + (f"ui wrong {e[0]}, leaked {e[1]}, panel {e[2]}, " if ui else "") + f"detail {d:.2f}", flush=True)
        return d

    check("off-" + part, 40)
    host.page("set:Motion Blur/Enabled=1")
    if part == "styles":
        for i, s in enumerate(("camera", "hybrid", "cinematic", "classic", "natural")):
            host.page(f"set:Motion Blur/Style={i}"), check(s + "-turning", 2, 35)
        host.page("set:Motion Blur/Style=2")
        host.mode("ui", 0, 12), check("cinematic-moving", 2, 50)
        host.mode("ui", 0, 0), check("cinematic-still", 40)
        host.page("set:Motion Blur/Style=4")
        host.mode("ui", 0, 12), check("natural-moving", 2, 56)
        host.mode("ui", 0, 0), check("natural-still", 40)
    else:
        host.mode("noui"), check("noui", 2, 35, ui=False)
        host.mode("merged", wait=2), check("merged", 2, 35)
        host.mode("target", wait=2), check("ui-on-target", 2, 35)  # the UI has a target of its own, put on the back buffer afterwards
        host.mode("repaint", wait=2), check("repaint", 2, 35)  # the real game: the UI's list paints the world again before the UI
        host.mode("layers", wait=3), check("layers", 2, 35)  # 1.26.51: world and UI in several lists on one target
        host.mode("layers2", wait=3), check("layers-no-clear", 2, 35)
        host.mode("msaa", wait=6), check("anti-aliasing", 2, 35)
        host.mode("resize", wait=1), check("resized", 2, 35)
        host.mode("resize", wait=1), check("resized-back", 2, 35)
        host.mode("direct", wait=6), check("direct", 2, 45, ui=False)  # no image of the world: the finished frame is blurred
        host.mode("resize", wait=1), check("found-again", 2, 35)
        host.page("set:Motion Blur/Keep HUD sharp=0"), host.page("set:Motion Blur/Style=3")
        soft = ui_errors(host.shot())
        print("HUD with Trails and Keep HUD sharp off:", soft), (bad := bad + (soft[0] < 500))
    host.page("blurstats", 0.3)
    code = host.close()
    log, hl = host.log(), host.text("host.log")
    print("\n".join(l for l in log.splitlines() if any(k in l for k in ("blurstats:", "no place", "place image", "that place", "on the screen, looking", "isn.t on the screen", "world pass before", "the screen is", "FAIL", "watchdog"))))
    print("\n".join(l for l in hl.splitlines() if not l.startswith("mode")))
    bad += code != 0 or "severity" in hl or "client unloaded" not in hl
    print(f"{part}: exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def modules():
    """Every module's page and switch, twice, with the client's own HUD drawn; then the saved config: one line per setting."""
    host = Host()
    names = re.findall(r"module (.+?): ready", host.log())
    host.page("hudedit")
    for n in names:
        host.page("toggle:" + n, 0.02), host.page(n, 0.05)
        if host.p.poll() is not None:
            print("DIED at", n)
            return 1
    host.page("close", 3.0)  # the config is saved 2 s after a change
    host.shot()
    for n in names:
        host.page("toggle:" + n, 0)
    code = host.close()
    keys, dup = set(), []
    section = ""
    for line in host.text("clawz.cfg").splitlines():
        if line.startswith("["):
            section = line
        elif "=" in line:
            k = section + line.split("=")[0]
            dup += [k] if k in keys else []
            keys.add(k)
    bad = [l for l in host.log().splitlines() if "watchdog" in l or "crash" in l.lower()]
    print(f"{len(names)} modules, {len(keys)} saved settings, twice: {dup}, log: {bad}, exit {code}")
    return bool(dup or bad or code)


def clicks():
    """The same clicks on two mouse devices, reading by reading: each must count once."""
    host = Host()
    host.page("clicktest", 0.5)
    code = host.close()
    line = next((l for l in host.log().splitlines() if "test: clicks" in l), "no answer")
    ok = "clicks 7 left, 5 right" in line and "down 0 0" in line and not code
    print(line, "OK" if ok else "WRONG")
    return not ok


def resolution():
    """What a player does after changing the resolution: the menu has to be drawn, whole, under the cursor, and draggable."""
    import ctypes
    from ctypes import wintypes
    user = ctypes.windll.user32
    host, bad = Host(), 0
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)
    def each(h, _):
        pid, title = wintypes.DWORD(), ctypes.create_unicode_buffer(64)
        user.GetWindowThreadProcessId(h, ctypes.byref(pid)), user.GetWindowTextW(h, title, 64)
        if pid.value == host.p.pid and title.value == "Clawz test host":
            found.append(h)
        return True
    user.EnumWindows(each, 0)
    window = found[0]

    def mouse(msg, x, y):
        user.PostMessageW(wintypes.HWND(window), msg, 0, (int(y) & 0xFFFF) << 16 | int(x) & 0xFFFF)
        time.sleep(0.06)

    def panel():
        host.page("panelpos", 0.1)
        return [float(v) for v in re.findall(r"test: panel (.+)", host.log())[-1].replace("scale", "").replace("picture", "").replace("clip", "").split()]

    host.page("Fullbright", 0.8)
    win = [1920, 1009]
    steps = [("start", None), ("size 1280 720", 1), ("size 1024 768", 1), ("size 800 600", 1), ("size 2560 1440", 1), ("picture 1280 720", 0),
             ("chain 1600 900", 1), ("window 0 0", 0), ("size 1280 720", 1)]
    for step, moves_window in steps:
        if moves_window is not None:
            m, w, h = step.split()
            before = panel()  # a button held while the resolution changes: its release never arrives
            mouse(0x200, 5, 5), mouse(0x201, 5, 5)
            host.mode(m, w, h, 0.8)
            if moves_window:
                win = [int(w), int(h)]
        x, y, pw, ph, scale, dw, dh, *clip = panel()
        if host.p.poll() is not None:
            print("BAD", step, "the host ended:", host.text("host.log").splitlines()[-1])
            return 1
        shot = host.shot()
        errs = []
        if moves_window is not None and "window" not in step and (x < 0 or y < 0 or x + pw > dw or y + ph > dh):
            errs.append("menu not fully in the picture")
        if shot.shape[:2] != (int(dh), int(dw)):
            errs.append(f"drawn into {shot.shape}")
        # The menu may only end at the picture's own edges.
        if clip[0] > max(x, 0) + 1 or clip[1] > max(y, 0) + 1 or clip[2] < min(x + pw, dw) - 1 or clip[3] < min(y + ph, dh) - 1:
            errs.append("menu cut off at " + ",".join(f"{v:.0f}" for v in clip))
        # Grab the panel's empty top edge and pull; the menu must follow the cursor one to one.
        kx, ky = win[0] / dw, win[1] / dh
        gx, gy, dx, dy = x + pw * 0.5, y + 7 * scale, -60, 40
        mouse(0x202, 5, 5), mouse(0x200, gx * kx, gy * ky), mouse(0x201, gx * kx, gy * ky)
        for i in range(1, 9):
            mouse(0x200, (gx + dx * i / 8) * kx, (gy + dy * i / 8) * ky)
        time.sleep(0.3)
        nx, ny, *_ = panel()
        mouse(0x202, (gx + dx) * kx, (gy + dy) * ky)
        if abs(nx - x - dx) > 3 or abs(ny - y - dy) > 3:
            errs.append(f"dragged by {dx},{dy} but moved {nx - x:.0f},{ny - y:.0f}")
        bad += bool(errs)
        print(f"{'BAD' if errs else 'ok '} {step:18} picture {dw:.0f}x{dh:.0f} window {win[0]}x{win[1]} menu {pw:.0f}x{ph:.0f} (x{scale:.2f}) {'; '.join(errs)}", flush=True)
    code = host.close()
    hl = host.text("host.log")
    print("\n".join(l for l in host.log().splitlines() if "swap chain" in l or "watchdog" in l))
    bad += code != 0 or "client unloaded" not in hl
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def leave():
    """The game is closed with the client still in it: must be a clean exit, not a crash."""
    host = Host()
    host.put("host.cmd", "quit 0 0", 0)
    code = host.p.wait(20) & 0xFFFFFFFF
    print(f"closing the game with the client loaded: exit 0x{code:08X}, {'OK' if not code else 'CRASH'}")
    return bool(code)


def shots(out, items):
    os.makedirs(out, exist_ok=True)
    host = Host()
    host.mode("noui", 0)
    for item in items:
        name, cmds = item.split("=", 1)
        for c in cmds.split(";"):
            host.page(c)
        time.sleep(0.5)
        host.shot(os.path.join(out, name + ".png"))
        print(name, flush=True)
    code = host.close()
    print("\n".join(l for l in host.log().splitlines() if "FAIL" in l or "watchdog" in l), "exit", code)
    return code != 0


if __name__ == "__main__":
    if sys.argv[1] == "shots":
        sys.exit(shots(sys.argv[2], sys.argv[3:]))
    if sys.argv[1] == "clicks":
        sys.exit(clicks())
    if sys.argv[1] == "resolution":
        sys.exit(resolution())
    if sys.argv[1] == "exit":
        sys.exit(leave())
    if sys.argv[1] == "modules":
        sys.exit(modules())
    if sys.argv[1] in ("styles", "shapes"):
        sys.exit(blur(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None))
    runs = [subprocess.Popen([sys.executable, __file__, VERSION, part] + sys.argv[2:], stdout=subprocess.PIPE, text=True) for part in ("styles", "shapes")]
    for r in runs:
        print(r.communicate()[0])
    sys.exit(any(r.returncode for r in runs))
