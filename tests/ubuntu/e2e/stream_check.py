#!/usr/bin/env python3
"""Full streaming check on a real host: start, video, controller, Exit, screens stay lit.
Opens Big Picture on the host for about 20 s. Needs google-chrome and ~/.config/tailremote/trcdp.py."""
import json, os, subprocess, sys, tempfile, time, urllib.request
sys.path.insert(0, os.path.expanduser("~/.config/tailremote"))
from trcdp import ev
PORT = 9333
def sh(c): return subprocess.run(c, shell=True, capture_output=True, text=True).stdout.strip()
def screens():
    d = "gdbus call --session -d org.gnome.Mutter.DisplayConfig -o /org/gnome/Mutter/DisplayConfig -m org."
    return (sh(d + "gnome.Mutter.DisplayConfig.GetCurrentState"),
            sh(d + "freedesktop.DBus.Properties.Get org.gnome.Mutter.DisplayConfig PowerSaveMode"))
def page(js):
    t = [x for x in json.load(urllib.request.urlopen(f"http://127.0.0.1:{PORT}/json")) if x["type"] == "page"][0]
    return ev(js, t["title"], PORT)
# The host refuses a viewer on its own machine, so run it with --allow-local for the check only.
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../.."))
logf = tempfile.NamedTemporaryFile("w+", delete=False)
sh("systemctl --user stop tailremote-host")
host = subprocess.Popen([ROOT + "/build/tailremote", "up", "--allow-local", "--no-serve"], cwd=ROOT, stdout=logf, stderr=logf)
time.sleep(3)
before = screens()
# A game the viewer did NOT start, with a Steam/Proton-sized environment (id last).
env = dict(os.environ, **{f"PAD{i}": "x" * 1000 for i in range(40)}); env["SteamGameId"] = "999999999"
chrome = subprocess.Popen(["google-chrome", "--headless=new", "--autoplay-policy=no-user-gesture-required",
    f"--remote-debugging-port={PORT}", "--window-size=1280,800", "--user-data-dir=" + tempfile.mkdtemp(),
    "http://127.0.0.1:7442/?steam=1&game=1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
ok = {}
game = None
try:
    time.sleep(14)
    game = subprocess.Popen(["sleep", "600"], env=env)
    v = page("(()=>{const v=document.querySelector('video');return [v.videoWidth,v.videoHeight,v.getVideoPlaybackQuality().totalVideoFrames]})()")
    print("video", v); ok["video"] = isinstance(v, list) and v[0] > 0 and v[2] > 5  # Big Picture at rest sends few frames
    page("(()=>{const b=Array.from({length:17},()=>({pressed:false,value:0}));const p={id:'Test pad',index:0,connected:true,mapping:'standard',axes:[0,0,0,0],buttons:b,timestamp:1};navigator.getGamepads=()=>[p];window.dispatchEvent(Object.assign(new Event('gamepadconnected'),{gamepad:p}));setTimeout(()=>{b[15]={pressed:true,value:1};p.timestamp=2},200);return 1})()")
    time.sleep(2)
    deck = sh("for h in /sys/class/hidraw/hidraw*; do readlink -f $h | grep -q vhci_hcd && grep -qi '28DE:00001205' $h/device/uevent && echo $h; done")
    xbox = sh("grep -i 'xbox' /proc/bus/input/devices | grep -i tailremote")
    ok["controller is only the virtual Steam Deck"] = bool(deck) and not xbox; print("deck", deck, "| xbox pad:", xbox or "none")
    # The viewer only joined this game: leaving keeps it (Remote Play); "close the host's game" ends it.
    page("trPanel.closeGame()"); time.sleep(3)
    ok["joined game survives leaving"] = game.poll() is None
    page("trPanel.closeGame(true)"); time.sleep(2)
    page("document.getElementById('exitButton').click()")
    time.sleep(7)
    ok["forced close ends game"] = game.poll() is not None
    ok["screens unchanged"] = screens() == before
    print("PowerSaveMode", before[1])
finally:
    chrome.terminate(); game and game.kill()
    host.terminate(); host.wait(10)
    sh("systemctl --user start tailremote-host")
log = "\n".join(l for l in open(logf.name).read().splitlines() if "[tailremote]" in l)
print(log)
ok["big picture opened"] = "open/bigpicture" in log or "Big Picture left" in log
ok["big picture closed"] = "close/bigpicture" in log
for k, x in ok.items(): print("PASS" if x else "FAIL", k)
sys.exit(not all(ok.values()))
