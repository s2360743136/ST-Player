"""生成程序图标 apps/player/resources/player.ico。

只用 Python 标准库：自己做超采样抗锯齿光栅化，再按 ICO 格式打包（小尺寸用 32 位 BMP，256 用 PNG）。
图标是 exe 的资源，任务管理器、资源管理器、任务栏、托盘都从它取图；改了设计重新跑一遍即可：

    python scripts/make_icon.py                      # 写到默认位置
    python scripts/make_icon.py --preview out.png    # 另外输出一张各尺寸并排的预览图

设计：蓝紫渐变圆角方块 + 白色播放三角；32 像素及以上再加四个取景框角标，表示截图/录屏。
小尺寸（16~24）去掉角标、放大三角形，保证在任务栏和托盘里依然清楚。
"""

from __future__ import annotations

import argparse
import math
import struct
import zlib
from pathlib import Path

# 各尺寸：16/20/24 是 100%/125%/150% 缩放下的小图标（托盘、标题栏），32/40/48/64 是任务栏和资源管理器，
# 128/256 是资源管理器的大图标、超大图标
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]

# 渐变两端颜色：左上天蓝 #38BDF8，右下靛蓝 #4F46E5（和界面主色 #3B82F6 同一色系）
TOP_LEFT = (56, 189, 248)
BOTTOM_RIGHT = (79, 70, 229)
WHITE = (255, 255, 255)

DEFAULT_OUTPUT = Path(__file__).resolve().parent.parent / "apps" / "player" / "resources" / "player.ico"


# ---------------------------------------------------------------------------
# 几何：都在"像素坐标"里算，(0,0) 是左上角，size 是边长
# ---------------------------------------------------------------------------

def in_rounded_rect(x: float, y: float, left: float, top: float, right: float, bottom: float, radius: float) -> bool:
    # 把点夹进内缩 radius 的矩形，再看到夹后点的距离：圆角外的四个角距离会大于 radius
    cx = min(max(x, left + radius), right - radius)
    cy = min(max(y, top + radius), bottom - radius)
    return (x - cx) ** 2 + (y - cy) ** 2 <= radius * radius


def segment_distance(px: float, py: float, ax: float, ay: float, bx: float, by: float) -> float:
    dx, dy = bx - ax, by - ay
    length2 = dx * dx + dy * dy
    t = 0.0 if length2 == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / length2))
    qx, qy = ax + t * dx, ay + t * dy
    return math.hypot(px - qx, py - qy)


class RoundedTriangle:
    """圆角三角形 = 先把三角形按内切圆心缩小 radius，再向外"膨胀" radius。

    缩小 radius 的三角形和原三角形相似，相似中心是内切圆心、比例是 (内切圆半径 - radius) / 内切圆半径。
    """

    def __init__(self, vertices: list[tuple[float, float]], radius: float) -> None:
        (ax, ay), (bx, by), (cx, cy) = vertices
        a = math.hypot(bx - cx, by - cy)  # 顶点 A 对边的长度
        b = math.hypot(ax - cx, ay - cy)
        c = math.hypot(ax - bx, ay - by)
        perimeter = a + b + c
        ix = (a * ax + b * bx + c * cx) / perimeter
        iy = (a * ay + b * by + c * cy) / perimeter
        area = abs((bx - ax) * (cy - ay) - (cx - ax) * (by - ay)) / 2
        inradius = 2 * area / perimeter
        scale = max(0.0, (inradius - radius) / inradius)
        self.points = [(ix + (vx - ix) * scale, iy + (vy - iy) * scale) for vx, vy in vertices]
        self.radius = radius

    def contains(self, x: float, y: float) -> bool:
        p = self.points
        # 同侧判定：三条边的叉积同号就在三角形内部
        signs = []
        for i in range(3):
            (ax, ay), (bx, by) = p[i], p[(i + 1) % 3]
            signs.append((bx - ax) * (y - ay) - (by - ay) * (x - ax))
        if all(s >= 0 for s in signs) or all(s <= 0 for s in signs):
            return True
        return min(segment_distance(x, y, *p[i], *p[(i + 1) % 3]) for i in range(3)) <= self.radius


