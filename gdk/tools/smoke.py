"""Drives a running client through clawz.page: python gdk/tools/smoke.py <version> [page <cmd> | shot <out.png> | toggle-all].
Toggles every module on and off in the running game and reports crashes, stalls and new log errors.
Module enabled states are put back to what they were, since each module is toggled twice."""
import os, re, subprocess, sys, time
from PIL import Image

DATA = os.path.join(os.environ["LOCALAPPDATA"], "Clawz", sys.argv.pop(1))
LOG, PAGE, SHOT, BMP = (os.path.join(DATA, n) for n in ("clawz.log", "clawz.page", "clawz.shot", "clawz-shot.bmp"))
BAD = re.compile(r"crash|exception|watchdog:|fail|MISSING|not found|cut\b", re.I)


def alive():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq Minecraft.Windows.exe"], capture_output=True, text=True).stdout
    return "Minecraft.Windows.exe" in out


def page(cmd, wait=0.4):
    tmp = PAGE + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(cmd)
    os.replace(tmp, PAGE)
    time.sleep(wait)


def shot(out):
    before = os.path.getmtime(BMP) if os.path.exists(BMP) else 0
    open(SHOT, "w").close()
    for _ in range(40):
        time.sleep(0.25)
        if os.path.exists(BMP) and os.path.getmtime(BMP) != before:
            time.sleep(0.2)
            Image.open(BMP).convert("RGB").save(out)
            return True
    return False


def log_size():
    return os.path.getsize(LOG)


def log_since(pos):
    with open(LOG, encoding="utf-8", errors="replace") as f:
        f.seek(pos)
        return f.read()


def modules():
    # "module X: ready" / "module X: unavailable" lines of the newest load.
    text = open(LOG, encoding="utf-8", errors="replace").read()
    text = text[text.rfind("---- Clawz"):]
    return re.findall(r"module (.+?): (\S+)", text)


def toggle_all():
    results = []
    for name, status in modules():
        pos = log_size()
        page("toggle:" + name, 0.8)
        up = alive()
        if up:
            page("toggle:" + name, 0.5)
        new = [l for l in log_since(pos).splitlines() if BAD.search(l)]
        results.append((name, status, alive(), new))
        print(f"{name:22} {status:12} alive={results[-1][2]} {'; '.join(new)[:160]}", flush=True)
        if not results[-1][2]:
            print("GAME DIED at", name)
            return 1
    print(f"{len(results)} modules toggled, {sum(1 for r in results if r[3])} with log findings, "
          f"{sum(1 for r in results if r[1] != 'ready')} not ready")
    return 0


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[0] == "page":
        page(" ".join(a[1:]))
    elif a[0] == "shot":
        print(shot(a[1]))
    elif a[0] == "toggle-all":
        sys.exit(toggle_all())
