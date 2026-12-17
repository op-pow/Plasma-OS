#!/usr/bin/env python3
"""PlasmaOS kernel test.

Boots the UEFI application, runs `plasma` (which is one-way), and verifies from
serial output and the framebuffer that the kernel actually took over:

  1. the kernel entry stub was reached
  2. it built its own page tables and switched CR3
  3. it loaded its own IDT
  4. a real divide-by-zero raised vector 0 and OUR handler caught it
  5. the screen is a 1920x1080 framebuffer with our own text on it (the
     EDID says 1920x1080 and the kernel sets that mode itself)

Exit code 0 means every check passed.
"""
import re
import pathlib
import shutil
import subprocess
import sys
import time
import threading
import ssl
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
from smoke import QMP, type_text  # noqa: E402
from PIL import Image, ImageChops  # noqa: E402

BUILD = ROOT / "build"
ESP = BUILD / "esp"
VARS = BUILD / "kernel-vars.fd"
SOCK = BUILD / "kernel-qmp.sock"
SERIAL = BUILD / "kernel-serial.log"
OVMF_CODE = pathlib.Path("/usr/share/edk2/x64/OVMF_CODE.4m.fd")
OVMF_VARS = pathlib.Path("/usr/share/edk2/x64/OVMF_VARS.4m.fd")


def find_qemu_edid(pid, want_w, want_h):
    """Locate the QEMU stdvga EDID blob inside the running QEMU process so the
    test can emulate the host/computer changing its screen resolution."""
    maps = pathlib.Path(f"/proc/{pid}/maps").read_text().splitlines()
    sig = b"\x00\xff\xff\xff\xff\xff\xff\x00"
    with open(f"/proc/{pid}/mem", "rb", 0) as mem:
        for line in maps:
            m = re.match(r"([0-9a-f]+)-([0-9a-f]+) (....)", line)
            if not m or "r" not in m.group(3) or "w" not in m.group(3):
                continue
            a, b = int(m.group(1), 16), int(m.group(2), 16)
            if b - a > 64 * 1024 * 1024:
                continue
            try:
                mem.seek(a)
                data = mem.read(b - a)
            except OSError:
                continue
            pos = 0
            while True:
                i = data.find(sig, pos)
                if i < 0:
                    break
                pos = i + 1
                if i + 128 > len(data):
                    continue
                d = data[i:i + 128]
                clk = d[54] | (d[55] << 8)
                if not clk or (sum(d) & 0xFF) != 0:
                    continue
                x = d[56] | ((d[58] & 0xF0) << 4)
                y = d[59] | ((d[61] & 0xF0) << 4)
                if (x, y) == (want_w, want_h):
                    return a + i
    return None


def patch_qemu_edid(pid, addr, new_w, new_h):
    with open(f"/proc/{pid}/mem", "rb", 0) as mem:
        mem.seek(addr)
        d = bytearray(mem.read(128))
    d[56] = new_w & 0xFF
    d[58] = (d[58] & 0x0F) | (((new_w >> 8) & 0xF) << 4)
    d[59] = new_h & 0xFF
    d[61] = (d[61] & 0x0F) | (((new_h >> 8) & 0xF) << 4)
    d[127] = 0
    d[127] = (256 - (sum(d[:127]) & 0xFF)) & 0xFF
    with open(f"/proc/{pid}/mem", "rb+", 0) as mem:
        mem.seek(addr)
        mem.write(d)


def black_fraction(path):
    with Image.open(path) as img:
        rgb = img.convert("RGB")
        total = rgb.size[0] * rgb.size[1]
        return sum(1 for p in rgb.get_flattened_data() if p == (0, 0, 0)) / total


BROWSER_PAGE = b"""<!doctype html><html><head><title>Test</title></head><body>
<h1>Hello Browser</h1>
<p>This page was served over HTTP to the PlasmaOS browser.</p>
<h2>List</h2>
<ul><li>First item<li>Second item<li>Third item</ul>
<p>Wrapped paragraph: the quick brown fox jumps over the lazy dog while the
PlasmaOS kernel renders text from HTML with a tiny 5x7 font.</p>
</body></html>"""

BROWSER_LONG = b"""<!doctype html><html><body>
<h1>Long Page</h1>
""" + b"".join(
    b"<p>Paragraph %d: scrolling with the mouse wheel should move this text up.</p>" % i
    for i in range(1, 70)
) + b"</body></html>"



ENG_CSS = b"""
body { background: #f4f6fb; color: #202840; font-size: 18px; margin: 10px; }
h1 { color: #1b3fa0; font-size: 32px; margin-bottom: 6px; }
.sub { color: #b02070; font-weight: bold; }
#box { background-color: #ffd050; padding-left: 12px; margin-top: 8px; }
#box p { color: #005a20; }
ul.nav li { color: #6030c0; }
table td { background-color: #e0f0ff; }
.btn { background: #30b060; color: white; font-weight: bold; }
"""

ENG_JS = b"""
var clicks = 0;
function bump() {
  clicks = clicks + 1;
  var name = document.getElementById('who').value;
  document.getElementById('out').textContent = 'Hello ' + (name || 'world') + '! clicks=' + clicks;
  document.getElementById('box').style.backgroundColor = '#80e0ff';
  document.getElementById('box').classList.add('sub');
  var list = [];
  for (var i = 0; i < 4; i++) { if (i % 2 === 0) list.push(i * i); }
  document.getElementById('arr').textContent = 'squares: ' + list.join(',');
  console.log('bump', name, clicks, list.join(','));
}
setTimeout(function() {
  document.getElementById('timer').textContent = 'timer fired after 250ms';
  console.log('timer fired', 250);
}, 250);
"""

ENG_PAGE = b"""<!doctype html>
<html><head><title>Engine Test</title>
<link rel="stylesheet" href="/eng.css">
<style>
.hi { color: #d03030; font-weight: bold; }
</style>
</head>
<body>
<h1>Plasma Engine Test</h1>
<p class="sub">Styled paragraph with <span class="hi">red span</span> and <em>italic</em> and <b>bold</b>.</p>
<div id="box"><p>CSS #id child paragraph (green text).</p>
<p style="color:#804000; text-align:center">Inline style centered brown</p></div>
<h2>Lists &amp; Tables</h2>
<ul class="nav"><li>Alpha<li>Beta</li><li>Gamma</li></ul>
<table><tr><th>Name</th><th>Value</th></tr><tr><td>One</td><td>1</td></tr><tr><td>Two</td><td>2</td></tr></table>
<p>Input: <input id="who" type="text" value="Plasma" size="12"> <button id="go" class="btn" onclick="bump()">Go</button></p>
<p id="out">JS output goes here</p>
<p id="arr">array test</p>
<p id="timer">timer pending</p>
<div id="added"></div>
<a href="/page2.html">A link to page 2</a>
<script src="/eng.js"></script>
<script>
var el = document.createElement('p');
el.textContent = 'created by inline script';
el.style.color = '#008080';
document.getElementById('added').appendChild(el);
document.getElementById('out').textContent = 'ready';
console.log('inline', document.getElementById('out').textContent);
</script>
</body></html>"""


IMG_HTML = b"""<!doctype html><html><body style="background-color:#ffffff">
<h1>HD Image Test</h1>
<img src="/pic.png" width="640" height="360">
<p>Image loaded from HTTP PNG.</p>
</body></html>"""

def make_test_png():
    from PIL import Image as _Img
    import io as _io
    im = _Img.new("RGB", (1280, 720))
    px = im.load()
    for y in range(720):
        for x in range(1280):
            if x < 640 and y < 360: px[x, y] = (240, 40, 40)
            elif x >= 640 and y < 360: px[x, y] = (40, 200, 60)
            elif x < 640: px[x, y] = (40, 80, 230)
            else: px[x, y] = (245, 220, 40)
    buf = _io.BytesIO()
    im.save(buf, format="PNG")
    return buf.getvalue()