def make_design(size: int):
    """返回 (背景圆角矩形参数, 前景图形列表)。前景图形是 (判定函数, 不透明度)。"""
    small = size <= 24
    # 小图标铺满整格，像素都留给内容；大图标四周留一点边，和系统图标的视觉大小一致
    inset = 0.0 if small else size * 0.035
    side = size - 2 * inset
    radius = side * (0.20 if small else 0.22)
    background = (inset, inset, size - inset, size - inset, radius)

    # 播放三角形：重心略偏右（三角形的视觉重心比几何中心靠左），小尺寸放大一些
    height = side * (0.50 if small else 0.40)
    width = height * 0.88
    center_x = inset + side * 0.53
    center_y = inset + side * 0.50
    left = center_x - width * 0.45
    triangle = RoundedTriangle(
        [(left, center_y - height / 2), (left, center_y + height / 2), (left + width, center_y)],
        radius=size * (0.02 if small else 0.035),
    )
    shapes = [(triangle.contains, 1.0)]

    if not small:
        # 取景框四个角标：每个角是两段圆头线段（胶囊）拼成的 L
        frame = side * 0.66
        arm = side * 0.16
        half_thick = side * 0.03
        fx0 = inset + (side - frame) / 2
        fy0 = inset + (side - frame) / 2
        fx1, fy1 = fx0 + frame, fy0 + frame
        segments = []
        for cx, cy, sx, sy in ((fx0, fy0, 1, 1), (fx1, fy0, -1, 1), (fx0, fy1, 1, -1), (fx1, fy1, -1, -1)):
            segments.append((cx, cy, cx + sx * arm, cy))
            segments.append((cx, cy, cx, cy + sy * arm))

        def in_brackets(x: float, y: float) -> bool:
            return any(segment_distance(x, y, *seg) <= half_thick for seg in segments)

        shapes.append((in_brackets, 0.9))
    return background, shapes


def render(size: int) -> bytes:
    """画一个尺寸，返回自上而下的 RGBA 字节（非预乘）。"""
    (left, top, right, bottom, radius), shapes = make_design(size)
    samples = 8 if size <= 48 else 4  # 每像素 8x8 / 4x4 个采样点，小图标多采样，边缘更干净
    pixels = bytearray(size * size * 4)
    for py in range(size):
        for px in range(size):
            acc_r = acc_g = acc_b = acc_a = 0.0
            for sy in range(samples):
                y = py + (sy + 0.5) / samples
                for sx in range(samples):
                    x = px + (sx + 0.5) / samples
                    if not in_rounded_rect(x, y, left, top, right, bottom, radius):
                        continue
                    # 沿左上 → 右下对角线渐变
                    t = min(1.0, max(0.0, (x + y) / (2 * size)))
                    r = TOP_LEFT[0] + (BOTTOM_RIGHT[0] - TOP_LEFT[0]) * t
                    g = TOP_LEFT[1] + (BOTTOM_RIGHT[1] - TOP_LEFT[1]) * t
                    b = TOP_LEFT[2] + (BOTTOM_RIGHT[2] - TOP_LEFT[2]) * t
                    for test, opacity in shapes:
                        if test(x, y):
                            r += (WHITE[0] - r) * opacity
                            g += (WHITE[1] - g) * opacity
                            b += (WHITE[2] - b) * opacity
                            break
                    acc_r += r
                    acc_g += g
                    acc_b += b
                    acc_a += 1.0
            offset = (py * size + px) * 4
            if acc_a > 0:
                # 累加的是"颜色 × 覆盖"，除以覆盖得到边缘像素的真实颜色，覆盖率就是透明度
                pixels[offset] = round(acc_r / acc_a)
                pixels[offset + 1] = round(acc_g / acc_a)
                pixels[offset + 2] = round(acc_b / acc_a)
                pixels[offset + 3] = round(255 * acc_a / (samples * samples))
    return bytes(pixels)


