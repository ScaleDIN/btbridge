"""Save what the dongle's LCD shows as a PNG (console command "shot").

    python tools/lcdshot.py COM19 out.png [scale] [command-before-shot] [wait-seconds]

The optional command (e.g. "uitest fail Wrong code") is sent first; the shot is taken after the wait.
Needs pyserial and Pillow.
"""
import sys
import time
import serial
from PIL import Image


def main():
    port, out = sys.argv[1], sys.argv[2]
    scale = int(sys.argv[3]) if len(sys.argv) > 3 else 4
    pre = sys.argv[4] if len(sys.argv) > 4 else None
    wait = float(sys.argv[5]) if len(sys.argv) > 5 else 0.5
    for _ in range(20):
        try:
            s = serial.Serial(port, 115200, timeout=0.2)
            break
        except serial.SerialException:
            time.sleep(0.5)
    else:
        sys.exit("could not open " + port)
    s.dtr = True
    time.sleep(0.3)
    s.read(100000)
    if pre:
        s.write((pre + "\n").encode())
        time.sleep(wait)
        s.read(100000)
    s.write(b"shot\n")
    rows, w, h, deadline = [], 0, 0, time.time() + 10
    buf = b""
    while time.time() < deadline:
        buf += s.read(65536)
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            line = line.strip().decode(errors="replace")
            if line.startswith("SHOT END"):
                deadline = 0
                break
            if line.startswith("SHOT "):
                _, w, h = line.split()
                w, h = int(w), int(h)
            elif w and len(line) == w * 4:
                rows.append(line)
    s.close()
    if not w or len(rows) != h:
        sys.exit(f"incomplete shot: {len(rows)} of {h} rows")
    img = Image.new("RGB", (w, h))
    for y, row in enumerate(rows):
        for x in range(w):
            v = int(row[x * 4:x * 4 + 4], 16)
            r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
            img.putpixel((x, y), (r * 255 // 31, g * 255 // 63, b * 255 // 31))
    img.resize((w * scale, h * scale), Image.NEAREST).save(out)
    print("saved", out)


if __name__ == "__main__":
    main()
