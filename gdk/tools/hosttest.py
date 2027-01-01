"""Checks the client in the test host (tools/hosttest.cpp), without the game. Needs "<version>\\Dll\\build.bat host" and
"gdk\\tools\\hosttest.bat" first. The client's data folder is a temporary one, the user's config is never touched.
  python gdk/tools/hosttest.py <version> blur [shots dir]      the motion blur world pass: UI pixels, all styles, frame shapes, resize, unload
  python gdk/tools/hosttest.py <version> modules               every module's page and switch, and the saved config
  python gdk/tools/hosttest.py <version> resolution            the resolution changes while the menu is open: picture, cursor, dragging, new swap chain
  python gdk/tools/hosttest.py <version> waypoints [shots dir] the waypoint editor: add by coordinates, rename, delete, by mouse and keyboard
  python gdk/tools/hosttest.py <version> discord               the Discord status, against a pipe of its own
  python gdk/tools/hosttest.py <version> menukey               the menu key does not open the menu while typing in the game
  python gdk/tools/hosttest.py <version> centermouse           Center Mouse: only when the game lets go of the mouse, never the real one
  python gdk/tools/hosttest.py <version> snaplook              Snaplook: the view while its key is held, with Freelook, in the chat, switched off
  python gdk/tools/hosttest.py <version> visibility            HUD Visibility: every place, exceptions, the hide key, saved configs, what is really drawn
  python gdk/tools/hosttest.py <version> crosshair [<dir>]     the pixel editor: every tool with real clicks, saving, configs, what is drawn in the world
  python gdk/tools/hosttest.py <version> skins [<dir>]         Skin Stealer: its list (made up players), wearing, taking off, the saved files
  python gdk/tools/hosttest.py <version> texthotkeys [<dir>]   Text Hotkeys: its editor, its file, what the keys send
  python gdk/tools/hosttest.py <version> unlock                Unlock FPS replaces the swap chain: picture, resizes, the game's next chain, unload
  python gdk/tools/hosttest.py <version> d3d11 <any of these except blur>   the same in a D3D11 game whose Windows has a broken d3d12.dll
  python gdk/tools/hosttest.py <version> d3d11 picture         there: our drawing leaves the game's picture alone, motion blur, unload
  python gdk/tools/hosttest.py <version> d3d11 world           there: motion blur between world and HUD, in a frame like the game's
  python gdk/tools/hosttest.py <version> exit                  closing the game while the client is loaded
  python gdk/tools/hosttest.py <version> shots <dir> <name=cmd;cmd;...> ...   clawz.page commands, then a screenshot per name"""
import atexit, glob, os, re, shutil, subprocess, sys, tempfile, time
import numpy as np
from PIL import Image

GDK = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION = sys.argv.pop(1)  # game version = folder
D3D11 = sys.argv[1:2] == ["d3d11"]
if D3D11:
    del sys.argv[1]
BIN = os.path.join(os.path.dirname(GDK), VERSION, "bin")


class Host:
    def __init__(self, debug=False):
        self.tmp = tempfile.TemporaryDirectory(prefix="clawz-host-", ignore_cleanup_errors=True)
        self.dir = os.path.join(self.tmp.name, "Clawz", VERSION)
        os.makedirs(self.dir)
        env = dict(os.environ, LOCALAPPDATA=self.tmp.name)
        exe = os.path.join(GDK, "bin", "clawz-hosttest.exe")
        if D3D11:
            exe = shutil.copy(os.path.join(GDK, "bin", "clawz-hosttest11.exe"), self.tmp.name)
            with open(os.path.join(os.environ["SystemRoot"], "System32", "d3d12.dll"), "rb") as good, open(os.path.join(self.tmp.name, "d3d12.dll"), "wb") as broken:
                broken.write(good.read(50000))
        self.p = subprocess.Popen([exe, glob.glob(os.path.join(BIN, "Clawz*-host.dll"))[0], VERSION] + (["debug"] if debug else []), env=env)
        atexit.register(lambda: self.p.poll() is None and self.p.kill())  # a test that stops with an error leaves no host behind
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

    def switch(self, mode):
        """To a mode that draws the world into another depth image: the client needs some seconds to find it (it says so)."""
        found = lambda: len(re.findall(r"depth12: depth image .*(?:before a clear|as it is)", self.log()))
        before, start = found(), time.time()
        self.mode(mode, 90, 0)
        while found() == before and time.time() < start + 20:
            time.sleep(0.1)
        print(f"{mode}: depth {'found after %.1f s' % (time.time() - start) if found() > before else 'NOT FOUND'}")
        time.sleep(1.0)

    def frames(self, count, most=60):
        """Waits until that many frames were drawn: with other programs running they take far longer than usual."""
        start = last = time.time()
        while count > 0 and time.time() < start + most:
            self.page("fps", 0.5)
            fps, now = re.findall(r"fps: ([\d.]+)", self.log()), time.time()
            count, last = count - (float(fps[-1]) * (now - last) if fps else 0), now
        print(f"waited {time.time() - start:.1f} s for frames{'' if count <= 0 else ': NOT ENOUGH'}")

    def shot(self, save=None):
        bmp = os.path.join(self.dir, "clawz-shot.bmp")
        if os.path.exists(bmp):
            os.remove(bmp)
        saved = self.log().count("screenshot saved")
        self.put("clawz.shot", "", 0.15)
        for _ in range(80):  # the log line comes after the file is closed
            if self.log().count("screenshot saved") > saved:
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
            print("hung after:", *self.log().splitlines()[-6:], self.text("host.log")[-300:], sep="\n")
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


def detail(a, left=.3):
    """Steepness of the ground's edges, 0..58 (its checkerboard is 58 levels apart): sharp > 40, blurred < 35."""
    h, w, _ = a.shape
    return float(np.percentile(np.abs(np.diff(a[int(h * .6):int(h * .92), int(w * left):int(w * .97), 1], axis=1)), 99.8))


def player(a):
    """The same for the striped player in the middle (modes f5 and mob): sharp > 150."""
    h, w, _ = a.shape
    return float(np.percentile(np.abs(np.diff(a[int(h * .53):int(h * .64), int(w * .48):int(w * .52), 1], axis=1)), 95))


def hand(a):
    """And for the hand (mode mobmsaa)."""
    h, w, _ = a.shape
    return float(np.percentile(np.abs(np.diff(a[int(h * .64):int(h * .73), int(w * .36):int(w * .44), 1], axis=1)), 95))