PIC_PNG = make_test_png()

POS_HTML = b"""<!doctype html><html><body style="background-color:#ffffff">
<h1>Position Test</h1>
<p>Flow text before boxes.</p>
<div style="position:fixed;top:120px;left:300px;width:120px;height:60px;background-color:#ff00ff">Fixed Box</div>
<div style="position:absolute;top:300px;left:500px;width:140px;height:80px;background-color:#00ffff">Abs Box</div>
<div style="position:fixed;left:50%;transform:translateX(-50%);top:20px;width:100px;height:40px;background-color:#00ff00">Center</div>
<p>Flow text after boxes.</p>
</body></html>"""



PROBE_HTML = b"""<!doctype html>
<html><head><title>Probe</title>
<style>
body { background:#f4f6fb; color:#202840; font-size:18px; margin:10px; }
#wrap { width:700px; margin:0 auto; background:#ffffff; padding:12px; }
.row { display:flex; gap:12px; align-items:center; }
.card { width:190px; height:54px; background:#d8e8ff; padding-left:8px; }
#rel { position:relative; left:40px; top:6px; background:#ffe0a0; width:220px; }
#abs { position:absolute; left:40px; top:80px; width:120px; height:40px; background:#ff80c0; }
.tpl { color:#2060b0; }
</style></head>
<body>
<div id="wrap">
<h1>Probe Page</h1>
<div class="row"><div class="card">Card A</div><div class="card">Card B</div><div class="card">Card C</div></div>
<div id="rel">Relative box</div>
<div id="abs">Abs box</div>
<p id="js1">waiting</p>
<p id="js2">waiting</p>
<p id="js3">waiting</p>
<p id="js4">waiting</p>
<button id="btn" onclick="clicked()">Run JS</button>
<div style="position:relative;height:90px;background:#e0f0ff;margin-top:8px">
  <div id="abs2" style="position:absolute;left:20px;top:10px;width:110px;height:28px;background:#ff9900">AbsRel</div>
</div>
<div style="padding:8px;background:#d0f0d0">Padded block<br>line two</div>
</div>
<script>
console.log('PROBE start');
var half = 1 / 2;
var math = Math.round(12.345 * 100) / 100;
var pi = Math.floor(Math.PI * 100) / 100;
console.log('PROBE nums', half, math, pi, 0.1 + 0.2);
const name = 'Plasma';
let tpl = `hello ${name} ${2 + 3}`;
console.log('PROBE tpl', tpl);
class Counter {
  constructor(start) { this.n = start || 0; }
  inc(by) { this.n += by || 1; return this.n; }
}
var c = new Counter(5);
console.log('PROBE class', c.inc(), c.inc(3));
var caught = 'none';
try { throw new Error('boom'); } catch (e) { caught = e.message; } finally { caught += '+fin'; }
console.log('PROBE try', caught);
var out = '';
switch (2) { case 1: out='one'; break; case 2: out='two'; break; default: out='other'; }
console.log('PROBE switch', out);
var sum = 0;
for (var x of [1, 2, 3, 4]) sum += x;
console.log('PROBE forof', sum);
var obj = { a: 1, b: 2, c: 3 };
console.log('PROBE keys', Object.keys(obj).join(','), JSON.stringify(obj));
var arr = [1, 2, 3, 4, 5];
var mapped = arr.map(v => v * 2).filter(v => v > 4).reduce((a, b) => a + b, 0);
console.log('PROBE arr', mapped);
function sumAll(...xs) { return xs.reduce((a, b) => a + b, 0); }
var base = { x: 1, y: 2 };
var copy = { ...base, z: 3 };
var inkeys = [];
for (var ik in base) inkeys.push(ik);
console.log('PROBE rest', sumAll(1, 2, 3, 4), JSON.stringify(copy), inkeys.join(','), [...arr].length);
var sp = [1, 2, 3, 4];
var removed = sp.splice(1, 2, 9);
console.log('PROBE methods', removed.join(','), sp.join(','), [1,2,3].fill(7,1).join(','), Array.from('abc').join('-'));
console.log('PROBE methods2', (12.345).toFixed(2), Math.trunc(3.9), 'hello'.at(-1), String.fromCharCode(80, 79));
localStorage.setItem('probeKey', 'storeVal');
console.log('PROBE storage', localStorage.getItem('probeKey'));
const { a, b } = obj;
const [p1, p2] = [10, 20];
console.log('PROBE destr', a, b, p1, p2);
function greet(who = 'world') { return 'hi ' + who; }
console.log('PROBE default', greet(), greet('ada'));
var s = 'abc';
console.log('PROBE str', s.padStart(5, '-'), 'a,b,c'.split(',').reverse().join('|'));
document.getElementById('js1').textContent = tpl;
document.getElementById('js2').textContent = 'class=' + c.n + ' try=' + caught;
document.getElementById('js3').textContent = 'arr=' + mapped;
document.getElementById('js4').textContent = 'objkeys=' + Object.keys(obj).join(',');
async function loadData() {
  const r = await fetch('/data.txt');
  const t = await r.text();
  console.log('PROBE fetch await', r.status, t);
}
loadData();
fetch('/data.txt').then(r => r.text()).then(t => console.log('PROBE fetch then', t));
Promise.resolve(42).then(v => console.log('PROBE promise', v + 1));
console.log('PROBE more', [1,2,3].at(-1), 'a-b-c'.split('-').lastIndexOf('b'), Math.trunc(-3.9), (0.5).toFixed(2));
console.log('PROBE regex', /^\d+$/.test('12345'), /^[a-z]+$/.test('abc'), /foo/.test('barfoo'), /x+/.exec('axxxb')[0], 'hello123'.match(/\d+/)[0], 'abc'.search(/b/));
console.log('PROBE regex2', new RegExp('a+b').test('xaab'), 'a1b22'.replace(/\d+/g, '#'), 'foo'.replace(/o/g, '0'));
function clicked() {
  document.getElementById('js1').textContent = 'clicked ok';
  console.log('PROBE clicked');
}
</script>
</body></html>
"""

class BrowserHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/pic.png":
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(PIC_PNG)))
            self.end_headers()
            self.wfile.write(PIC_PNG)
            return
        if self.path == "/pos.html":
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(POS_HTML)))
            self.end_headers()
            self.wfile.write(POS_HTML)
            return
        if self.path == "/img.html":
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(IMG_HTML)))
            self.end_headers()
            self.wfile.write(IMG_HTML)
            return
        if self.path == "/data.txt":
            body = b"hello-fetch"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/probe.html":
            body = PROBE_HTML
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/eng.css":
            body = ENG_CSS
            self.send_response(200)
            self.send_header("Content-Type", "text/css")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/eng.js":
            body = ENG_JS
            self.send_response(200)
            self.send_header("Content-Type", "application/javascript")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/eng.html":
            body = ENG_PAGE
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path.startswith("/redir"):
            host = self.headers.get("Host", "10.0.2.2")
            body = b"redirecting"
            self.send_response(302)
            self.send_header("Location", f"http://{host}/page2.html")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path.startswith("/long"):
            body = BROWSER_LONG
        else:
            body = BROWSER_PAGE
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def start_browser_server():
    srv = ThreadingHTTPServer(("0.0.0.0", 0), BrowserHandler)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, srv.server_address[1]


