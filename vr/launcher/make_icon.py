# Cat icon: flood-fill the white background from the borders (inner white stars stay), soft edge, square canvas,
# then ICO (PNG entries 16..256) + 32-bit BMP (BITMAPV4, alpha mask) for SDL's window icon.
import sys, struct, subprocess, numpy as np
from collections import deque
src, w, h, out = sys.argv[1], 203, 248, sys.argv[2]
a = np.frombuffer(open(src, 'rb').read(), np.uint8).reshape(h, w, 4).astype(np.float32)
rgb = a[..., :3]
white = (rgb.min(axis=2) > 225)
bg = np.zeros((h, w), bool)
q = deque()
for y in range(h):
    for x in (0, w - 1):
        if white[y, x] and not bg[y, x]: bg[y, x] = True; q.append((y, x))
for x in range(w):
    for y in (0, h - 1):
        if white[y, x] and not bg[y, x]: bg[y, x] = True; q.append((y, x))
while q:
    y, x = q.popleft()
    for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        ny, nx = y + dy, x + dx
        if 0 <= ny < h and 0 <= nx < w and white[ny, nx] and not bg[ny, nx]:
            bg[ny, nx] = True; q.append((ny, nx))
alpha = np.where(bg, 0.0, 255.0)
edge = bg & (rgb.min(axis=2) < 250)
alpha[edge] = np.clip((255 - rgb.min(axis=2)[edge]) * 2.0, 0, 255)
side = int(max(w, h) * 1.04)
canvas = np.zeros((side, side, 4), np.float32)
oy, ox = (side - h) // 2, (side - w) // 2
canvas[oy:oy + h, ox:ox + w, :3] = rgb
canvas[oy:oy + h, ox:ox + w, 3] = alpha
open(out + '/square.rgba', 'wb').write(canvas.astype(np.uint8).tobytes())
def ff(n, fmt):
    args = ['ffmpeg', '-v', 'error', '-f', 'rawvideo', '-pix_fmt', 'rgba', '-s', f'{side}x{side}', '-i', out + '/square.rgba',
            '-vf', f'scale={n}:{n}:flags=lanczos']
    args += (['-f', 'image2pipe', '-vcodec', 'png', '-'] if fmt == 'png' else ['-f', 'rawvideo', '-pix_fmt', 'rgba', '-'])
    return subprocess.run(args, capture_output=True).stdout
sizes = [16, 24, 32, 48, 64, 128, 256]
blobs = [ff(n, 'png') for n in sizes]
ico = struct.pack('<HHH', 0, 1, len(sizes))
off = 6 + 16 * len(sizes)
for n, b in zip(sizes, blobs):
    ico += struct.pack('<BBBBHHII', n % 256, n % 256, 0, 0, 1, 32, len(b), off); off += len(b)
ico += b''.join(blobs)
open(out + '/gr2vr.ico', 'wb').write(ico)
open(out + '/preview.png', 'wb').write(ff(256, 'png'))
n = 128
px = np.frombuffer(ff(n, 'raw'), np.uint8).reshape(n, n, 4)
bgra = px[::-1, :, [2, 1, 0, 3]].tobytes()
hdr = struct.pack('<IiiHHIIiiII', 108, n, n, 1, 32, 3, len(bgra), 2835, 2835, 0, 0)
hdr += struct.pack('<IIII', 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000) + struct.pack('<I', 0x73524742) + b'\0' * 36 + b'\0' * 12
fileh = struct.pack('<2sIHHI', b'BM', 14 + len(hdr) + len(bgra), 0, 0, 14 + len(hdr))
open(out + '/window_icon.bmp', 'wb').write(fileh + hdr + bgra)
print('ico', len(ico), 'bmp', 14 + len(hdr) + len(bgra), 'background share', round(float(bg.mean()), 2))