def blur(part, out):
    host, bad = Host(debug=True), 0
    if out:
        os.makedirs(out, exist_ok=True)
    for m in ("Watermark", "Module List"):
        host.page(f"set:{m}/Enabled=0", 0)
    host.page("close", 0), host.page("set:Motion Blur/Amount=100", 0)

    def check(name, low=0.0, high=200.0, ui=True, sharp=None, held=False):
        nonlocal bad
        time.sleep(0.4)
        a = host.shot(os.path.join(out, name + ".png") if out else None)
        e, d = ui_errors(a), detail(a, .3 if sharp is None else .6)  # the ground beside the player
        ok = (e == (0, 0, 0) or not ui) and low <= d <= high
        who = ""
        if sharp is not None:
            p = player(a)
            ok, who = ok and (p > 150) == sharp, f", player {p:.0f} ({'sharp' if sharp else 'blurred'} expected)"
        if held:
            p = hand(a)
            ok, who = ok and p > 150, who + f", hand {p:.0f}"
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {name:18} " + (f"ui wrong {e[0]}, leaked {e[1]}, panel {e[2]}, " if ui else "") + f"detail {d:.2f}" + who, flush=True)
        return d

    check("off-" + part, 40)
    start = time.time()
    host.page("set:Motion Blur/Enabled=1")
    while "depth12: world pass before" not in host.log() and time.time() < start + 10:  # without blur until its place is found
        time.sleep(0.05)
    print(f"blur's place: {'found after %.1f s' % (time.time() - start) if 'depth12: world pass before' in host.log() else 'NOT FOUND'}")
    if part == "styles":
        for i, s in enumerate(("camera", "hybrid", "cinematic", "classic", "natural")):
            host.page(f"set:Motion Blur/Style={i}"), check(s + "-turning", 2, 35)
        host.page("set:Motion Blur/Style=2")
        host.mode("ui", 0, 12), check("cinematic-moving", 2, 50)
        host.mode("ui", 0, 0), check("cinematic-still", 40)
        host.page("set:Motion Blur/Style=4")
        host.mode("ui", 0, 12), check("natural-moving", 2, 56)
        host.mode("ui", 0, 0), check("natural-still", 40)
        # third person: the player stays sharp in the blurred world; first person: walking leaves a mob sharp, turning blurs it
        host.mode("f5", 0, 0), check("f5-still", 40, sharp=True)
        host.mode("f5", 90, 0), check("f5-turning", 2, 35, sharp=True)
        host.mode("f5", 0, 12), check("f5-moving", 2, 56, sharp=True)
        host.mode("mob", 0, 12), check("mob-moving", 2, 56, sharp=True)
        host.mode("mob", 90, 0), check("mob-turning", 2, 35, sharp=False)
        # the same with anti-aliasing, where the game makes no copy of its depth
        host.switch("f5msaa"), check("f5-turning-aa", 2, 35, sharp=True)
        host.mode("f5msaa", 0, 12), check("f5-moving-aa", 2, 56, sharp=True)
        # no longer third person: the pass has to find another place first, about a second without blur
        host.mode("mobmsaa", 0, 12, 2.5), check("mob-moving-aa", 2, 56, sharp=True, held=True)
        host.mode("mobmsaa", 90, 0), check("mob-turning-aa", 2, 35, sharp=False, held=True)
        # the world in an image and with a depth of its own (seen on 1.26.71)
        host.switch("f5own"), check("f5-turning-own", 2, 35, sharp=True)
        host.mode("f5own", 0, 12), check("f5-moving-own", 2, 56, sharp=True)
        host.mode("mobown", 0, 12), check("mob-moving-own", 2, 56, sharp=True, held=True)
        host.mode("mobown", 90, 0), check("mob-turning-own", 2, 35, sharp=False, held=True)
        for i, s in enumerate(("camera", "hybrid", "cinematic")):  # the hand stays sharp in every style
            host.page(f"set:Motion Blur/Style={i}"), check(s + "-hand", 2, 35, sharp=False, held=True)
        host.page("set:Motion Blur/Style=4", 0.5)
        # looking down: fewer draws in the world than into the other depth image; the hand must not start to blur
        host.mode("mobownfew", 90, 0, 1.5), check("mob-turning-down", 2, 35, sharp=False, held=True)
        host.mode("f5ownfew", 90, 0, 1.5), check("f5-turning-down", 2, 35, sharp=True)
        # the game moved this depth image before: the hand is only sharp once it has stayed where it is for 300 frames
        host.mode("ui", 90, 0, 3), host.switch("mobownfew"), host.frames(400), check("found-looking-down", 2, 35, sharp=False, held=True)
    else:
        host.mode("noui"), check("noui", 2, 35, ui=False)
        host.mode("merged", wait=2), check("merged", 2, 35)
        host.mode("target", wait=2), check("ui-on-target", 2, 35)  # the UI has a target of its own, put on the back buffer afterwards
        host.mode("repaint", wait=2), check("repaint", 2, 35)  # the real game: the UI's list paints the world again before the UI
        host.mode("layers", wait=3), check("layers", 2, 35)  # 1.26.51: world and UI in several lists on one target
        host.mode("fade", wait=3), host.mode("crosshair", wait=5), check("crosshair-in-front", 2, 35)  # a menu fades out while it is looked up; first person, looked up anew (no depth clear as in "layers"): the place must not be behind it
        host.mode("layers2", wait=3), check("layers-no-clear", 2, 35)
        host.mode("msaa", wait=6), check("anti-aliasing", 2, 35)
        host.mode("resize", wait=1), check("resized", 2, 35)
        host.mode("resize", wait=1), check("resized-back", 2, 35)
        host.mode("direct", wait=9), check("direct", 2, 45, ui=False)  # no image of the world: the finished frame is blurred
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
    def fps():
        host.page("fps", 0.1)
        return float(re.findall(r"fps: ([\d.]+)", host.log())[-1])
    time.sleep(1.5)  # counted over half a second
    free = fps()
    host.page("set:Pause FPS Limit/Max FPS=15", 0), host.page("pausetest:1", 1.8)  # the host itself runs at about 35
    paused = fps()
    host.page("set:Pause FPS Limit/After=5", 0), host.page("pausetest:2", 2.0)  # the player is at it: full speed for 5 s
    there = fps()
    time.sleep(5.0)
    left = fps()
    host.page("set:Pause FPS Limit/Enabled=0", 1.8)
    off = fps()
    host.page("set:Pause FPS Limit/Enabled=1", 0), host.page("pausetest:0", 0)
    limited = max(paused, left) < 16 and min(free, off, there) > 22
    print(f"pause limit: {free:.0f} fps, paused in another window {paused:.0f}, at the pause screen {there:.0f}, 5 s without input {left:.0f}, module off {off:.0f}: {'ok' if limited else 'BAD'}")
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
    return bool(dup or bad or code or not limited)


def clicks():
    """The same clicks on two mouse devices, reading by reading: each must count once, and none made in another window, the chat or the inventory."""
    host = Host()
    host.page("clicktest", 0.5)
    # A held key shows on the HUD in the world, not while a cursor is there (chat, screens).
    host.mode("noui", 0)
    for c in ("set:Watermark/Enabled=0", "set:Module List/Enabled=0", "set:Keystrokes/Enabled=1", "close"): host.page(c, 0.3)
    def shown(command):
        host.page(command, 0.6)
        return host.shot()
    idle, chat, world = shown("keyup:87"), shown("keydown:87"), shown("inworld")
    diff = [int((abs(p - idle).max(axis=2) > 40).sum()) for p in (chat, world)]  # pixels
    keys = diff[0] < 50 and diff[1] > 400
    print(f"held key: chat {diff[0]}, world {diff[1]}: {'OK' if keys else 'WRONG'}")
    code = host.close()
    line = next((l for l in host.log().splitlines() if "test: clicks" in l), "no answer")
    other = next((l for l in host.log().splitlines() if "test: other window" in l), "no answer")
    chat = "test: chat: quiet 1, held click ignored 1" in host.log()
    print(other, "| chat and inventory quiet:", chat)
    ok = "clicks 8 left, 6 right" in line and "down 0 0" in line and "8 left, 5 right" in other and \
         "released 1, quiet 1, counts again 1" in other and chat and not code
    side = "test: mouse keys 1" in host.log()
    print("side buttons as keys:", "OK" if side else "WRONG")
    print(line, "OK" if ok else "WRONG")
    return not (ok and keys and side)