# ---------------------------------------------------------------------------
# 编码：PNG 和 ICO
# ---------------------------------------------------------------------------

def png_bytes(rgba: bytes, width: int, height: int) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    rows = b"".join(b"\x00" + rgba[y * width * 4:(y + 1) * width * 4] for y in range(height))  # 每行前加滤波类型 0
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)  # 8 位、RGBA
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")


def bmp_icon_bytes(rgba: bytes, size: int) -> bytes:
    """ICO 里的 32 位 BMP：BITMAPINFOHEADER（高度写两倍，含掩码）+ 自下而上的 BGRA + 1 位 AND 掩码。"""
    mask_row = ((size + 31) // 32) * 4  # 掩码每行按 4 字节对齐
    pixel_bytes = bytearray()
    mask = bytearray()
    for y in reversed(range(size)):
        row = rgba[y * size * 4:(y + 1) * size * 4]
        bits = bytearray(mask_row)
        for x in range(size):
            r, g, b, a = row[x * 4:x * 4 + 4]
            pixel_bytes += bytes((b, g, r, a))
            if a == 0:
                bits[x // 8] |= 0x80 >> (x % 8)  # 全透明的像素在老式掩码里也标成透明
        mask += bits
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, len(pixel_bytes) + len(mask), 0, 0, 0, 0)
    return header + bytes(pixel_bytes) + bytes(mask)


def ico_bytes(images: list[tuple[int, bytes]]) -> bytes:
    directory = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries = b""
    payload = b""
    for size, data in images:
        dim = 0 if size >= 256 else size  # 目录里 0 表示 256
        entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset)
        payload += data
        offset += len(data)
    return directory + entries + payload


def main() -> None:
    parser = argparse.ArgumentParser(description="生成播放器程序图标")
    parser.add_argument("output", nargs="?", type=Path, default=DEFAULT_OUTPUT, help="ICO 输出路径")
    parser.add_argument("--preview", type=Path, help="另外输出一张各尺寸并排的 PNG 预览图")
    args = parser.parse_args()

    rendered = {size: render(size) for size in SIZES}
    images = [(size, png_bytes(rendered[size], size, size) if size >= 256 else bmp_icon_bytes(rendered[size], size))
              for size in SIZES]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(ico_bytes(images))
    print(f"已生成 {args.output}（{len(SIZES)} 个尺寸）")

    if args.preview:
        # 预览图：深色、浅色两条底，各尺寸从左到右排开
        gap = 16
        width = sum(SIZES) + gap * (len(SIZES) + 1)
        height = (max(SIZES) + gap * 2) * 2
        sheet = bytearray(width * height * 4)
        for band, background in enumerate(((32, 32, 36), (240, 240, 244))):
            for y in range(band * height // 2, (band + 1) * height // 2):
                for x in range(width):
                    sheet[(y * width + x) * 4:(y * width + x) * 4 + 4] = bytes((*background, 255))
            x0 = gap
            y0 = band * height // 2 + gap
            for size in SIZES:
                rgba = rendered[size]
                for y in range(size):
                    for x in range(size):
                        r, g, b, a = rgba[(y * size + x) * 4:(y * size + x) * 4 + 4]
                        index = ((y0 + y) * width + x0 + x) * 4
                        for c, value in enumerate((r, g, b)):
                            sheet[index + c] = round(value * a / 255 + sheet[index + c] * (255 - a) / 255)
                x0 += size + gap
        args.preview.write_bytes(png_bytes(bytes(sheet), width, height))
        print(f"预览图：{args.preview}")


if __name__ == "__main__":
    main()
