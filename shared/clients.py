"""Puts every client's DLL and clients.json, the list the launcher reads, into release\\ (called by release.bat).
usage: clients.py <tag of the GitHub release>. Without a tag the list can't be used for a release, only looked at."""
import glob, hashlib, json, os, shutil, sys

URL = "https://github.com/Kaenzy/Clawz-Client/releases/download/"
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
tag = (sys.argv[1:] or [""])[0] or "local"
clients = []
for path in glob.glob("*/client.json"):
    folder = os.path.dirname(path)
    client = json.load(open(path, encoding="utf-8"))
    dll = client["name"] + ".dll"
    data = open(os.path.join(folder, "bin", dll), "rb").read()
    if b"clawz.page" in data or "clawz.page".encode("utf-16-le") in data:
        raise SystemExit(dll + " is a development build: run release.bat")
    if any(marker in data for marker in (b'ClawzAddonLoad', b'Open add-ons folder', b'Add-ons\0')):
        raise SystemExit(dll + ' includes development add-ons')
    shutil.copyfile(os.path.join(folder, "bin", dll), os.path.join("release", dll))
    client |= {"version": open(os.path.join(folder, "version.txt")).read().strip(), "url": URL + tag + "/" + dll, "sha256": hashlib.sha256(data).hexdigest()}
    clients.append(client)
clients.sort(key=lambda c: [int(n) for n in c["game"].split(".")], reverse=True)
exe = open("release/Clawz.exe", "rb").read()
launcher = {"version": open("shared/Launcher/version.txt").read().strip(), "url": URL + tag + "/Clawz.exe", "sha256": hashlib.sha256(exe).hexdigest()}
json.dump({"format": 1, "launcher": launcher, "clients": clients}, open("release/clients.json", "w", encoding="utf-8", newline="\n"), indent=2)
print("clients.json:", tag, *(c["game"] for c in clients))