def menukey():
    """The menu key opens the menu in the world, but not while it may be typed into the game; it closes it everywhere."""
    host, bad = Host(), 0

    def press(what, vk, opens):
        nonlocal bad
        before = host.log().count("menu: ")
        host.page(f"press:{vk}", 0.5)
        lines = [l for l in host.log().splitlines() if "menu: " in l][before:]
        got = lines[-1].endswith("open") if lines else False
        ok = got == opens
        if got:  # the same key closes it again, wherever it is
            host.page(f"press:{vk}", 0.5)
            ok = ok and host.log().rstrip().count("menu: closed") > 0 and [l for l in host.log().splitlines() if "menu: " in l][-1].endswith("closed")
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {what:34} {'opens' if got else 'stays closed'}", flush=True)
    host.page("close", 0.5)
    host.page("menukey:75", 0.2)
    press("K, title or pause screen", 75, False)
    host.page("typing:1", 0.2), press("K, chat", 75, False)
    host.page("inworld", 0.2), press("K, in the world", 75, True)
    host.page("menukey:161", 0.2), host.page("cursor", 0.2)
    press("Right Shift, chat", 161, False)
    host.page("typing:0", 0.2), press("Right Shift, title or pause", 161, True)
    host.page("inworld", 0.2), press("Right Shift, in the world", 161, True)
    code = host.close()
    print(f"exit {code}; {'ALL OK' if not bad and not code else str(bad) + ' BAD'}")
    return bad or code


def centermouse():
    """The mouse goes to the middle once when the game lets go of it, not when it takes it, and not with the module off."""
    host, bad = Host(), 0

    def check(what, page, want):
        nonlocal bad
        before = host.log().count("mouse to the middle")
        host.page(page, 0.3)
        got = host.log().count("mouse to the middle") - before
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {what:34} {got}", flush=True)
    host.page("grab:1", 0.3), check("off: a screen opens", "grab:0", 0)
    host.page("set:Center Mouse/Enabled=1", 0.3)
    check("on: back to the world", "grab:1", 0)
    check("a screen opens", "grab:0", 1)
    check("another screen after it", "grab:0", 0)
    host.page("grab:1", 0.3), check("the next one", "grab:0", 1)
    host.page("grab:1", 0.3), host.page("set:Center Mouse/Enabled=0", 0.3), check("off again", "grab:0", 0)
    code = host.close()
    print(f"exit {code}; {'ALL OK' if not bad and not code else str(bad) + ' BAD'}")
    return bad or code