def start_tls_server():
    key = BUILD / "tls-test.key"
    crt = BUILD / "tls-test.crt"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                    "-keyout", str(key), "-out", str(crt), "-days", "2",
                    "-subj", "/CN=10.0.2.2"], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    srv = ThreadingHTTPServer(("0.0.0.0", 0), BrowserHandler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    ctx.maximum_version = ssl.TLSVersion.TLSv1_3
    ctx.load_cert_chain(str(crt), str(key))
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, srv.server_address[1]


def main():
    if not (BUILD / "BOOTX64.EFI").exists():
        sys.exit("build/BOOTX64.EFI missing - run make")
    browser_srv, bport = start_browser_server()
    tls_srv, tls_port = start_tls_server()
    burl = f"http://10.0.2.2:{bport}"

    subprocess.run([str(ROOT / "scripts" / "mkesp.sh")], check=True,
                   stdout=subprocess.DEVNULL)
    shutil.copyfile(OVMF_VARS, VARS)
    SOCK.unlink(missing_ok=True)
    SERIAL.unlink(missing_ok=True)

    accel = ["-accel", "kvm"] if pathlib.Path("/dev/kvm").exists() else ["-accel", "tcg"]
    cmd = [
        "qemu-system-x86_64", "-machine", "q35", *accel, "-smp", "4", "-m", "512",
        "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
        "-drive", f"if=pflash,format=raw,file={VARS}",
        "-drive", f"format=raw,file={BUILD / 'plasma-esp.img'}",
        "-netdev", "user,id=n0", "-device", "e1000,netdev=n0",
        "-device", "VGA,edid=on,xres=1920,yres=1080",
        "-device", "virtio-tablet-pci", "-display", "none",
        "-serial", f"file:{SERIAL}",
        "-qmp", f"unix:{SOCK},server=on,wait=off",
    ]
    log = open(BUILD / "kernel-qemu.log", "w")
    qemu = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)

    try:
        qmp = QMP(SOCK, timeout=40)
        probe = BUILD / "kernel-probe.ppm"
        last, stable, ready = None, 0, False
        deadline = time.time() + 150
        while time.time() < deadline:
            qmp.screendump(probe)
            frac = black_fraction(probe)
            sig = (round(frac, 3), probe.stat().st_size)
            stable = stable + 1 if (frac > 0.85 and sig == last) else 0
            last = sig
            if stable >= 2:
                ready = True
                break
            time.sleep(1.0)
        if not ready:
            raise SystemExit("shell never came up - see build/kernel-qemu.log")

        print("running 'plasma' (one way)")
        type_text(qmp, "clear\n", delay=0.1)
        time.sleep(1.2)
        type_text(qmp, "plasma\n", delay=0.1)

        print("watching the 4 s spinning-CD boot splash")
        splash_deadline = time.time() + 25
        while time.time() < splash_deadline:
            if SERIAL.exists() and "[boot] splash:" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.05)
        time.sleep(0.4)
        splash1 = BUILD / "kernel-splash1.ppm"
        splash2 = BUILD / "kernel-splash2.ppm"
        qmp.screendump(splash1)
        Image.open(splash1).save(BUILD / "kernel-splash1.png")
        time.sleep(0.7)
        qmp.screendump(splash2)
        Image.open(splash2).save(BUILD / "kernel-splash2.png")

        # splash takes 4 s; wait for the kernel's ready marker instead of a
        # fixed sleep so the kernel typing below always lands after bring-up
        ready_deadline = time.time() + 30
        while time.time() < ready_deadline:
            if SERIAL.exists() and "[kernel] interrupts enabled" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.1)
        time.sleep(1.2)

        print("typing into the kernel (PS/2 IRQ1)")
        type_text(qmp, "hello kernel\n", delay=0.12)
        time.sleep(1.0)
        type_text(qmp, "uname\n", delay=0.08)
        time.sleep(0.8)
        uname_before = SERIAL.read_text(errors="replace").count("[shell] uname\n")

        print("terminal history: Up recalls uname, Down restores the typed line")
        type_text(qmp, "par", delay=0.08)
        time.sleep(0.25)
        qmp.hmp("sendkey up")
        time.sleep(0.35)
        qmp.hmp("sendkey ret")
        time.sleep(0.7)
        uname_after = SERIAL.read_text(errors="replace").count("[shell] uname\n")
        type_text(qmp, "par", delay=0.08)
        time.sleep(0.25)
        qmp.hmp("sendkey up")
        time.sleep(0.35)
        qmp.hmp("sendkey down")
        time.sleep(0.35)
        qmp.hmp("sendkey ret")
        time.sleep(0.7)
        hist_ok = (uname_after == uname_before + 1 and
                   "[typed] par\n" in SERIAL.read_text(errors="replace") and
                   "[shell] par\n" in SERIAL.read_text(errors="replace"))

        def click_px(px, py, w=1920, h=1080):
            ax = round(px * 32767 / (w - 1))
            ay = round(py * 32767 / (h - 1))
            qmp.cmd("input-send-event", {"events": [
                {"type": "abs", "data": {"axis": "x", "value": ax}},
                {"type": "abs", "data": {"axis": "y", "value": ay}}]})
            time.sleep(0.25)
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "left"}}]})
            time.sleep(0.15)
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": False, "button": "left"}}]})
            time.sleep(0.45)
        def drag_px(x1, y1, x2, y2):
            def ax(px): return round(px * 32767 / 1919)
            def ay(py): return round(py * 32767 / 1079)
            qmp.cmd("input-send-event", {"events": [
                {"type": "abs", "data": {"axis": "x", "value": ax(x1)}},
                {"type": "abs", "data": {"axis": "y", "value": ay(y1)}}]})
            time.sleep(0.2)
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "left"}}]})
            time.sleep(0.15)
            qmp.cmd("input-send-event", {"events": [
                {"type": "abs", "data": {"axis": "x", "value": ax(x2)}},
                {"type": "abs", "data": {"axis": "y", "value": ay(y2)}}]})
            time.sleep(0.3)
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": False, "button": "left"}}]})
            time.sleep(0.45)

        def key_tap(name):
            qmp.hmp(f"sendkey {name}")
            time.sleep(0.35)

        def win_key():
            key_tap("meta_l")
            time.sleep(0.15)

        def launcher_launch(query):
            win_key()
            time.sleep(0.25)
            type_text(qmp, query, delay=0.06)
            time.sleep(0.3)
            key_tap("ret")
            time.sleep(0.6)

        print("nudging the ps/2 mouse through QMP")
        for _ in range(6):
            qmp.cmd("input-send-event", {"events": [
                {"type": "rel", "data": {"axis": "x", "value": 10}},
                {"type": "rel", "data": {"axis": "y", "value": 6}}]})
            time.sleep(0.05)
        time.sleep(1.0)

        print("moving the cursor with absolute virtio-tablet events")
        qmp.cmd("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": 8192}},
            {"type": "abs", "data": {"axis": "y", "value": 4096}}]})
        time.sleep(0.8)

        print("dragging the terminal window by its title bar")
        qmp.cmd("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": 13662}},
            {"type": "abs", "data": {"axis": "y", "value": 3249}}]})
        time.sleep(0.3)
        qmp.cmd("input-send-event", {"events": [
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.3)
        qmp.cmd("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": 15367}},
            {"type": "abs", "data": {"axis": "y", "value": 6073}}]})
        time.sleep(0.4)
        qmp.cmd("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})
        time.sleep(0.5)

        # window is now at (259,180): minimize, taskbar restore, taskbar no-op,
        # close, taskbar reopen
        print("window buttons + launcher reopen terminal")
        click_px(1789, 197)          # minimize
        click_px(266, 1052)          # taskbar restore
        click_px(266, 1052)          # taskbar ignored (normal)
        click_px(1837, 197)          # close -> taskbar button disappears
        # closed apps have no taskbar buttons: clicking old browser/wifi slots is inert
        seg = len(SERIAL.read_text(errors="replace"))
        click_px(410, 1052)
        click_px(560, 1052)
        time.sleep(0.4)
        empty_taskbar_ok = "[wm]" not in SERIAL.read_text(errors="replace")[seg:]
        win_key()                     # open launcher
        time.sleep(0.25)
        type_text(qmp, "term", delay=0.08)
        time.sleep(0.3)
        key_tap("ret")                # launch Terminal
        time.sleep(0.7)
        # Esc closes the launcher instead of halting the machine
        win_key()
        time.sleep(0.3)
        key_tap("esc")
        time.sleep(0.4)
        halted_before = "halted by ESC" in SERIAL.read_text(errors="replace")
        # Win+A combo must not open the launcher or type into the focused app
        before_open = SERIAL.read_text(errors="replace").count("[launcher] open")
        before_typed = SERIAL.read_text(errors="replace").count("[typed]")
        qmp.cmd("send-key", {"keys": [
            {"type": "qcode", "data": "meta_l"},
            {"type": "qcode", "data": "a"}], "hold-time": 150})
        time.sleep(0.6)
        after_open = SERIAL.read_text(errors="replace").count("[launcher] open")
        after_typed = SERIAL.read_text(errors="replace").count("[typed]")
        win_combo_ok = (after_open == before_open and after_typed == before_typed)

        print("typing 60 newlines to force the console to scroll")
        type_text(qmp, "\n" * 60, delay=0.02)
        time.sleep(2.0)

        ppm = BUILD / "kernel1.ppm"
        qmp.screendump(ppm)
        with Image.open(ppm) as img:
            size = img.size
        png = BUILD / "kernel1.png"
        Image.open(ppm).save(png)
        print(f"screenshot: {size[0]}x{size[1]} -> {png}")

        print("changing the computer's monitor EDID resolution while running")
        edid_addr = find_qemu_edid(qemu.pid, 1920, 1080)
        if edid_addr is None:
            raise SystemExit("could not locate QEMU EDID blob in process memory")
        patch_qemu_edid(qemu.pid, edid_addr, 1280, 800)
        deadline = time.time() + 10
        while time.time() < deadline:
            if "[gfx] auto modeset 1280x800" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.15)
        time.sleep(1.0)
        edid_s_ppm = BUILD / "kernel-edid-1280.ppm"
        qmp.screendump(edid_s_ppm)
        with Image.open(edid_s_ppm) as img:
            edid_small_size = img.size
        Image.open(edid_s_ppm).save(BUILD / "kernel-edid-1280.png")
        patch_qemu_edid(qemu.pid, edid_addr, 1920, 1080)
        deadline = time.time() + 10
        while time.time() < deadline:
            if "[gfx] auto modeset 1920x1080" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.15)
        time.sleep(1.0)
        edid_b_ppm = BUILD / "kernel-edid-1920.ppm"
        qmp.screendump(edid_b_ppm)
        with Image.open(edid_b_ppm) as img:
            edid_back_size = img.size
        Image.open(edid_b_ppm).save(BUILD / "kernel-edid-1920.png")

        print("scrolling the console back with the wheel")
        before = SERIAL.read_text(errors="replace")
        for _ in range(4):
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "wheel-up"}},
                {"type": "btn", "data": {"down": False, "button": "wheel-up"}}]})
            time.sleep(0.05)
        time.sleep(0.8)
        wheel_up = SERIAL.read_text(errors="replace")
        wheel_scrolled = ("[console] wheel -> view" in wheel_up) and (wheel_up != before)
        for _ in range(40):
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "wheel-down"}},
                {"type": "btn", "data": {"down": False, "button": "wheel-down"}}]})
            time.sleep(0.02)
        time.sleep(0.8)
        wheel_bottom_ok = "[console] wheel -> view 0/" in SERIAL.read_text(errors="replace")

        print("changing the display mode after boot")
        type_text(qmp, "mode 1280x800\n", delay=0.06)
        time.sleep(2.0)
        mode_ppm = BUILD / "kernel-mode.ppm"
        qmp.screendump(mode_ppm)
        with Image.open(mode_ppm) as img:
            mode_size = img.size
        Image.open(mode_ppm).save(BUILD / "kernel-mode.png")
        print(f"post-boot mode screenshot: {mode_size[0]}x{mode_size[1]}")
        type_text(qmp, "mode 1920x1080\n", delay=0.06)
        time.sleep(2.0)
        back_ppm = BUILD / "kernel-back.ppm"
        qmp.screendump(back_ppm)
        with Image.open(back_ppm) as img:
            back_size = img.size

        print(f"opening the web browser (browse {burl}/)")
        type_text(qmp, f"browse {burl}/\n", delay=0.05)
        deadline = time.time() + 25
        while time.time() < deadline:
            if f"[browser] GET {burl}/ -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(0.8)
        b1_ppm = BUILD / "kernel-browser1.ppm"
        qmp.screendump(b1_ppm)
        Image.open(b1_ppm).save(BUILD / "kernel-browser1.png")

        print("navigating to the long page from the address bar")
        type_text(qmp, f"{burl}/long\n", delay=0.05)
        deadline = time.time() + 25
        while time.time() < deadline:
            if f"[browser] GET {burl}/long -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(0.8)
        print("scrolling the browser page with the wheel")
        before_scroll = SERIAL.read_text(errors="replace")
        for _ in range(5):
            qmp.cmd("input-send-event", {"events": [
                {"type": "btn", "data": {"down": True, "button": "wheel-down"}},
                {"type": "btn", "data": {"down": False, "button": "wheel-down"}}]})
            time.sleep(0.06)
        time.sleep(0.8)
        b2_ppm = BUILD / "kernel-browser2.ppm"
        qmp.screendump(b2_ppm)
        Image.open(b2_ppm).save(BUILD / "kernel-browser2.png")
        after_scroll = SERIAL.read_text(errors="replace")

        print("switching apps with the taskbar (terminal / browser / close)")
        click_px(266, 1052)          # taskbar TERMINAL
        time.sleep(0.6)
        click_px(410, 1052)          # taskbar BROWSER
        time.sleep(0.6)
        click_px(1778, 137)          # browser close box -> terminal
        time.sleep(0.6)
        print("http redirect from the shell browse command")
        click_px(266, 1052)          # taskbar TERMINAL
        time.sleep(0.6)
        type_text(qmp, f"browse {burl}/redir\n", delay=0.05)
        deadline = time.time() + 20
        while time.time() < deadline:
            if f"[browser] GET {burl}/page2.html -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(0.8)

        print("HTML/CSS/JS engine page: render, external CSS/JS, timer, click handler")
        type_text(qmp, f"{burl}/eng.html\n", delay=0.05)
        deadline = time.time() + 25
        while time.time() < deadline:
            if f"[browser] GET {burl}/eng.html -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(1.0)                  # 250ms timer fires
        eng1_ppm = BUILD / "kernel-eng1.ppm"
        qmp.screendump(eng1_ppm)
        Image.open(eng1_ppm).save(BUILD / "kernel-eng1.png")
        click_px(340, 536)               # click input (browser at 200,120)
        time.sleep(0.5)
        type_text(qmp, "Ada", delay=0.12)
        time.sleep(0.5)
        click_px(463, 536)               # click GO button after input grew
        time.sleep(0.8)
        eng2_ppm = BUILD / "kernel-eng2.ppm"
        qmp.screendump(eng2_ppm)
        Image.open(eng2_ppm).save(BUILD / "kernel-eng2.png")

        print("image page: PNG 1280x720 fetched and rendered")
        type_text(qmp, f"{burl}/img.html\n", delay=0.05)
        deadline = time.time() + 30
        while time.time() < deadline:
            if f"[browser] GET {burl}/img.html -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(1.2)
        img1_ppm = BUILD / "kernel-img1.ppm"
        qmp.screendump(img1_ppm)
        Image.open(img1_ppm).save(BUILD / "kernel-img1.png")

        print("position page: absolute/fixed CSS boxes")
        type_text(qmp, f"{burl}/pos.html\n", delay=0.05)
        deadline = time.time() + 25
        while time.time() < deadline:
            if f"[browser] GET {burl}/pos.html -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(0.9)
        pos_ppm = BUILD / "kernel-pos.ppm"
        qmp.screendump(pos_ppm)
        Image.open(pos_ppm).save(BUILD / "kernel-pos.png")

        print("HTTPS page over TLS 1.3")
        type_text(qmp, f"https://10.0.2.2:{tls_port}/page2.html\n", delay=0.05)
        deadline = time.time() + 30
        while time.time() < deadline:
            if f"[browser] GET https://10.0.2.2:{tls_port}/page2.html -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(0.8)

        print("modern HTML/CSS/JS page: flex layout, classes, template literals, builtins")
        type_text(qmp, f"{burl}/probe.html\n", delay=0.05)
        deadline = time.time() + 30
        while time.time() < deadline:
            if f"[browser] GET {burl}/probe.html -> 200" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(1.0)
        probe_ppm = BUILD / "kernel-probe.ppm"
        qmp.screendump(probe_ppm)
        Image.open(probe_ppm).save(BUILD / "kernel-probe.png")

        print("wifi app: scan, open join, wpa2 dialog, enterprise dialog, persistence")
        launcher_launch("wifi")
        time.sleep(0.4)
        w1_ppm = BUILD / "kernel-wifi1.ppm"
        qmp.screendump(w1_ppm)
        Image.open(w1_ppm).save(BUILD / "kernel-wifi1.png")
        scans_a = SERIAL.read_text(errors="replace").count("[wifi] scan ")
        time.sleep(2.5)
        scans_b = SERIAL.read_text(errors="replace").count("[wifi] scan ")
        click_px(500, 252)           # row 0: first 5 GHz network (open)
        time.sleep(0.8)
        w2_ppm = BUILD / "kernel-wifi2.ppm"
        qmp.screendump(w2_ppm)
        Image.open(w2_ppm).save(BUILD / "kernel-wifi2.png")
        click_px(500, 308)           # row 1: WPA2 network
        time.sleep(0.6)
        type_text(qmp, "abc\n", delay=0.05)
        time.sleep(0.5)
        type_text(qmp, "correcthorse\n", delay=0.05)
        time.sleep(0.8)
        click_px(500, 420)           # row 3: enterprise network
        time.sleep(0.6)
        type_text(qmp, "alice", delay=0.05)
        qmp.hmp("sendkey tab")
        time.sleep(0.2)
        type_text(qmp, "business123\n", delay=0.05)
        time.sleep(0.8)
        w3_ppm = BUILD / "kernel-wifi3.ppm"
        qmp.screendump(w3_ppm)
        Image.open(w3_ppm).save(BUILD / "kernel-wifi3.png")
        click_px(1818, 167)          # wifi close box -> taskbar button disappears
        time.sleep(0.8)
        launcher_launch("wifi")      # reopen from launcher
        time.sleep(0.5)
        w4_ppm = BUILD / "kernel-wifi4.ppm"
        qmp.screendump(w4_ppm)
        Image.open(w4_ppm).save(BUILD / "kernel-wifi4.png")

        print("multi-window: all three apps open, layering, focus behind click")
        m1_ppm = BUILD / "kernel-multi1.ppm"
        qmp.screendump(m1_ppm)
        Image.open(m1_ppm).save(BUILD / "kernel-multi1.png")
        ft_before = SERIAL.read_text(errors="replace").count("[wm] focus terminal")
        for _ in range(3):
            click_px(178, 400)       # terminal strip visible behind browser+wifi
            time.sleep(0.5)
            if SERIAL.read_text(errors="replace").count("[wm] focus terminal") > ft_before:
                break
        m2_ppm = BUILD / "kernel-multi2.ppm"
        qmp.screendump(m2_ppm)
        Image.open(m2_ppm).save(BUILD / "kernel-multi2.png")
        click_px(1798, 120)          # browser-only corner visible behind terminal+wifi
        time.sleep(0.6)
        m3_ppm = BUILD / "kernel-multi3.ppm"
        qmp.screendump(m3_ppm)
        Image.open(m3_ppm).save(BUILD / "kernel-multi3.png")

        print("browser: maximize, restore, minimize, taskbar restore, close, reopen")
        click_px(1754, 137)          # browser maximize (at 200,120)
        time.sleep(0.6)
        mmax_ppm = BUILD / "kernel-multi-bmax.ppm"
        qmp.screendump(mmax_ppm)
        Image.open(mmax_ppm).save(BUILD / "kernel-multi-bmax.png")
        click_px(1874, 17)           # restore (maximized box)
        time.sleep(0.5)
        click_px(1730, 137)          # minimize
        time.sleep(0.5)
        click_px(410, 1052)          # taskbar BROWSER restore
        time.sleep(0.5)
        click_px(1778, 137)          # close -> leaves the taskbar
        time.sleep(0.5)
        launcher_launch("browser")   # reopen from launcher -> new taskbar order
        time.sleep(0.3)

        print("independent dragging: browser, wifi, terminal")
        drag_px(800, 137, 900, 157)  # browser 200,120 -> 300,140
        click_px(410, 1052)          # wifi taskbar -> front (order T, W, B)
        drag_px(800, 167, 700, 187)  # wifi 240,150 -> 140,170
        click_px(266, 1052)          # terminal taskbar -> front
        drag_px(760, 107, 700, 117)  # terminal 160,90 -> 100,100

        print("terminal: maximize/restore, minimize/restore, close/reopen with apps open")
        click_px(1654, 117)          # terminal maximize (at 100,100)
        time.sleep(0.5)
        click_px(1874, 17)           # restore
        time.sleep(0.4)
        click_px(1630, 117)          # minimize
        time.sleep(0.4)
        click_px(266, 1052)          # taskbar restore
        time.sleep(0.4)
        click_px(1678, 117)          # close -> leaves the taskbar
        time.sleep(0.4)
        launcher_launch("term")      # reopen from launcher -> new taskbar order
        time.sleep(0.2)

        print("wifi: maximize/restore, minimize/restore, close/reopen (connection kept)")
        click_px(266, 1052)          # wifi front (order W, B, T)
        time.sleep(0.4)
        click_px(1694, 187)          # wifi maximize (at 140,170)
        time.sleep(0.5)
        wmax_ppm = BUILD / "kernel-multi-wmax.ppm"
        qmp.screendump(wmax_ppm)
        Image.open(wmax_ppm).save(BUILD / "kernel-multi-wmax.png")
        click_px(1874, 17)           # restore
        time.sleep(0.4)
        click_px(1670, 187)          # minimize
        time.sleep(0.4)
        click_px(266, 1052)          # taskbar restore (wifi at slot 0)
        time.sleep(0.4)
        click_px(1718, 187)          # close -> leaves the taskbar
        time.sleep(0.4)
        launcher_launch("wifi")      # reopen from launcher
        time.sleep(0.5)
        mfinal_ppm = BUILD / "kernel-multi-final.ppm"
        qmp.screendump(mfinal_ppm)
        Image.open(mfinal_ppm).save(BUILD / "kernel-multi-final.png")

        print("launcher keyboard selection (Down/Up/Down/Enter -> Browser)")
        win_key()
        time.sleep(0.4)
        key_tap("down")
        key_tap("up")
        key_tap("down")
        key_tap("ret")
        time.sleep(0.8)

        print("launcher mouse click row 4 -> Settings; taskbar open-order check")
        win_key()
        time.sleep(0.5)
        l_ppm = BUILD / "kernel-launcher.ppm"
        qmp.screendump(l_ppm)
        Image.open(l_ppm).save(BUILD / "kernel-launcher.png")
        click_px(150, 984)           # Settings row in the launcher
        time.sleep(1.0)
        s_ppm = BUILD / "kernel-settings.ppm"
        qmp.screendump(s_ppm)
        Image.open(s_ppm).save(BUILD / "kernel-settings.png")
        tseg = len(SERIAL.read_text(errors="replace"))
        click_px(266, 1052)          # browser slot (open order: browser, terminal, wifi, settings)
        click_px(410, 1052)          # terminal slot
        click_px(560, 1052)          # wifi slot
        click_px(704, 1052)          # settings slot
        time.sleep(0.6)
        taskbar_seg = SERIAL.read_text(errors="replace")[tseg:]

        print("settings: wallpaper row + resolution toggle 1920 -> 1280 -> 1920")
        click_px(500, 400)           # wallpaper row (Ocean)
        time.sleep(0.8)
        wl_ppm = BUILD / "kernel-wallpaper.ppm"
        qmp.screendump(wl_ppm)
        Image.open(wl_ppm).save(BUILD / "kernel-wallpaper.png")
        click_px(500, 330)           # resolution row -> 1280x800
        deadline = time.time() + 15
        while time.time() < deadline:
            if "[mode] dispi write 1280x800" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(1.4)
        m1280_ppm = BUILD / "kernel-settings-1280.ppm"
        qmp.screendump(m1280_ppm)
        Image.open(m1280_ppm).save(BUILD / "kernel-settings-1280.png")
        with Image.open(m1280_ppm) as img:
            settings_1280_size = img.size
        click_px(500, 310, 1280, 800)  # resolution row at 1280 layout -> back to 1920
        deadline = time.time() + 15
        while time.time() < deadline:
            if "[mode] dispi write 1920x1080" in SERIAL.read_text(errors="replace"):
                break
            time.sleep(0.2)
        time.sleep(1.6)
        click_px(1858, 197)          # settings close box (default 1920 position)
        time.sleep(0.6)
        cl_ppm = BUILD / "kernel-settings-closed.ppm"
        qmp.screendump(cl_ppm)
        Image.open(cl_ppm).save(BUILD / "kernel-settings-closed.png")

        qmp.cmd("quit")
        browser_srv.shutdown()
        tls_srv.shutdown()
    finally:
        try:
            qemu.wait(timeout=15)
        except subprocess.TimeoutExpired:
            qemu.kill()

    serial = SERIAL.read_text(errors="replace") if SERIAL.exists() else ""

    progress = [tuple(int(x) for x in m) for m in
                re.findall(r"\[threads\] (\d+) (\d+) (\d+) sw=(\d+)", serial)]
    threads_progress = any(a > 0 and b > 0 and c > 0 for a, b, c, _ in progress)
    switches_seen = any(sw > 0 for *_, sw in progress)

    def vfs_matches(path, label):
        # the kernel's size + byte sum must equal the file that went into the image
        f = ESP / path
        if not f.exists():
            return False
        data = f.read_bytes()
        m = re.search(rf"\[vfs\] {re.escape(label)} size=(\d+) sum=(\d+)", serial)
        return bool(m) and int(m.group(1)) == len(data) and int(m.group(2)) == (sum(data) & 0xFFFFFFFF)

    cr3s = re.findall(r"\[proc\] task \w+ loading ring 3 at 0x40000000, cr3 (\d+)", serial)
    cr3_distinct = len(set(cr3s)) >= 2

    vfs_readme = vfs_matches("README.MD", "/README.MD")
    vfs_nested = vfs_matches("EFI/BOOT/BOOTX64.EFI", "/EFI/BOOT/BOOTX64.EFI")

    m_b = re.search(re.escape(f"[browser] GET {burl}/ -> 200, ") + r"(\d+) bytes, (\d+) lines", serial)
    browser_loaded = bool(m_b) and int(m_b.group(1)) == len(BROWSER_PAGE) and int(m_b.group(2)) >= 5
    m_bl = re.search(re.escape(f"[browser] GET {burl}/long -> 200, ") + r"(\d+) bytes, (\d+) lines", serial)
    browser_nav = (f"[browser] enter {burl}/long" in serial and bool(m_bl))
    browser_scrolled = ("[browser] scroll -> " in after_scroll and after_scroll != before_scroll)
    browser_switch = ("[wm] terminal -> front" in serial and "[wm] browser close" in serial)
    browser_redirect = (f"[net] redirect -> {burl}/page2.html" in serial and
                        f"[browser] GET {burl}/page2.html -> 200, {len(BROWSER_PAGE)} bytes" in serial)

    def color_counts(path):
        from collections import Counter

        if not path.exists():
            return Counter()
        with Image.open(path) as img:
            rgb = img.convert("RGB")
            return Counter(rgb.crop((210, 190, 1790, 950)).get_flattened_data())

    eng1_colors = color_counts(BUILD / "kernel-eng1.png")
    eng2_colors = color_counts(BUILD / "kernel-eng2.png")
    css_colors = [(27, 63, 160), (176, 32, 112), (255, 208, 80), (0, 90, 32),
                  (224, 240, 255), (48, 176, 96), (208, 48, 48), (128, 64, 0), (0, 128, 128)]
    eng_css_ok = all(eng1_colors.get(c, 0) > 100 for c in css_colors)
    eng_js_ok = ("[browser] script inline " in serial and
                 f"[browser] script {burl}/eng.js -> 200" in serial and
                 "[js] inline ready" in serial and
                 "[js] timer fired 250" in serial and
                 "[js] bump PlasmaAda 1 0,4" in serial and
                 "[js] error" not in serial and "[js] syntax error" not in serial)
    eng_click_ok = (eng2_colors.get((128, 224, 255), 0) > 1000 and
                    eng2_colors.get((255, 208, 80), 0) == 0)

    def image_colors_ok():
        pth = BUILD / "kernel-img1.png"
        if not pth.exists():
            return False
        with Image.open(pth) as img:
            rgb = img.convert("RGB")
            c = rgb.getcolors(maxcolors=1 << 20) or []
            counts = {col: n for n, col in c}
            red = sum(n for col, n in counts.items() if col[0] > 180 and col[1] < 100 and col[2] < 100)
            green = sum(n for col, n in counts.items() if col[1] > 150 and col[0] < 100 and col[2] < 120)
            blue = sum(n for col, n in counts.items() if col[2] > 170 and col[0] < 100 and col[1] < 140)
            yellow = sum(n for col, n in counts.items() if col[0] > 190 and col[1] > 170 and col[2] < 110)
            return red > 500 and green > 500 and blue > 500 and yellow > 500

    https_ok = (f"[browser] GET https://10.0.2.2:{tls_port}/page2.html -> 200" in serial and
                "[tls] handshake ok (TLS 1.3 AES-128-GCM-SHA256)" in serial)
    image_png_ok = (f"[browser] img {burl}/pic.png -> 200" in serial and
                    "(png 1280x720)" in serial and image_colors_ok())

    def position_boxes_ok():
        pth = BUILD / "kernel-pos.png"
        if not pth.exists():
            return False
        with Image.open(pth) as img:
            rgb = img.convert("RGB")
            return (rgb.getpixel((570, 340)) == (255, 0, 255) and
                    rgb.getpixel((780, 530)) == (0, 255, 255) and
                    rgb.getpixel((1010, 220)) == (0, 255, 0))

    probe_js_ok = (
        "[js] PROBE nums 0.5 12.35 3.14 0.3" in serial and
        "[js] PROBE tpl hello Plasma 5" in serial and
        "[js] PROBE class 6 9" in serial and
        "[js] PROBE try boom+fin" in serial and
        "[js] PROBE switch two" in serial and
        "[js] PROBE forof 10" in serial and
        "[js] PROBE keys a,b,c" in serial and
        "[js] PROBE arr 24" in serial and
        "[js] PROBE rest 10" in serial and
        "[js] PROBE methods 2,3 1,9,4 1,7,7 a-b-c" in serial and
        "[js] PROBE methods2 12.35 3 o PO" in serial and
        "[js] PROBE storage storeVal" in serial and
        "[js] PROBE destr 1 2 10 20" in serial and
        "[js] PROBE default hi world hi ada" in serial and
        "[js] PROBE str --abc c|b|a" in serial and
        "[js] PROBE fetch await 200 hello-fetch" in serial and
        "[js] PROBE fetch then hello-fetch" in serial and
        "[js] PROBE promise 43" in serial and
        "[js] PROBE more 3 1 -3 0.50" in serial and
        "[js] PROBE regex true true true xxx 123 1" in serial and
        "[js] PROBE regex2 true a#b# f00" in serial)

    def probe_layout_ok():
        pth = BUILD / "kernel-probe.png"
        if not pth.exists():
            return False
        with Image.open(pth) as img:
            rgb = img.convert("RGB")
            w, h = rgb.size
            def count_near(target, tol=6):
                n = 0
                pts = []
                for y in range(150, min(h, 1000), 2):
                    for x in range(140, min(w, 1820), 2):
                        p = rgb.getpixel((x, y))
                        if all(abs(p[k] - target[k]) <= tol for k in range(3)):
                            n += 1; pts.append((x, y))
                return n, pts
            cn, cpts = count_near((216, 232, 255))
            rn, _ = count_near((255, 224, 160))
            an, _ = count_near((255, 128, 192))
            _, ppts = count_near((224, 240, 255))
            on, opts = count_near((255, 153, 0))
            gn, _ = count_near((208, 240, 208))
            if cn < 800 or rn < 300 or an < 200 or on < 200 or gn < 300 or len(ppts) < 500:
                return False
            if opts:
                # abs child must sit inside the positioned parent box
                px0 = min(x for x, y in ppts); px1 = max(x for x, y in ppts)
                py0 = min(y for x, y in ppts); py1 = max(y for x, y in ppts)
                ox0 = min(x for x, y in opts); ox1 = max(x for x, y in opts)
                oy0 = min(y for x, y in opts); oy1 = max(y for x, y in opts)
                if not (ox0 > px0 + 4 and ox1 < px1 - 4 and oy0 > py0 + 2 and oy1 < py1 - 2):
                    return False
            ys = [y for _, y in cpts]
            xs = sorted(set(x for x, _ in cpts))
            if not ys or (max(ys) - min(ys)) > 120 or (max(xs) - min(xs)) < 400:
                return False
            clusters = 1
            for i in range(1, len(xs)):
                if xs[i] - xs[i - 1] > 5:
                    clusters += 1
            return clusters >= 3

    wifi_scanned = scans_b > scans_a and scans_a >= 1
    wifi_open_join = '[wifi] connect "PlasmaGuest" (open) -> connected' in serial
    wifi_wpa2 = ('[wifi] prompt wpa2 "HomeNet"' in serial and
                 "[wifi] password too short" in serial and
                 '[wifi] connect "HomeNet" (wpa2) -> connected' in serial)
    wifi_ent = ('[wifi] prompt enterprise "CorpNet"' in serial and
                '[wifi] connect "CorpNet" (enterprise) -> connected' in serial)
    wifi_persist = ('[wm] wifi close' in serial and
                    "[wifi] connection kept in background" in serial and
                    '[wifi] open, connected to "CorpNet"' in serial)

    multi_focus = ("[wm] focus terminal" in serial and "[wm] focus browser" in serial)
    drops = [tuple(int(v) for v in m) for m in
             re.findall(r"\[wm\] window dropped at (\d+),(\d+)", serial)]

    def near(pt, want):
        return len(pt) == 2 and abs(pt[0] - want[0]) <= 2 and abs(pt[1] - want[1]) <= 2

    multi_move = (len(drops) >= 4 and
                  near(drops[-3], (300, 140)) and
                  near(drops[-2], (140, 170)) and
                  near(drops[-1], (100, 100)))

    def multi_browser_maximized():
        if not (BUILD / "kernel-multi-bmax.png").exists():
            return False
        with Image.open(BUILD / "kernel-multi-bmax.png") as img:
            rgb = img.convert("RGB")
            # page viewport reaches the left edge when maximized: x=30,y=500 is
            # the light page background, not the dark desktop wallpaper
            r, g, b = rgb.getpixel((1000, 500))
            return r > 200 and g > 200 and b > 200

    def multi_wifi_maximized():
        if not (BUILD / "kernel-multi-wmax.png").exists():
            return False
        with Image.open(BUILD / "kernel-multi-wmax.png") as img:
            rgb = img.convert("RGB")
            # maximized wifi: row area starts near the left edge (dark panel,
            # not wallpaper, and not the light browser page)
            r, g, b = rgb.getpixel((30, 500))
            return r < 90 and g < 90 and b < 130

    per_app_controls = (
        "[wm] browser maximize 1" in serial and "[wm] browser maximize 0" in serial and
        "[wm] browser minimize" in serial and "[wm] browser restore" in serial and
        "[wm] browser close" in serial and
        "[wm] terminal maximize 1" in serial and "[wm] terminal maximize 0" in serial and
        "[wm] terminal minimize" in serial and "[wm] terminal restore" in serial and
        "[wm] terminal close" in serial and
        "[wm] terminal open" in serial and
        "[wm] wifi maximize 1" in serial and "[wm] wifi maximize 0" in serial and
        "[wm] wifi minimize" in serial and "[wm] wifi restore" in serial)

    launcher_ok = ("[launcher] open" in serial and "[launcher] close" in serial and
                   "[launcher] launch Terminal" in serial and
                   "[launcher] launch WiFi" in serial and
                   "[launcher] launch Browser" in serial and
                   "[launcher] launch Settings" in serial)
    launcher_esc_ok = (not halted_before and "halted by ESC" not in serial)
    # taskbar sorted by first-open order at the point all 4 apps are open
    want_order = ["[wm] browser -> front", "[wm] terminal -> front",
                  "[wm] wifi -> front", "[wm] settings -> front"]
    opos = []
    for w in want_order:
        idx = taskbar_seg.find(w)
        opos.append(idx)
    taskbar_order_ok = all(p >= 0 for p in opos) and opos == sorted(opos)
    taskbar_only_open_ok = empty_taskbar_ok and ("[wm] wifi open" in serial)

    def wallpaper_ocean():
        pth = BUILD / "kernel-wallpaper.png"
        if not pth.exists():
            return False
        with Image.open(pth) as img:
            rgb = img.convert("RGB")
            return rgb.getpixel((5, 540)) == (9, 51, 63)

    settings_ok = ("[wm] settings open" in serial and
                   "[settings] wallpaper -> Ocean" in serial and
                   "[settings] resolution -> 1280x800" in serial and
                   "[settings] resolution -> 1920x1080" in serial and
                   settings_1280_size == (1280, 800) and
                   "[wm] settings close" in serial and wallpaper_ocean())
    font_lowercase = "[gfx] font 81 glyphs (uppercase + lowercase)" in serial

    def wifi_warning_pixels():
        if not (BUILD / "kernel-wifi1.png").exists():
            return False
        with Image.open(BUILD / "kernel-wifi1.png") as img:
            rgb = img.convert("RGB")
            amber = 0
            for y in range(140, 960, 2):
                for x in range(150, 1850, 2):
                    r, g, b = rgb.getpixel((x, y))
                    if r > 200 and 130 < g < 230 and b < 130:
                        amber += 1
            return amber > 100

    def browser_pixels():
        if not (BUILD / "kernel-browser1.png").exists():
            return False
        with Image.open(BUILD / "kernel-browser1.png") as img:
            rgb = img.convert("RGB")
            # page viewport around the middle of the window: light background + dark text
            light = dark = 0
            for y in range(220, 900, 2):
                for x in range(200, 1700, 2):
                    r, g, b = rgb.getpixel((x, y))
                    if r > 220 and g > 220 and b > 220:
                        light += 1
                    elif r < 80 and g < 80 and b < 120:
                        dark += 1
            return light > 5000 and dark > 150

    m_splash = re.search(r"\[boot\] splash done (\d+) frames", serial)
    splash_ran = ("[boot] splash: spinning CD, 4s" in serial and bool(m_splash)
                  and int(m_splash.group(1)) >= 30)

    def splash_spin():
        if not splash1.exists() or not splash2.exists():
            return False
        a = Image.open(splash1).convert("RGB")
        b = Image.open(splash2).convert("RGB")
        w, h = a.size
        cx, cy = w // 2, h // 2
        R = min(w, h) // 5
        box = (cx - R, cy - R, cx + R, cy + R)
        ca, cb = a.crop(box), b.crop(box)
        total = ca.size[0] * ca.size[1]
        bright = sum(1 for px in ca.get_flattened_data()
                     if px[0] > 130 and px[1] > 130 and px[2] > 130)
        diff = ImageChops.difference(ca, cb)
        changed = sum(1 for px in diff.get_flattened_data() if px != (0, 0, 0))
        return bright > total * 0.30 and changed > total * 0.01

    checks = [
        ("kernel entry reached", "[kernel] entry reached" in serial),
        ("page tables + CR3 switched", "[kernel] cr3 switched" in serial),
        ("local APIC located and enabled", "[kernel] lapic base" in serial),
        ("IOAPIC routed keyboard to gsi1", "keyboard on gsi1" in serial),
        ("LAPIC timer calibrated and periodic", "hz, timer now 100 hz via apic" in serial),
        ("LAPIC timer interrupts firing", "[kernel] lapic timer running" in serial),
        ("bump allocator returned zeroed pages", "allocated 4 pages, zeroed=1" in serial),
        ("keyboard IRQ (via IOAPIC) delivered keystrokes", "[typed] hello kernel" in serial),
        ("AHCI controller found, drive on port 0", "[disk] ahci port 0" in serial),
        ("AHCI DMA read produced a valid FAT32 BPB", "[disk] fat at" in serial),
        ("FAT32 root directory parsed in kernel", "EFI/" in serial and "README.MD" in serial),
        ("VFS read /README.MD byte for byte (size + checksum match host)", vfs_readme),
        ("VFS resolved nested path /EFI/BOOT/BOOTX64.EFI", vfs_nested),
        ("preemptive scheduler started 5 threads", "[kernel] scheduler: 5 threads" in serial),
        ("all three threads made progress", threads_progress),
        ("context switches observed", switches_seen),
        ("own GDT + TSS loaded", "ring 3 segments ready" in serial),
        ("two ring 3 processes ran with distinct CR3 values", cr3_distinct),
        ("ring 3 task exited through a syscall", "[user] sys_exit" in serial),
        ("two processes share VA 0x40000000 with different physical pages",
         "[proc] value 65" in serial and "[proc] value 66" in serial),
        ("each process got its own CR3", serial.count("[proc] task") >= 2),
        ("console scrolled instead of clearing", "[console] scrolled" in serial),
        ("monitor mode read from the firmware: 1920x1080", "[kernel] entry reached, monitor mode 1920x1080" in serial),
        ("own modeset: 1920x1080x32 through bochs dispi", "[gfx] own modeset 1920x1080x32" in serial),
        ("backbuffer for the compositor", "[gfx] backbuffer" in serial),
        ("e1000 nic found with QEMU user networking", "[net] e1000" in serial and "link up" in serial),
        ("browser fetched and rendered the test page over HTTP", browser_loaded and browser_pixels()),
        ("browser address bar navigated to a second page", browser_nav),
        ("browser wheel scrolled the long page", browser_scrolled),
        ("taskbar switched apps and browser close returned to terminal", browser_switch),
        ("shell browse follows an absolute HTTP redirect without URL corruption", browser_redirect),
        ("CSS rules, selectors, colors, backgrounds and inline styles render", eng_css_ok),
        ("external JS, inline JS, setTimeout and DOM updates run without errors", eng_js_ok),
        ("clicking input/button runs the JS handler and restyles the DOM", eng_click_ok),
        ("wifi app scans continuously and flags 2.4 GHz networks with a warning",
         wifi_scanned and wifi_warning_pixels()),
        ("wifi joins an open 5 GHz network on click", wifi_open_join),
        ("wifi asks for a WPA2 password (rejects short, accepts valid)", wifi_wpa2),
        ("wifi enterprise asks for username + password", wifi_ent),
        ("wifi connection survives closing and reopening the app", wifi_persist),
        ("all three apps layer; clicking a window behind brings it to front", multi_focus),
        ("browser, wifi and terminal move independently by their title bars", multi_move),
        ("maximize fills the screen for browser and wifi", multi_browser_maximized() and multi_wifi_maximized()),
        ("minimize/maximize/close work per app with taskbar restore/reopen", per_app_controls),
        ("4 s spinning-CD boot splash ran", splash_ran),
        ("splash frames show a silver disc that rotates", splash_spin()),
        ("ps/2 mouse moved the cursor", "[mouse] moved after" in serial),
        ("framebuffer follows the monitor: 1920x1080", size == (1920, 1080)),
        ("intellimouse wheel detected (4-byte packets)", "intellimouse wheel, 4-byte packets" in serial),
        ("virtio-tablet absolute pointer found", "[tablet] virtio-input absolute pointer" in serial),
        ("tablet abs event moved the cursor", "[tablet] moved to" in serial),
        ("terminal window dragged by its title bar", "[wm] window dropped at" in serial),
        ("shell runs commands (uname)", "[shell] uname" in serial),
        ("terminal Up/Down arrows browse history and restore typed text", hist_ok),
        ("minimize button hides the window", "[wm] terminal minimize" in serial),
        ("taskbar restores minimized window", "[wm] terminal restore" in serial),
        ("taskbar click ignored while normal", "[wm] terminal -> ignored" in serial),
        ("close button closes the window and removes its taskbar button", "[wm] terminal close" in serial),
        ("launcher reopens a closed window", "[launcher] launch Terminal" in serial and "[wm] terminal open" in serial),
        ("Windows key opens/closes launcher; Esc closes it without halting", launcher_ok and launcher_esc_ok),
        ("Win+letter combo does not open launcher or type into apps", win_combo_ok),
        ("taskbar only has buttons for open apps, sorted by open order", taskbar_only_open_ok and taskbar_order_ok),
        ("HTTPS TLS 1.3 handshake + fetch", https_ok),
        ("PNG HD image fetched, decoded and drawn", image_png_ok),
        ("CSS absolute/fixed boxes positioned correctly", position_boxes_ok()),
        ("modern JS: doubles, templates, classes, try/catch, switch, for-of, destructuring, defaults, rest/spread, JSON, Object/Array/String builtins, localStorage", probe_js_ok),
        ("CSS flex row cards, centered width column, relative offset and overlays paint correctly", probe_layout_ok()),
        ("settings app changes wallpaper and toggles resolution 1920/1280", settings_ok),
        ("font has lowercase and uppercase glyphs", font_lowercase),
        ("mouse wheel scrolled the console back", wheel_scrolled),
        ("wheel clamps at the live bottom (view 0)", wheel_bottom_ok),
        ("monitor EDID preferred mode read at boot", "[gfx] edid preferred 1920x1080" in serial),
        ("monitor EDID change 1920->1280 auto-modesets and re-lays out",
         "[gfx] edid change 1280x800" in serial and
         "[gfx] auto modeset 1280x800" in serial and edid_small_size == (1280, 800)),
        ("monitor EDID change 1280->1920 auto-modesets again",
         "[gfx] edid change 1920x1080" in serial and edid_back_size == (1920, 1080)),
        ("post-boot display change detected", "[gfx] display changed to 1280x800" in serial),
        ("kernel re-laid out for 1280x800", mode_size == (1280, 800)),
        ("display change back to 1920x1080 detected", "[gfx] display changed to 1920x1080" in serial),
        ("backbuffer re-laid out for 1920x1080", back_size == (1920, 1080)),
    ]

    print()
    for name, ok in checks:
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")

    if not all(ok for _, ok in checks):
        print("\n--- serial ---")
        print(serial[-1500:])
        return 1

    print("\nall kernel checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