def crosshair(out=None):
    host, bad = Host(), 0
    mouse = window_mouse(host)
    if out:
        os.makedirs(out, exist_ok=True)

    def check(what, got, want):
        nonlocal bad
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {what:34} {got if got == want else f'{got}, not {want}'}", flush=True)

    def state():
        """Canvas place and the picture as {(x, y): color}, from the middle."""
        host.page("crosshairpixels", 0.15)
        x, y, cell, size, colors, code = re.findall(r"crosshair: canvas (\d+) (\d+) pixel (\d+), (\d+);([^;]*);(\S+)", host.log())[-1]
        size, colors, cells = int(size), colors.split(","), []
        for count, c in re.findall(r"(\d*)(\D)", code):
            cells += [None if c == "." else colors["abcdefghijklmnopqrstuvwxyz".index(c)]] * int(count or 1)
        return int(x), int(y), int(cell), size, {(i % size - size // 2, i // size - size // 2): c for i, c in enumerate(cells) if c}

    def drag(points, right=False):
        x, y, cell, size, _ = state()
        px = [(x + (a + size // 2) * cell + cell // 2, y + (b + size // 2) * cell + cell // 2) for a, b in points]
        mouse(0x200, *px[0]), mouse(0x200, *px[0]), mouse(0x204 if right else 0x201, *px[0])
        for q in px[1:]:
            time.sleep(0.1), mouse(0x200, *q)
        time.sleep(0.1), mouse(0x205 if right else 0x202, *px[-1])
        time.sleep(0.2)

    def click(x, y):
        mouse(0x200, x, y), mouse(0x200, x, y), mouse(0x201, x, y), mouse(0x202, x, y)
        time.sleep(0.3)
    white, cross = "FFFFFFFF", {(a * s, 0) for a in range(2, 6) for s in (1, -1)} | {(0, a * s) for a in range(2, 6) for s in (1, -1)}
    host.page("set:Custom Crosshair/Enabled=1"), host.page("set:Custom Crosshair/Style=5"), host.page("Custom Crosshair", 0.5), host.page("crosshairedit", 0.6)
    if out:
        host.shot(os.path.join(out, "editor.png"))
    x, y, cell, size, pic = state()
    check("a cross to begin with", (size, set(pic)), (15, cross))
    side = size * cell
    undo, clear = (x + side // 4, y + side + 28), (x + side * 3 // 4, y + side + 28)
    click(*clear), check("clear", state()[4], {})
    click(*undo), check("undo", set(state()[4]), cross)
    click(*clear), drag([(-3, -3)]), check("one pixel", state()[4], {(-3, -3): white})
    drag([(-3, -3), (3, 3)]), check("a fast stroke has no holes", set(state()[4]), {(i, i) for i in range(-3, 4)})
    drag([(0, 0)], right=True), check("right click erases", (0, 0) in state()[4], False)
    click(*undo), check("undo a stroke", (0, 0) in state()[4], True)

    # The column beside the canvas (menu at its normal size).
    tool, color, mirror, canvas, start = 449, 488, 527, 567, 607
    click(*clear), click(1273, mirror), drag([(2, 3)]), check("mirror: sides", set(state()[4]), {(2, 3), (-2, 3)})
    click(1343, mirror), drag([(2, 3)]), check("mirror: all", set(state()[4]), {(a, b) for a in (2, -2) for b in (3, -3)})
    click(1204, mirror), click(1300, start)
    ring = set(state()[4])
    check("start with a circle", (len(ring) > 20, {(-a, b) for a, b in ring} == ring, (0, 0) in ring), (True, True, False))
    click(1189, color), click(1343, tool), drag([(0, 0)])
    pic = state()[4]
    check("fill stays inside", (pic.get((0, 0)) not in (None, white), (7, 7) in pic, {pic[p] for p in ring}), (True, False, {white}))
    click(1274, tool), drag([(0, 0)]), check("erase tool", (0, 0) in state()[4], False)
    before = state()[4]
    click(1343, canvas), check("bigger canvas", (state()[3], state()[4] == before), (31, True))
    if out:
        host.shot(os.path.join(out, "canvas31.png"))
    drag([(15, 15), (15, 14)], right=True), click(1204, tool), drag([(-15, -15)]), check("corner", (-15, -15) in state()[4], True)
    click(1204, canvas), check("smaller canvas cuts", (state()[3], state()[4] == before), (15, True))
    click(*undo), check("undo brings it back", (state()[3], (-15, -15) in state()[4]), (31, True))
    click(1369, color)  # the own color
    if out:
        host.shot(os.path.join(out, "picker.png"))
    click(1369, color), click(1204, canvas), click(1159, color), click(*clear), drag([(-3, -3), (3, 3)])
    white = "FFF8F3F3"  # the palette's
    host.page("press:27", 0.6)
    if out:
        host.shot(os.path.join(out, "closed.png"))

    host.page("close", 0.3)
    host.page("cfgsave:diagonal", 0.4)
    saved = re.findall(r"x:pixels=(\S+)", open(os.path.join(host.dir, "configs", "diagonal.cfg"), encoding="utf-8").read())
    check("saved as one value", len(saved), 1)

    # In the world: a red and white picture through a config, drawn pixel by pixel around the middle.
    path = os.path.join(host.dir, "configs", "two.cfg")
    text = open(os.path.join(host.dir, "configs", "diagonal.cfg"), encoding="utf-8").read()
    rows = ["15."] * 7 + ["5.5a5b"] + ["15."] * 7  # middle row: 5 white, 5 red from the middle on
    with open(path, "w", encoding="utf-8") as f:
        f.write(re.sub(r"x:pixels=\S+", "x:pixels=15;FFFFFFFF,FF0000FF;" + "".join(rows), text))
    host.page("cfgload:two", 0.4)
    check("from a config", [state()[4].get((a, 0)) for a in (-3, -2, 2, 3, 7)], [None, "FFFFFFFF", "FFFFFFFF", "FF0000FF", "FF0000FF"])
    host.page("set:Custom Crosshair/Outline=0"), host.page("set:Custom Crosshair/Pixel size=4"), host.mode("noui", 0), host.page("inworld", 0.4)
    shot = host.shot(os.path.join(out, "world.png") if out else None)
    h, w, _ = shot.shape
    at = lambda a: tuple(int(v) for v in shot[h // 2, w // 2 + a * 4])
    check("drawn in the world", [at(0), at(2), at(3), at(7)], [(255, 255, 255)] * 2 + [(255, 0, 0)] * 2)
    check("nothing beside it", at(-3) in ((255, 255, 255), (255, 0, 0)), False)
    host.page("set:Custom Crosshair/Mode=1"), host.page("set:Custom Crosshair/Outline=1", 0.5)
    if out:
        host.shot(os.path.join(out, "dynamic.png"))
    # The longest line there can be: every pixel another color than the last, 52 colors.
    letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
    long = "31;" + ",".join(f"FF0000{i:02X}" for i in range(52)) + ";" + "".join(letters[i % 52] for i in range(961))
    full = os.path.join(host.dir, "configs", "full.cfg")
    with open(full, "w", encoding="utf-8") as f:
        f.write(re.sub(r"x:pixels=\S+", "x:pixels=" + long, text))
    host.page("cfgload:full", 0.4), host.page("cfgsave:full2", 0.4)
    again = re.findall(r"x:pixels=(\S+)", open(os.path.join(host.dir, "configs", "full2.cfg"), encoding="utf-8").read())
    check("a full 31 x 31 picture", again == [long], True)
    host.page("cfgload:diagonal", 0.3), check("another config", set(state()[4]), {(i, i) for i in range(-3, 4)})
    with open(path, "w", encoding="utf-8") as f:
        f.write(re.sub(r"x:pixels=\S+\n", "", text))
    host.page("cfgload:two", 0.3), check("an older config keeps the drawing", set(state()[4]), {(i, i) for i in range(-3, 4)})
    with open(path, "w", encoding="utf-8") as f:
        f.write(re.sub(r"x:pixels=\S+", "x:pixels=15;FFFFFFFF;900a", text))
    host.page("cfgload:two", 0.3), check("a broken one too", set(state()[4]), {(i, i) for i in range(-3, 4)})
    code = host.close()
    print(f"exit {code}; {'ALL OK' if not bad and not code else str(bad) + ' BAD'}")
    return bad or code


def visibility():
    """How visible HUD elements are in each place (0 chat, 1 inventory, 2 other screens, 3 main menu, 4 playing), by log and picture."""
    host, bad = Host(), 0

    def check(what, got, want):
        nonlocal bad
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {what:44} {got}", flush=True)

    def alphas(module, places=range(5)):
        out = []
        for place in places:
            host.page(f"hudplace:{place}", 0.08), host.page(f"hudalpha:{module}", 0.08)
            out.append(float(re.findall(r"hudalpha: ([\d.]+)", host.log())[-1]))
        return out

    def put(setting, value): host.page(f"set:HUD Visibility/{setting}={value}", 0.05)
    host.page("close"), host.page("set:FPS Counter/Enabled=1"), host.page("set:Ping/Enabled=1")
    check("by default", alphas("FPS Counter"), [1, 0, 0, 0, 1])
    check("by default: Watermark", alphas("Watermark"), [1, 1, 1, 1, 1])
    check("by default: Game Chat", alphas("Game Chat"), [1, 0, 0, 0, 1])
    host.page("cfgsave:before", 0.3)
    put("Chat", 2), put("Inventory and chests", 1), put("Main menu", 0)
    check("chat off, inventory faded, main menu on", alphas("FPS Counter"), [0, 0.4, 0, 1, 1])
    check("the same: Watermark", alphas("Watermark"), [0, 1, 1, 1, 1])
    put("Ping: Chat", 1), put("Ping: Inventory and chests", 3), put("Ping: Pause menu and other screens", 2), put("Faded opacity", 70)
    check("Ping on its own", alphas("Ping"), [1, 0, 0.7, 1, 1])
    check("the others as before", alphas("FPS Counter"), [0, 0.7, 0, 1, 1])

    # What is drawn: the watermark's corner, against the picture without it.
    def corner(place):
        host.page(f"hudplace:{place}", 0.3)
        return host.shot()[10:55, 10:310].astype(float)
    host.mode("noui", 0)
    for m in ("FPS Counter", "Ping"):
        host.page(f"set:{m}/Enabled=0")
    full, none = corner(4), corner(0)
    put("Watermark: Chat", 2), put("Faded opacity", 40)
    share = np.abs(corner(0) - none).sum() / max(np.abs(full - none).sum(), 1)
    print(f"faded watermark: {share:.2f} of the full one's difference", flush=True)
    check("drawn faded", bool(np.abs(full - none).mean() > 5 and 0.3 < share < 0.5), True)

    host.page("cfgsave:after", 0.3), host.page("cfgload:before", 0.3)
    check("an older config: all as it was", [alphas("FPS Counter"), alphas("Ping")], [[1, 0, 0, 0, 1]] * 2)
    host.page("cfgload:after", 0.3)
    check("the config with it", alphas("Ping"), [1, 0, 0.4, 1, 1])
    host.page("toggle:HUD Visibility"), host.page("set:HUD Visibility/Enabled=0")
    check("can't be switched off", alphas("FPS Counter", [0]), [0])

    put("Hide HUD key", 72), host.page("hudplace:4"), host.page("inworld", 0.2), host.page("press:72", 0.3)
    check("hide key", alphas("Watermark", [4]) + alphas("FPS Counter", [4]), [0, 0])
    host.page("cursor", 0.1), host.page("press:72", 0.3)
    check("typed in the chat: nothing", alphas("FPS Counter", [4]), [0])
    host.page("inworld", 0.1), host.page("press:72", 0.3)
    check("hide key again", alphas("FPS Counter", [4]), [1])
    mouse = window_mouse(host)  # the windows over the panel: their own buttons, and a click beside them
    for page, name in (("hudvis", "HUD Visibility"), ("keybinds", "Keybinds")):
        def shown():
            return host.shot()[230:255, 700:830].max() > 200  # its title
        for how, x, y in (("X", 1196, 244), ("click beside it", 500, 600)):
            host.page("hudvis" if page == "hudvis" else "keybinds", 0.6)
            before = shown()
            mouse(0x200, x, y), mouse(0x200, x, y), mouse(0x201, x, y), mouse(0x202, x, y)
            time.sleep(0.6)
            check(f"{name}: closed by {how}", [bool(before), bool(shown())], [True, False])
    host.page("close", 0.4)
    host.page("inworld", 0.1), host.page("press:72", 0.3), put("Hide HUD key", 0), time.sleep(0.2)
    check("key removed while hidden", alphas("FPS Counter", [4]), [1])
    time.sleep(2.5)
    cfg = host.text("clawz.cfg")
    check("saved", "set:Ping: Chat=1|c:Show" in cfg and "set:Chat=2|c:Hide" in cfg, True)
    code = host.close()
    print(f"exit {code}; {'ALL OK' if not bad and not code else str(bad) + ' BAD'}")
    return bad or code


def snaplook():
    """The view that is shown (0 first person, 1 back, 2 front) while Snaplook's key is held."""
    host, bad = Host(), 0

    def check(what, pages, want):
        nonlocal bad
        for p in pages:
            host.page(p, 0.25)
        host.page("view", 0.25)
        got = int(re.findall(r"view: (\d)", host.log())[-1])
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {what:34} {got}", flush=True)
    check("off, key held", ["close", "inworld", "keydown:88"], 0)
    check("on, key held", ["keyup:88", "set:Snaplook/Enabled=1", "inworld", "keydown:88"], 2)
    check("let go", ["keyup:88"], 0)
    check("Freelook alone", ["set:Freelook/Enabled=1", "inworld", "keydown:86"], 1)
    check("both", ["keydown:88"], 2)
    check("Freelook goes on", ["keyup:88"], 1)
    check("none", ["keyup:86"], 0)
    check("typing in the chat", ["cursor", "keydown:88"], 0)
    check("switched off while held", ["inworld", "set:Snaplook/Enabled=0"], 0)
    code = host.close()
    print(f"exit {code}; {'ALL OK' if not bad and not code else str(bad) + ' BAD'}")
    return bad or code


def mousekeys(out=None):
    """Keybinds on the middle and side buttons: choosing them in the menu, what they do in the world, the menu key."""
    host, bad = Host(), 0
    mouse = window_mouse(host)

    def click(x, y, wait=0.35):
        mouse(0x200, x, y), mouse(0x200, x, y), mouse(0x201, x, y), mouse(0x202, x, y)
        time.sleep(wait)

    def button(n):  # 3 = middle, 4 and 5 = side
        down, up, wp = (0x207, 0x208, 0) if n == 3 else (0x20B, 0x20C, (n - 3) << 16)
        mouse(down, 900, 500, wp), mouse(up, 900, 500, wp)
        time.sleep(0.4)

    def check(name, got, want):
        nonlocal bad
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {name:26} {got}", flush=True)
        if out:
            host.shot(os.path.join(out, f"mousekeys-{name.replace(' ', '-')}.png"))
    if out:
        os.makedirs(out, exist_ok=True)
    saved = lambda: host.text("clawz-messages.txt").split("\n")[:-1]
    said = lambda: re.findall(r'say "(.*)"', host.log())
    menus = lambda: re.findall(r"menu: (open|closed)", host.log())
    host.page("Text Hotkeys", 0.8)
    for text, press in (("three", lambda: button(3)), ("four", lambda: button(4)), ("five", lambda: button(5))):
        click(1352, 300), host.page(f"type:{text}", 0.3), click(1352, 345), press(), click(1421, 376)
    check("bound", saved(), ["4|three", "5|four", "6|five"])
    host.page("close", 0.5)
    button(4), check("on a screen", said(), [])
    host.page("inworld", 0.3)
    button(3), button(4), button(5), check("buttons", said(), ["three", "four", "five"])
    seen = len(menus())
    host.page("menukey:6", 0.2), button(5), check("menu key opens", menus()[seen:], ["open"])
    button(5), check("menu key closes", menus()[seen:], ["open", "closed"])
    code = host.close()
    bad += code != 0
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def keystrokes(out=None):
    """Keystrokes follows the movement keys in Minecraft's memory (AZERTY, mouse, changed, restored) or the user's own."""
    def options(full=0, **keys):
        names = dict(forward=87, left=65, back=83, right=68, jump=32, sneak=16, sprint=17)
        host.page(f"gamekeys:{full};attack=-99;" + ";".join(f"{n}={keys.get(n, v)}" for n, v in names.items()), 0.5)
    host, bad = Host(), 0
    host.page("set:Keystrokes/Show sneak and sprint=1"), host.page("set:Keystrokes/Enabled=1", 0.6), host.page("inworld", 0.4)
    options(forward=90, left=81, sprint="20,-95")

    def lights(vk):  # is a key of the HUD in the pressed color (accent) while the key is held?
        host.page(f"keydown:{vk}", 0.6)
        a = host.shot()[55:260, 5:150].astype(int)
        host.page(f"keyup:{vk}", 0.4)
        return bool(((a[..., 2] - a[..., 1] > 60) & (a[..., 0] > 100)).sum() > 300)

    def check(name, keys):
        nonlocal bad
        got = {k: lights(k) for k in keys}
        bad += got != keys
        print(f"{'ok ' if got == keys else 'BAD'} {name:20} {got}", flush=True)
        if out:
            os.makedirs(out, exist_ok=True)
            host.shot(os.path.join(out, f"keystrokes-{name.replace(' ', '-')}.png"))
    check("azerty", {90: True, 81: True, 83: True, 68: True, 32: True, 160: True, 20: True, 5: True, 87: False, 65: False})
    options()
    check("restored", {87: True, 65: True, 90: False, 20: False})
    options(full=1, forward=38, left=37, back=40, right=39, jump="0")
    check("changed, full layout", {38: True, 37: True, 90: False, 32: False})
    host.page("set:Keystrokes/Keys=1"), host.page("set:Keystrokes/Forward=73", 0.4)
    check("my own", {73: True, 65: True, 38: False})
    if out:
        host.page("close", 0.3), host.page("Keystrokes", 0.8), host.shot(os.path.join(out, "keystrokes-page.png"))
        host.page("scroll:700", 0.8), host.shot(os.path.join(out, "keystrokes-page2.png"))
    code = host.close()
    bad += code != 0
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def texthotkeys(out=None):
    """Text Hotkeys: add two, edit, delete with clicks and typing; the saved file; what the keys send in the world and while typing."""
    host, bad = Host(), 0
    mouse = window_mouse(host)

    def click(x, y, wait=0.35):
        mouse(0x200, x, y), mouse(0x200, x, y), mouse(0x201, x, y), mouse(0x202, x, y)
        time.sleep(wait)

    def check(name, got, want):
        nonlocal bad
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {name:26} {got}", flush=True)
        if out:
            host.shot(os.path.join(out, f"texthotkeys-{name.replace(' ', '-')}.png"))
    saved = lambda: host.text("clawz-messages.txt").split("\n")[:-1]
    said = lambda: re.findall(r'say "(.*)"', host.log())
    if out:
        os.makedirs(out, exist_ok=True)
    x, add, key, button, row = 1352, 300, 345, (1421, 376), 367
    host.page("Text Hotkeys", 0.8)
    click(x, add), click(*button), check("empty", saved(), [])
    host.page("type:gg wp", 0.3), click(x, key), host.page("press:71", 0.3), click(*button), check("added", saved(), ["71|gg wp"])
    click(x, add), host.page("type:/hub", 0.3), host.page("press:13", 0.3), check("without a key", saved(), ["71|gg wp", "0|/hub"])
    click(1444, row + 52), click(x, 459), host.page("press:72", 0.3), check("key while editing", saved(), ["71|gg wp", "0|/hub"])
    click(1421, 490), check("edited", saved(), ["71|gg wp", "72|/hub"])
    host.page("close", 0.4)
    host.page("press:71", 0.3), check("in the chat", said(), [])
    host.page("inworld", 0.2), host.page("press:71", 0.3), host.page("press:72", 0.3), check("in the world", said(), ["gg wp", "/hub"])
    host.page("hold:71", 0.2), host.page("hold:71", 0.2), host.page("release:71", 0.2), check("held", said(), ["gg wp", "/hub", "gg wp"])
    host.page("set:Text Hotkeys/Enabled=0", 0.2), host.page("press:71", 0.3), check("switched off", len(said()), 3)
    host.page("Text Hotkeys", 0.6), click(1473, row), check("deleted", saved(), ["72|/hub"])
    code = host.close()
    bad += code != 0
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def skins(out=None):
    """Skin Stealer with the twelve made up players of the host build: wear one, take it off, save, save all; the PNG files."""
    from PIL import Image
    host, bad = Host(), 0
    mouse = window_mouse(host)
    folder = os.path.join(os.path.dirname(host.dir), "Skins")

    def click(x, y, wait=0.4):
        mouse(0x200, x, y), mouse(0x200, x, y), mouse(0x201, x, y), mouse(0x202, x, y)
        time.sleep(wait)

    def check(name, got, want):
        nonlocal bad
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {name:16} {got}", flush=True)
        if out:
            host.shot(os.path.join(out, f"skins-{name.replace(' ', '-')}.png"))
    said = lambda: re.findall(r'skinwear: (wear ".*"|own skin)', host.log())
    files = lambda: sorted(os.listdir(folder)) if os.path.isdir(folder) else []
    if out:
        os.makedirs(out, exist_ok=True)
    host.page("Skin Stealer", 1.6)  # four skins are read per poll
    check("list", said(), [])
    click(1300, 505), check("wear", said(), ['wear "[VIP] A/B:c"'])
    click(1371, 360), check("save the worn", files(), ["[VIP] A_B_c.png"])
    click(1426, 360), check("take off", said()[1:], ["own skin"])
    click(1470, 508), check("save", files(), ["[VIP] A_B_c.png"])
    click(1352, 397), check("save all", len(files()), 13)  # 12 pictures and the model of the 3D one
    odd = [f for f in files() if f.startswith("Con")]
    check("reserved name", odd, ["Con_.png"])
    sizes = [Image.open(os.path.join(folder, f"Player {n}.png")) for n in (3, 5)]
    check("pictures", [(i.size, i.mode, i.getpixel((5, 0))) for i in sizes], [((64, 32), "RGBA", (20, 0, 60, 255)), ((64, 64), "RGBA", (20, 0, 100, 255))])
    code = host.close()
    bad += code != 0
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def window_mouse(host):
    """mouse(message, x, y) posts a mouse message to the host's window."""
    import ctypes
    from ctypes import wintypes
    user = ctypes.windll.user32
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

    def mouse(msg, x, y, wp=0):
        user.PostMessageW(wintypes.HWND(window), msg, wintypes.WPARAM(wp), (int(y) & 0xFFFF) << 16 | int(x) & 0xFFFF)
        time.sleep(0.06)

    return mouse


def resolution():
    """What a player does after changing the resolution: the menu has to be drawn, whole, under the cursor, and draggable."""
    host, bad = Host(), 0
    mouse = window_mouse(host)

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


def waypoints(out=None):
    """The waypoint editor: add by coordinates, wrong input, rename, cancel, delete, with clicks and typing; then the saved file."""
    host, bad = Host(), 0
    mouse = window_mouse(host)

    def click(x, y, wait=0.35):
        mouse(0x200, x, y), mouse(0x200, x, y), mouse(0x201, x, y), mouse(0x202, x, y)
        time.sleep(wait)

    def field(text, end=9):  # the focused field's text is selected: typing replaces it; 9 = Tab, 13 = Enter, 27 = Esc
        host.page("type:" + text, 0.25), host.page(f"press:{end}", 0.25)

    def check(name, want):
        nonlocal bad
        got = host.text("clawz-waypoints.txt").split("\n")[:-1]
        got = ["|".join(l.split("|")[:5]) for l in got]
        bad += got != want
        print(f"{'ok ' if got == want else 'BAD'} {name:22} {got}", flush=True)
        if out:
            host.shot(os.path.join(out, f"waypoints-{name.replace(' ', '-')}.png"))
    if out:
        os.makedirs(out, exist_ok=True)
    add, row, pencil, trash = (1352, 589), 657, 1444, 1473
    host.page("Waypoints", 0.8)
    click(*add), field("Base"), field("-120"), field("64.5"), check("editor open", [])
    field("", 13), check("Z missing", [])
    field("-3000", 13), check("added", ["Base|-120|64|-3000|0"])
    click(pencil, row), host.page("type:Ho", 0.2), host.page("char:124", 0.2), host.page("char:109", 0.2), host.page("char:101", 0.2), host.page("press:9", 0.25), field("7", 13), check("renamed and moved", ["Home|7|64|-3000|0"])
    click(pencil, row), field("Other", 27), check("Esc", ["Home|7|64|-3000|0"])
    click(pencil, row), check("editor in the list", ["Home|7|64|-3000|0"])
    click(1349, 702), click(1418, 740)  # Nether, then Save (the page has scrolled to the whole editor)
    check("dimension", ["Home|7|64|-3000|1"])
    click(trash, row), check("deleted", [])
    code = host.close()
    bad += code != 0
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def discord():
    """Discord status against a pipe of our own: handshake, the activity, ping, the launcher's switch, Discord closing, unload."""
    import _winapi, json, struct
    name, bad = rf"\\.\pipe\clawz-test-{os.getpid()}-", 0
    os.environ["CLAWZ_DISCORD_PIPE"] = name

    def server(): return _winapi.CreateNamedPipe(name + "0", _winapi.PIPE_ACCESS_DUPLEX, _winapi.PIPE_WAIT, 1, 65536, 65536, 0, 0)

    def frame(pipe, seconds):
        """The next frame; None = nothing came, "gone" = the client closed the pipe."""
        end = time.time() + seconds
        while time.time() < end:
            try:
                if _winapi.PeekNamedPipe(pipe)[0] >= 8:
                    op, size = struct.unpack("<II", _winapi.ReadFile(pipe, 8)[0])
                    return op, json.loads(_winapi.ReadFile(pipe, size)[0])
            except OSError as e:
                if e.winerror not in (230, 536):  # nobody has connected yet
                    return "gone"
            time.sleep(0.05)

    def send(pipe, op, data):
        data = json.dumps(data, separators=(",", ":")).encode()
        _winapi.WriteFile(pipe, struct.pack("<II", op, len(data)) + data)

    def check(what, ok, got=""):
        nonlocal bad
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {what:34} {got}", flush=True)

    def shown(pipe, what, seconds):
        hello = frame(pipe, seconds)
        check(what + ": handshake", hello == (0, {"v": 1, "client_id": "1"}), hello)
        send(pipe, 1, {"cmd": "DISPATCH", "evt": "READY"})
        got = frame(pipe, 4)
        activity = got[1]["args"]["activity"] if got and got != "gone" else {}
        check(what + ": activity", activity.get("state") and VERSION not in str(activity) and abs(activity["timestamps"]["start"] / 1000 - time.time()) < 120, activity)

    pipe = server()
    host = Host()
    config = os.path.join(host.tmp.name, "Clawz", "launcher.cfg")
    shown(pipe, "start", 5)
    send(pipe, 3, {"a": 1})
    check("ping", (got := frame(pipe, 4)) == (4, {"a": 1}), got)
    open(config, "w").write("version=x\ndiscord=0\n")
    check("switched off", (got := frame(pipe, 5)) == "gone", got)
    _winapi.CloseHandle(pipe)
    pipe = server()
    check("stays off", (got := frame(pipe, 5)) is None, got)
    open(config, "w").write("version=x\n")
    shown(pipe, "switched on", 5)
    _winapi.CloseHandle(pipe)  # Discord is closed
    time.sleep(3)
    pipe = server()
    shown(pipe, "Discord is back", 20)
    code = host.close()
    check("unload", frame(pipe, 1) == "gone" and code == 0, f"exit {code}")
    print("ALL OK" if not bad else f"{bad} BAD")
    return bad


def unlock():
    """Unlock FPS replaces the swap chain by one that allows tearing: once, the picture stays whole, resizes and new chains go on working."""
    host, bad = Host(debug=True), 0
    made = lambda: re.findall(r"swap chain made again, (\d+)x(\d+) flags (\w+) -> (\w+)", host.log())
    host.page("close", 0.3)
    def check(name, count, w, h):
        nonlocal bad
        if host.p.poll() is not None:
            print("BAD", name, "the host ended:", host.text("host.log").splitlines()[-1])
            sys.exit(1)
        m, a = made(), host.shot()
        opaque, leak, thin = ui_errors(a)
        ok = len(m) == count and all(int(f, 16) & 0x800 and int(hr, 16) == 0 for _, _, f, hr in m) and a.shape[:2] == (h, w) and not opaque and a.std() > 5
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {name:22} replaced {len(m)}x, picture {a.shape[1]}x{a.shape[0]}, UI pixels wrong {opaque}", flush=True)
    host.mode("ui", 0)
    check("before", 0, 1920, 1009)
    host.page("set:Unlock FPS/Enabled=1", 1.5), check("on", 1, 1920, 1009)
    host.mode("size", 1280, 720, 0.8), check("resize", 1, 1280, 720)
    host.mode("resize", 0, 0, 0.8), check("ResizeBuffers", 1, 1920, 1009)
    host.mode("chain", 1600, 900, 1.2), check("the game's new chain", 2, 1600, 900)
    host.page("set:Unlock FPS/Enabled=0", 0.8), check("off", 2, 1600, 900)
    host.page("set:Unlock FPS/Enabled=1", 0.8), check("on again", 2, 1600, 900)
    code = host.close()
    hl = host.text("host.log")
    errors = [] if " 0 d3d12 messages" in hl or (D3D11 and "FAILED" not in hl) else hl.splitlines()[-9:]
    allowed = host.log().count("tearing allowed")
    print("\n".join(l for l in host.log().splitlines() if "present:" in l or "watchdog" in l), *errors[:8], sep="\n")
    bad += code != 0 or "client unloaded" not in hl or bool(errors) or not allowed
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def leave():
    """The game is closed with the client still in it: must be a clean exit, not a crash."""
    host = Host()
    host.put("host.cmd", "quit 0 0", 0)
    code = host.p.wait(20) & 0xFFFFFFFF
    print(f"closing the game with the client loaded: exit 0x{code:08X}, {'OK' if not code else 'CRASH'}")
    return bool(code)


def picture():
    """D3D11: the host sets its state once and never again, so anything of ours left on its context changes its picture."""
    host, bad = Host(), 0
    for m in ("Watermark", "Module List"):
        host.page(f"set:{m}/Enabled=0", 0)
    host.page("close", 0.5)

    def check(name, low, high):
        nonlocal bad
        time.sleep(0.4)
        a = host.shot()
        e, d = ui_errors(a), detail(a)
        ok = low <= d <= high and (e == (0, 0, 0) or high < 40)
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {name:22} ui {e} detail {d:.2f}", flush=True)
        return a
    host.mode("ui", 0, 0)
    first = check("before", 40, 200)
    host.page("tab:3", 0.5), host.page("China Hat", 0.5)  # menu, frosted glass, the player model
    menu = host.shot()
    host.page("close", 1.0)
    again = check("menu closed again", 40, 200)
    # The host's own picture flickers in up to 14 pixels where its checkerboard gets infinitely fine, without us too.
    off = int(np.abs(first - again).max(-1).astype(bool).sum())
    same = off <= 40
    shown = float(np.abs(menu - first).max(-1).astype(bool).mean())
    print(f"pixels that differ from before: {off}; the menu changed {shown:.0%} of it")
    bad += not same or shown < 0.2
    host.mode("ui", 90, 0)
    host.page("set:Motion Blur/Amount=100", 0), host.page("set:Motion Blur/Enabled=1", 4)  # 60 frames without a place, then the finished frame is blurred
    for i, s in enumerate(("camera", "hybrid", "cinematic", "classic", "natural")):
        host.page(f"set:Motion Blur/Style={i}"), check("blur " + s, 0, 39)
    host.page("set:Motion Blur/Enabled=0", 0.5), host.mode("ui", 0, 0)
    check("blur off again", 40, 200)
    host.mode("resize", 0, 0, 1), check("resized", 40, 200)
    host.mode("resize", 0, 0, 1), check("resized back", 40, 200)
    code, log, hl = host.close(), host.log(), host.text("host.log")
    print("\n".join(l for l in log.splitlines() if "renderer:" in l or "watchdog" in l), "\n" + hl[-300:])
    bad += code != 0 or "client unloaded" not in hl or "no d3d12.dll" not in log or "FAILED" in hl
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def world():
    """D3D11, the frame as the game draws it: Motion Blur with Keep HUD sharp leaves HUD and hand alone."""
    host, bad = Host(debug=True), 0
    for m in ("Watermark", "Module List"):
        host.page(f"set:{m}/Enabled=0", 0)
    host.page("close", 0), host.page("set:Motion Blur/Amount=100", 0)

    def check(name, low, high, held=None, ui=True):
        nonlocal bad
        time.sleep(0.4)
        for _ in range(4):  # flat = black, or the camera is right behind a pillar: that passes
            a = host.shot()
            e, d, p = ui_errors(a), detail(a, .6), hand(a)  # the ground beside the hand
            if d >= low:
                break
            time.sleep(0.7)
        ok = (e == (0, 0, 0) or not ui) and low <= d <= high and (held is None or (p > 150) == held)
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {name:22} ui {e} detail {d:.2f} hand {p:.0f}", flush=True)
    host.mode("game"), check("off", 40, 200, True)
    host.page("set:Motion Blur/Enabled=1", 0.5)
    for i, s in enumerate(("camera", "hybrid", "cinematic", "classic", "natural")):
        host.page(f"set:Motion Blur/Style={i}")
        host.mode("game"), check(s, 1, 39, True)
        host.mode("merged", wait=1), check(s + " merged", 1, 39, True)
        host.mode("cross", wait=1), check(s + " crosshair", 1, 39, True)
    host.mode("game", 0, 12), check("natural moving", 1, 56, True)
    host.mode("game", 0, 0), check("natural still", 40, 200, True)
    host.mode("gamesky"), check("natural, few draws", 1, 39, True)
    host.mode("resize", 0, 0, 1), host.mode("game"), check("resized", 1, 39, True)
    host.mode("resize", 0, 0, 1), host.mode("game"), check("resized back", 1, 39, True)
    host.mode("ui", wait=2), check("no place: whole frame", 1, 39, ui=False)
    host.mode("game", wait=1), check("found again", 1, 39, True)
    host.page("set:Motion Blur/Keep HUD sharp=0", 0.5)
    soft = ui_errors(host.shot())
    print("HUD with Keep HUD sharp off:", soft)
    bad += soft == (0, 0, 0)
    host.page("blurstats", 0.3)
    code, log, hl = host.close(), host.log(), host.text("host.log")
    print("\n".join(l for l in log.splitlines() if "world11" in l or "blurstats" in l or "watchdog" in l), "\n" + hl[-300:])
    bad += code != 0 or "client unloaded" not in hl or "FAILED" in hl
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


def directx():
    """The DirectX version: what it writes for the launcher, and that the launcher's other lines stay."""
    host, bad = Host(), 0
    cfg = os.path.join(host.dir, "..", "launcher.cfg")
    host.page("tab:6", 0.5)
    for before, cmd, want in ((None, "11", ["directx=11"]), ("version=1.26.71.1\r\nsync=1\r\n", "12", ["version=1.26.71.1", "sync=1", "directx=12"]),
                              ("directx=11\r\ndiscord=0\r\n", "0", ["discord=0"]), ("directx=11\r\ndiscord=0\r\n", "12", ["discord=0", "directx=12"])):
        if before is not None:
            open(cfg, "w", newline="").write(before)
        host.page("directx:" + cmd, 0.4)
        got = open(cfg).read().split()
        bad += got != want
        print("ok " if got == want else "BAD", repr(before), cmd, "->", got)
    code = host.close()
    bad += code != 0
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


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


def colors():
    """The Saturation module: how far apart red, green and blue are in the world, and the HUD's bar (magenta: it gets darker red with
    less, "World only" must leave it alone)."""
    host, bad = Host(debug=True), 0
    def look(cmd=None, wait=0.4):
        if cmd:
            host.page(cmd, wait)
        a = host.shot().astype(float)[:, :, :3]
        h, w, _ = a.shape
        world, bar = a[int(h * .65):int(h * .9), int(w * .3):int(w * .7)], a[h - 50:h - 20, w // 2 - 150:w // 2 + 150].reshape(-1, 3).mean(0)
        return float((world.max(-1) - world.min(-1)).mean()), float(np.abs(bar - [255, 0, 255]).max())
    def check(name, low, high, hud, now):  # hud: True = the bar as the game drew it, False = changed too
        nonlocal bad
        ok = low <= now[0] <= high and (now[1] < 2) == hud
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {name:22} color {now[0]:6.2f}, HUD {'as it was' if now[1] < 2 else 'changed'}", flush=True)
    for m in ("Watermark", "Module List"):
        host.page(f"set:{m}/Enabled=0", 0)
    layouts = ("game", "gamesky", "merged", "cross") if D3D11 else ("ui", "f5msaa", "f5own", "crosshair", "merged", "msaa")
    for mode in layouts:
        host.mode(mode, 0, 0, 1)
        off = look("set:Saturation/Enabled=0")
        check(mode + " off", 1, 255, True, off)
        host.page("set:Saturation/Apply to=0", 0), host.page("set:Saturation/Amount=0", 0), host.page("set:Saturation/Enabled=1", 0)
        # Until the place between world and HUD is found the HUD changes too, or (a place that doesn't show is tried) nothing does.
        start, plain, right = time.time(), 0, 0
        while right < 3 and time.time() < start + 15:
            now = look()
            plain, right = plain + (now[0] > .6), right + 1 if now[0] <= .6 and now[1] < 2 else 0
        check(mode + " world 0%", 0, .6, True, now), print(f"    right after {time.time() - start:.1f} s, {plain} pictures without the effect")
        check(mode + " world 200%", off[0] * 1.3, 255, True, look("set:Saturation/Amount=200"))
        check(mode + " world 100%", off[0] - .3, off[0] + .3, True, look("set:Saturation/Amount=100"))
        check(mode + " screen 0%", 0, .6, False, look("set:Saturation/Apply to=1", .1) and look("set:Saturation/Amount=0"))
    # another layout while it is on: the old colors at most until the client has seen that its place doesn't show there (some 60 frames)
    host.page("set:Saturation/Apply to=0")
    for mode in layouts * 2:
        host.mode(mode, 0, 0, .15)
        start, last = time.time(), 0.
        while time.time() < start + 5:
            if look()[0] > .6:
                last = time.time() - start
        bad += last > 3
        print(f"{'ok ' if last <= 3 else 'BAD'} to {mode:19} old colors until {last:.1f} s", flush=True)
    host.page("set:Motion Blur/Enabled=1"), host.mode(layouts[0], 90, 0, 3)
    a = host.shot()
    now, d = look(), detail(a, .6)
    check("with Motion Blur", 0, .6, True, now), (bad := bad + (d > 39))
    print(f"{'ok ' if d <= 39 else 'BAD'} blurred too, detail {d:.1f}")
    code = host.close()
    print("\n".join(l for l in host.log().splitlines() if any(k in l for k in ("isn't on the screen", "no place", "the screen is", "that place"))))
    bad += code != 0 or "severity" in host.text("host.log")
    print(f"exit {code}; {'ALL OK' if not bad else str(bad) + ' BAD'}")
    return bad


if __name__ == "__main__":
    if sys.argv[1] == "shots":
        sys.exit(shots(sys.argv[2], sys.argv[3:]))
    if sys.argv[1] == "picture":
        sys.exit(picture())
    if sys.argv[1] == "world":
        sys.exit(world())
    if sys.argv[1] == "colors":
        sys.exit(colors())
    if sys.argv[1] == "clicks":
        sys.exit(clicks())
    if sys.argv[1] == "resolution":
        sys.exit(resolution())
    if sys.argv[1] == "waypoints":
        sys.exit(waypoints(sys.argv[2] if len(sys.argv) > 2 else None))
    if sys.argv[1] == "skins":
        sys.exit(skins(*sys.argv[2:]))
    if sys.argv[1] == "texthotkeys":
        sys.exit(texthotkeys(*sys.argv[2:]))
    if sys.argv[1] == "keystrokes":
        sys.exit(keystrokes(*sys.argv[2:]))
    if sys.argv[1] == "mousekeys":
        sys.exit(mousekeys(*sys.argv[2:]))
    if sys.argv[1] == "directx":
        sys.exit(directx())
    if sys.argv[1] == "centermouse":
        sys.exit(centermouse())
    if sys.argv[1] == "snaplook":
        sys.exit(snaplook())
    if sys.argv[1] == "visibility":
        sys.exit(visibility())
    if sys.argv[1] == "crosshair":
        sys.exit(crosshair(*sys.argv[2:]))
    if sys.argv[1] == "menukey":
        sys.exit(menukey())
    if sys.argv[1] == "discord":
        sys.exit(discord())
    if sys.argv[1] == "unlock":
        sys.exit(unlock())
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
