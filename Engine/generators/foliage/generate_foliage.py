import base64
import io
import json
import math
import pathlib
import random
import struct

import numpy as np
from PIL import Image, ImageDraw

REPO = pathlib.Path(__file__).resolve().parents[3]
TEX_DIR = REPO / "Engine" / "content" / "textures" / "foliage"
MAT_DIR = REPO / "Engine" / "content" / "materials" / "foliage"
MOD_DIR = REPO / "Engine" / "content" / "models" / "foliage"
FIXTURE_MOD_DIR = REPO / "tests" / "fixtures" / "content" / "models" / "foliage"


def vadd(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def vsub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def vmul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def vdot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def vcross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def vnorm(a):
    l = math.sqrt(max(0.0, vdot(a, a)))
    return (a[0] / l, a[1] / l, a[2] / l) if l > 1e-9 else (0.0, 1.0, 0.0)


def fnv1a_64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def write_gltf(path: pathlib.Path, verts, indices, name: str):
    pos_buf, norm_buf, uv_buf, idx_buf = bytearray(), bytearray(), bytearray(), bytearray()
    pmin, pmax = [1e9, 1e9, 1e9], [-1e9, -1e9, -1e9]
    for p, n, uv in verts:
        for k in range(3):
            pmin[k] = min(pmin[k], p[k])
            pmax[k] = max(pmax[k], p[k])
        pos_buf.extend(struct.pack("<3f", *p))
        norm_buf.extend(struct.pack("<3f", *n))
        uv_buf.extend(struct.pack("<2f", *uv))
    for i in indices:
        idx_buf.extend(struct.pack("<I", i))
    for b in (pos_buf, norm_buf, uv_buf, idx_buf):
        while len(b) % 4 != 0:
            b.append(0)
    o_pos = 0
    o_norm = len(pos_buf)
    o_uv = o_norm + len(norm_buf)
    o_idx = o_uv + len(uv_buf)
    blob = bytes(pos_buf + norm_buf + uv_buf + idx_buf)
    gltf = {
        "asset": {"version": "2.0", "generator": "WorldEngine Foliage Generator"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": name, "mesh": 0}],
        "meshes": [{"name": name, "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3}]}],
        "buffers": [{"uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode("ascii"), "byteLength": len(blob)}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": o_pos, "byteLength": len(verts) * 12, "target": 34962},
            {"buffer": 0, "byteOffset": o_norm, "byteLength": len(verts) * 12, "target": 34962},
            {"buffer": 0, "byteOffset": o_uv, "byteLength": len(verts) * 8, "target": 34962},
            {"buffer": 0, "byteOffset": o_idx, "byteLength": len(indices) * 4, "target": 34963},
        ],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": len(verts), "type": "VEC3", "min": pmin, "max": pmax},
            {"bufferView": 1, "componentType": 5126, "count": len(verts), "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": len(verts), "type": "VEC2"},
            {"bufferView": 3, "componentType": 5125, "count": len(indices), "type": "SCALAR"},
        ],
    }
    path.write_text(json.dumps(gltf, indent=2), encoding="utf-8")


def write_wmodel_v6(path: pathlib.Path, verts, indices, material_slot: str, node_name: str,
                    source_rel: str, source_bytes: bytes, asset_id: int):
    pmin, pmax = [1e9, 1e9, 1e9], [-1e9, -1e9, -1e9]
    for p, _, _ in verts:
        for k in range(3):
            pmin[k] = min(pmin[k], float(p[k]))
            pmax[k] = max(pmax[k], float(p[k]))
    out = bytearray()
    def app_str(s: str):
        b = s.encode("utf-8")
        out.extend(struct.pack("<I", len(b)))
        out.extend(b)
    out.extend(b"WMDL")
    out.extend(struct.pack("<12I", 6, 0, 1, 0, len(verts), len(indices), 1, 1, 1, 1, 0, 0))
    fp = fnv1a_64(source_bytes) if source_bytes else 0
    out.extend(struct.pack("<QIQBfI", fp, 1, 0, 0, 1.0, 0))
    app_str(source_rel)
    out.extend(struct.pack("<BQ", 0, asset_id))
    out.extend(struct.pack("<6f", *(pmin + pmax)))
    out.extend(struct.pack("<IIi6f", 0, len(indices), 0, *(pmin + pmax)))
    out.extend(struct.pack("<IIi", 0, 1, -1))
    out.extend(struct.pack("<ii10f", -1, 0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0))
    app_str(node_name)
    app_str(material_slot)
    for p, n, uv in verts:
        out.extend(struct.pack("<8f", p[0], p[1], p[2], n[0], n[1], n[2], uv[0], uv[1]))
    if indices:
        out.extend(struct.pack(f"<{len(indices)}I", *indices))
    out.extend(b"COLL")
    out.extend(struct.pack("<BIfI", 0, 1, 0.05, 32))
    app_str("Default")
    out.extend(struct.pack("<I", 0))
    path.write_bytes(bytes(out))


def gen_grass_texture():
    W, H = 1024, 1024
    arr = np.zeros((H, W, 4), dtype=np.uint8)
    y = np.linspace(0.0, 1.0, H)[:, None]
    for strip in range(4):
        x0, x1 = strip * 192, (strip + 1) * 192
        lx = np.linspace(-1.0, 1.0, 192)[None, :]
        midrib = np.exp(-((lx * 9.0) ** 2))
        rng_s = np.random.default_rng(100 + strip)
        col_fibers = rng_s.uniform(-0.03, 0.03, (1, 192, 1))
        fine_vein = 0.5 + 0.5 * np.cos(lx * math.pi * 22.0)
        edge_shade = 1.0 - 0.14 * (lx ** 2)
        t_tip = 1.0 - y
        c0, c1, c2 = [
            (np.array([28.0, 58.0, 20.0]), np.array([76.0, 132.0, 40.0]), np.array([138.0, 170.0, 58.0])),
            (np.array([24.0, 50.0, 18.0]), np.array([62.0, 118.0, 34.0]), np.array([116.0, 152.0, 50.0])),
            (np.array([34.0, 62.0, 22.0]), np.array([86.0, 136.0, 38.0]), np.array([156.0, 174.0, 66.0])),
            (np.array([26.0, 54.0, 18.0]), np.array([70.0, 124.0, 34.0]), np.array([128.0, 156.0, 48.0])),
        ][strip]
        w_mid = np.clip(t_tip * 1.4, 0.0, 1.0)[..., None]
        w_top = np.clip((t_tip - 0.54) / 0.46, 0.0, 1.0)[..., None]
        col = c0 * (1.0 - w_mid) + c1 * w_mid
        col = col * (1.0 - w_top) + c2 * w_top
        col = col * (0.96 + 0.04 * fine_vein[..., None] + col_fibers) * edge_shade[..., None]
        col += midrib[..., None] * np.array([18.0, 24.0, 8.0])
        grain = rng_s.normal(0.0, 2.2, (H, 192, 1))
        arr[:, x0:x1, :3] = np.clip(col + grain, 0, 255).astype(np.uint8)
        arr[:, x0:x1, 3] = 255
    rng_g = np.random.default_rng(42)
    lx_g = np.linspace(-1.0, 1.0, 256)[None, :]
    shade_g = 1.0 - 0.16 * (lx_g ** 2)
    t_g = 1.0 - y
    g_base = np.array([128.0, 146.0, 62.0])
    g_tip = np.array([212.0, 202.0, 114.0])
    g_col = (g_base * (1.0 - t_g[..., None]) + g_tip * t_g[..., None]) * shade_g[..., None]
    g_noise = rng_g.normal(0.0, 3.8, (H, 256, 1))
    arr[:, 768:1024, :3] = np.clip(g_col + g_noise, 0, 255).astype(np.uint8)
    arr[:, 768:1024, 3] = 255
    buf = io.BytesIO()
    Image.fromarray(arr, "RGBA").save(buf, format="PNG")
    wtex_p = TEX_DIR / "grass_tuft.wtex"
    aid = fnv1a_64(b"asset:engine/textures/foliage/grass_tuft.wtex")
    hdr = f"# Texture asset\nassetid: 0x{aid:016X}\nusage: color\n---payload\n".encode("utf-8")
    wtex_p.write_bytes(hdr + buf.getvalue())


def gen_bush_texture():
    W, H = 1024, 1024
    arr = np.zeros((H, W, 4), dtype=np.uint8)
    rng_np = np.random.default_rng(77)
    y = np.linspace(0.0, 1.0, H)[:, None]
    x256 = np.linspace(0.0, 1.0, 256)[None, :]

    bv = 0.60 * (0.5 + 0.5 * np.sin(x256 * 42.0 + np.sin(y * 14.0) * 1.4)) + 0.40 * (0.5 + 0.5 * np.cos(x256 * 88.0 - np.sin(y * 28.0) * 1.1))
    arr[:, :256, 0] = np.clip(54 + bv * 42 + rng_np.normal(0, 3.5, (H, 256)), 0, 255)
    arr[:, :256, 1] = np.clip(40 + bv * 32 + rng_np.normal(0, 2.8, (H, 256)), 0, 255)
    arr[:, :256, 2] = np.clip(28 + bv * 22 + rng_np.normal(0, 2.5, (H, 256)), 0, 255)
    arr[:, :256, 3] = 255

    palettes = [
        (np.array([42.0, 92.0, 30.0]), np.array([84.0, 146.0, 48.0]), np.array([124.0, 174.0, 62.0])),
        (np.array([32.0, 74.0, 24.0]), np.array([64.0, 124.0, 38.0]), np.array([96.0, 152.0, 52.0])),
        (np.array([26.0, 60.0, 20.0]), np.array([50.0, 100.0, 32.0]), np.array([78.0, 128.0, 44.0])),
    ]
    t_tip = 1.0 - y
    lx = np.linspace(-1.0, 1.0, 256)[None, :]
    midrib = np.exp(-((lx * 10.0) ** 2))
    diag = np.sin((t_tip * 18.0 - np.abs(lx) * 8.0) * math.pi) * 0.5 + 0.5
    lateral_soft = (diag ** 2.2) * np.exp(-((np.abs(lx) - 0.45) ** 2) * 2.5) * 0.08
    edge_darken = 1.0 - 0.14 * (lx ** 2)

    for idx, (c_base, c_mid, c_tip) in enumerate(palettes):
        x0, x1 = 256 + idx * 256, 256 + (idx + 1) * 256
        mottle = (np.sin(y * 19.0 + idx) * np.cos(lx * 7.0 + idx * 1.7) * 0.045)[..., None]
        w1 = np.clip(t_tip * 1.35, 0.0, 1.0)[..., None]
        w2 = np.clip((t_tip - 0.50) / 0.50, 0.0, 1.0)[..., None]
        col = c_base * (1.0 - w1) + c_mid * w1
        col = col * (1.0 - w2) + c_tip * w2
        col = col * (edge_darken[..., None] + mottle + lateral_soft[..., None])
        col += midrib[..., None] * np.array([16.0, 22.0, 8.0]) * (1.0 - 0.5 * t_tip[..., None])
        noise = rng_np.normal(0.0, 2.5, (H, 256, 1))
        arr[:, x0:x1, :3] = np.clip(col + noise, 0, 255).astype(np.uint8)
        arr[:, x0:x1, 3] = 255

    im = Image.fromarray(arr, "RGBA")
    buf = io.BytesIO()
    im.save(buf, format="PNG")
    wtex_p = TEX_DIR / "bush_leaves.wtex"
    aid = fnv1a_64(b"asset:engine/textures/foliage/bush_leaves.wtex")
    hdr = f"# Texture asset\nassetid: 0x{aid:016X}\nusage: color\n---payload\n".encode("utf-8")
    wtex_p.write_bytes(hdr + buf.getvalue())


def gen_wild_flower_texture():
    W, H = 1024, 1024
    arr = np.zeros((H, W, 4), dtype=np.uint8)
    rng_np = np.random.default_rng(303)
    y = np.linspace(0.0, 1.0, H)[:, None]
    lx = np.linspace(-1.0, 1.0, 320)[None, :]
    midrib = np.exp(-((lx * 9.0) ** 2))
    edge_s = 1.0 - 0.14 * (lx ** 2)
    t_tip = 1.0 - y
    col = (np.array([30.0, 64.0, 20.0]) * (1.0 - t_tip[..., None]) + np.array([82.0, 138.0, 42.0]) * t_tip[..., None]) * edge_s[..., None]
    col += midrib[..., None] * np.array([14.0, 20.0, 6.0])
    arr[:, :320, :3] = np.clip(col + rng_np.normal(0.0, 2.2, (H, 320, 1)), 0, 255).astype(np.uint8)
    arr[:, :320, 3] = 255

    py = np.linspace(0.0, 1.0, 500)[:, None]
    px = np.linspace(-1.0, 1.0, 324)[None, :]
    p_rib = np.exp(-((px * 6.0) ** 2)) * 0.03 + np.cos(px * math.pi * 6.0) * 0.015
    petal_w = (np.array([250.0, 248.0, 242.0]) * (1.0 - (py ** 1.4)[..., None]) + np.array([240.0, 214.0, 132.0]) * (py ** 1.4)[..., None])
    arr[:500, 336:660, :3] = np.clip(petal_w * (0.98 + p_rib[..., None]) + rng_np.normal(0.0, 1.8, (500, 324, 1)), 0, 255).astype(np.uint8)
    arr[:500, 336:660, 3] = 255

    px2 = np.linspace(-1.0, 1.0, 348)[None, :]
    b_rib = np.cos(px2 * math.pi * 6.0) * 0.02
    petal_b = (np.array([154.0, 184.0, 248.0]) * (1.0 - (py ** 1.2)[..., None]) + np.array([68.0, 90.0, 192.0]) * (py ** 1.2)[..., None])
    arr[:500, 676:1024, :3] = np.clip(petal_b * (0.97 + b_rib[..., None]) + rng_np.normal(0.0, 1.8, (500, 348, 1)), 0, 255).astype(np.uint8)
    arr[:500, 676:1024, 3] = 255

    gy = np.linspace(-1.0, 1.0, 504)[:, None]
    gx = np.linspace(-1.0, 1.0, 324)[None, :]
    rad = np.sqrt(gx ** 2 + gy ** 2)
    stipple = (np.sin(gx * 45.0) * np.sin(gy * 45.0)) * 12.0 + rng_np.normal(0.0, 8.0, (504, 324))
    arr[520:, 336:660, 0] = np.clip(242.0 - 44.0 * np.clip(rad, 0.0, 1.0) + stipple, 0, 255)
    arr[520:, 336:660, 1] = np.clip(182.0 - 52.0 * np.clip(rad, 0.0, 1.0) + stipple * 0.8, 0, 255)
    arr[520:, 336:660, 2] = np.clip(36.0 - 10.0 * np.clip(rad, 0.0, 1.0), 0, 255)
    arr[520:, 336:660, 3] = 255

    py2 = np.linspace(0.0, 1.0, 504)[:, None]
    petal_y = (np.array([252.0, 224.0, 88.0]) * (1.0 - (py2 ** 1.3)[..., None]) + np.array([224.0, 152.0, 36.0]) * (py2 ** 1.3)[..., None])
    arr[520:, 676:1024, :3] = np.clip(petal_y + rng_np.normal(0.0, 1.8, (504, 348, 1)), 0, 255).astype(np.uint8)
    arr[520:, 676:1024, 3] = 255
    buf = io.BytesIO()
    Image.fromarray(arr, "RGBA").save(buf, format="PNG")
    wtex_p = TEX_DIR / "wild_flower.wtex"
    aid = fnv1a_64(b"asset:engine/textures/foliage/wild_flower.wtex")
    hdr = f"# Texture asset\nassetid: 0x{aid:016X}\nusage: color\n---payload\n".encode("utf-8")
    wtex_p.write_bytes(hdr + buf.getvalue())


class MeshCollector:
    def __init__(self):
        self.verts = []
        self.indices = []

    def add_vert(self, p, n, uv):
        self.verts.append((tuple(float(x) for x in p), vnorm(n), (float(uv[0]), float(uv[1]))))
        return len(self.verts) - 1

    def add_tri(self, a, b, c):
        self.indices.extend((a, b, c))

    def add_blade(self, origin, yaw, lean, height, width_base, arch, segments, u_min, u_max):
        fwd = (math.sin(yaw), 0.0, math.cos(yaw))
        right = (math.cos(yaw), 0.0, -math.sin(yaw))
        rings_f, rings_b = [], []
        for s in range(segments + 1):
            t = s / segments
            w = width_base * math.sin((1.0 - t) * math.pi * 0.5) ** 0.72 * (1.0 - 0.14 * t)
            c = width_base * 0.18 * (1.0 - t)
            reach = lean * (t ** 1.42) + arch * (t ** 2.2)
            cy = origin[1] + height * (t - 0.16 * (t ** 2.5))
            cx, cz = origin[0] + fwd[0] * reach, origin[2] + fwd[2] * reach
            tangent = vnorm((fwd[0] * (lean * 1.42 * (t + 0.01) ** 0.42 + arch * 2.2 * (t + 0.01) ** 1.2),
                             height * (1.0 - 0.40 * (t ** 1.5)),
                             fwd[2] * (lean * 1.42 * (t + 0.01) ** 0.42 + arch * 2.2 * (t + 0.01) ** 1.2)))
            n_mid = vnorm(vcross(right, tangent))
            if n_mid[1] < 0.0:
                n_mid = vmul(n_mid, -1.0)
            n_up = vnorm(vadd(n_mid, (0.0, 0.55, 0.0)))
            n_dn = vnorm(vadd(vmul(n_mid, -1.0), (0.0, 0.35, 0.0)))
            uv_y, u_mid = 1.0 - t, 0.5 * (u_min + u_max)
            if s == segments:
                rings_f.append((self.add_vert((cx, cy, cz), n_up, (u_mid, 0.0)),))
                rings_b.append((self.add_vert((cx, cy, cz), n_dn, (u_mid, 0.0)),))
            else:
                pl = vadd((cx, cy, cz), vmul(right, -w * 0.5))
                pm = vadd((cx, cy, cz), vmul(n_mid, c))
                pr = vadd((cx, cy, cz), vmul(right, w * 0.5))
                rings_f.append((self.add_vert(pl, n_up, (u_min, uv_y)), self.add_vert(pm, n_up, (u_mid, uv_y)), self.add_vert(pr, n_up, (u_max, uv_y))))
                rings_b.append((self.add_vert(pl, n_dn, (u_min, uv_y)), self.add_vert(pm, n_dn, (u_mid, uv_y)), self.add_vert(pr, n_dn, (u_max, uv_y))))
        for s in range(segments):
            r0, r1 = rings_f[s], rings_f[s + 1]
            b0, b1 = rings_b[s], rings_b[s + 1]
            if len(r1) == 1:
                self.add_tri(r0[0], r0[1], r1[0]); self.add_tri(r0[1], r0[2], r1[0])
                self.add_tri(b0[1], b0[0], b1[0]); self.add_tri(b0[2], b0[1], b1[0])
            else:
                self.add_tri(r0[0], r0[1], r1[1]); self.add_tri(r0[0], r1[1], r1[0])
                self.add_tri(r0[1], r0[2], r1[2]); self.add_tri(r0[1], r1[2], r1[1])
                self.add_tri(b0[1], b0[0], b1[1]); self.add_tri(b0[0], b1[0], b1[1])
                self.add_tri(b0[2], b0[1], b1[2]); self.add_tri(b0[1], b1[1], b1[2])

    def add_tube(self, spine_pts, r0, r1, sides, u_range, v_range):
        rings = []
        n_pts = len(spine_pts)
        for i, pt in enumerate(spine_pts):
            t = i / max(1, n_pts - 1)
            r = r0 * (1.0 - t) + r1 * t
            tang = vnorm(vsub(spine_pts[1], spine_pts[0])) if i == 0 else (vnorm(vsub(spine_pts[-1], spine_pts[-2])) if i == n_pts - 1 else vnorm(vsub(spine_pts[i + 1], spine_pts[i - 1])))
            up_ref = (1.0, 0.0, 0.0) if abs(tang[1]) > 0.9 else (0.0, 1.0, 0.0)
            ax = vnorm(vcross(up_ref, tang))
            ay = vnorm(vcross(tang, ax))
            ring = []
            v_coord = v_range[0] * (1.0 - t) + v_range[1] * t
            for s in range(sides + 1):
                ang = (s / sides) * math.tau
                dir_r = vadd(vmul(ax, math.cos(ang)), vmul(ay, math.sin(ang)))
                u_coord = u_range[0] + (s / sides) * (u_range[1] - u_range[0])
                ring.append(self.add_vert(vadd(pt, vmul(dir_r, r)), dir_r, (u_coord, v_coord)))
            rings.append(ring)
        for i in range(n_pts - 1):
            for s in range(sides):
                a, b, c, d = rings[i][s], rings[i][s + 1], rings[i + 1][s], rings[i + 1][s + 1]
                self.add_tri(a, b, d); self.add_tri(a, d, c)


def add_organic_leaf(mc, origin, yaw, pitch, roll, length, width, u_center, u_half, v_bot, v_top,
                     canopy_center=None, segs=4, droop=0.14):
    cy, sy = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    cr, sr = math.cos(roll), math.sin(roll)
    fwd = vnorm((sy * cp, sp, cy * cp))
    right0 = (cy, 0.0, -sy)
    up0 = vnorm(vcross(right0, fwd))
    right = vadd(vmul(right0, cr), vmul(up0, sr))
    up = vadd(vmul(up0, cr), vmul(right0, -sr))

    def to_world(lx, ly, lz):
        return vadd(origin, vadd(vmul(right, lx), vadd(vmul(fwd, ly), vmul(up, lz))))

    def make_normal(pos, front=True):
        base_n = up if front else vmul(up, -1.0)
        if canopy_center is not None:
            sph_n = vnorm(vsub(pos, canopy_center))
            return vnorm(vadd(vmul(base_n, 0.42), vmul(sph_n, 0.78 if front else 0.55)))
        return vnorm(vadd(base_n, (0.0, 0.35, 0.0)))

    rings_f, rings_b = [], []
    p0 = to_world(0.0, 0.0, 0.0)
    rings_f.append((mc.add_vert(p0, make_normal(p0, True), (u_center, v_bot)),))
    rings_b.append((mc.add_vert(p0, make_normal(p0, False), (u_center, v_bot)),))

    for s in range(1, segs):
        t = s / segs
        half_w = width * 0.5 * (math.sin(math.pi * (t ** 0.65)) ** 0.78) * (1.0 - 0.12 * t)
        z_arch = length * (0.08 * math.sin(t * math.pi) - droop * (t ** 2.1))
        cup = width * 0.06 * math.sin(t * math.pi)
        v_coord = v_bot * (1.0 - t) + v_top * t
        pts = [
            (-half_w, length * t, z_arch + cup, u_center - u_half * (half_w / (width * 0.5 + 1e-6))),
            (0.0, length * t, z_arch - cup * 0.45, u_center),
            (half_w, length * t, z_arch + cup, u_center + u_half * (half_w / (width * 0.5 + 1e-6))),
        ]
        rf, rb = [], []
        for lx, ly, lz, u_c in pts:
            wp = to_world(lx, ly, lz)
            rf.append(mc.add_vert(wp, make_normal(wp, True), (u_c, v_coord)))
            rb.append(mc.add_vert(wp, make_normal(wp, False), (u_c, v_coord)))
        rings_f.append(tuple(rf))
        rings_b.append(tuple(rb))

    ptip = to_world(0.0, length, -length * droop)
    rings_f.append((mc.add_vert(ptip, make_normal(ptip, True), (u_center, v_top)),))
    rings_b.append((mc.add_vert(ptip, make_normal(ptip, False), (u_center, v_top)),))

    rf0, rf1 = rings_f[0], rings_f[1]
    rb0, rb1 = rings_b[0], rings_b[1]
    mc.add_tri(rf0[0], rf1[1], rf1[0]); mc.add_tri(rf0[0], rf1[2], rf1[1])
    mc.add_tri(rb0[0], rb1[0], rb1[1]); mc.add_tri(rb0[0], rb1[1], rb1[2])

    for s in range(1, segs - 1):
        a0, a1 = rings_f[s], rings_f[s + 1]
        b0, b1 = rings_b[s], rings_b[s + 1]
        mc.add_tri(a0[0], a0[1], a1[1]); mc.add_tri(a0[0], a1[1], a1[0])
        mc.add_tri(a0[1], a0[2], a1[2]); mc.add_tri(a0[1], a1[2], a1[1])
        mc.add_tri(b0[1], b0[0], b1[1]); mc.add_tri(b0[0], b1[0], b1[1])
        mc.add_tri(b0[2], b0[1], b1[2]); mc.add_tri(b0[1], b1[1], b1[2])

    rl, rt = rings_f[-2], rings_f[-1]
    rbl, rbt = rings_b[-2], rings_b[-1]
    mc.add_tri(rl[0], rl[1], rt[0]); mc.add_tri(rl[1], rl[2], rt[0])
    mc.add_tri(rbl[1], rbl[0], rbt[0]); mc.add_tri(rbl[2], rbl[1], rbt[0])


def add_rounded_petal(mc, head, bx, bz, tilt, yaw, base_r, length, width, cup_lift, droop, u_range, v_range, segs=4):
    pdir = vadd(vmul(bx, math.cos(yaw)), vmul(bz, math.sin(yaw)))
    pright = vadd(vmul(bx, -math.sin(yaw)), vmul(bz, math.cos(yaw)))

    def p_world(lat, lon_t, lift):
        return vadd(head, vadd(vmul(pdir, base_r + lon_t * length),
                               vadd(vmul(pright, lat), vmul(tilt, lift))))

    rings_f, rings_b = [], []
    for s in range(segs + 1):
        t = s / segs
        if s == 0:
            half_w = width * 0.16
        elif s == segs:
            half_w = width * 0.24
        else:
            half_w = width * 0.5 * (0.28 + 0.72 * math.sin(math.pi * (t ** 0.78)))
        lift = cup_lift * math.sin(t * math.pi * 0.75) - droop * (t ** 2.2)
        edge_cup = width * 0.12 * math.sin(t * math.pi)
        v_coord = v_range[1] * (1.0 - t) + v_range[0] * t
        n_up = vnorm(vadd(tilt, vmul(pdir, 0.22 * (1.0 - t))))
        n_dn = vnorm(vmul(n_up, -1.0))

        u_mid = 0.5 * (u_range[0] + u_range[1])
        u_span = 0.5 * (u_range[1] - u_range[0]) * (half_w / (width * 0.5 + 1e-6))
        if s == segs:
            pts = [(-half_w, t * 0.96, lift + edge_cup * 0.4, u_mid - u_span),
                   (0.0, t, lift - edge_cup * 0.1, u_mid),
                   (half_w, t * 0.96, lift + edge_cup * 0.4, u_mid + u_span)]
        else:
            pts = [(-half_w, t, lift + edge_cup, u_mid - u_span),
                   (0.0, t, lift, u_mid),
                   (half_w, t, lift + edge_cup, u_mid + u_span)]
        rf, rb = [], []
        for lat, lt, lf, uc in pts:
            wp = p_world(lat, lt, lf)
            rf.append(mc.add_vert(wp, n_up, (uc, v_coord)))
            rb.append(mc.add_vert(wp, n_dn, (uc, v_coord)))
        rings_f.append(rf)
        rings_b.append(rb)

    for s in range(segs):
        a0, a1 = rings_f[s], rings_f[s + 1]
        b0, b1 = rings_b[s], rings_b[s + 1]
        mc.add_tri(a0[0], a0[1], a1[1]); mc.add_tri(a0[0], a1[1], a1[0])
        mc.add_tri(a0[1], a0[2], a1[2]); mc.add_tri(a0[1], a1[2], a1[1])
        mc.add_tri(b0[1], b0[0], b1[1]); mc.add_tri(b0[0], b1[0], b1[1])
        mc.add_tri(b0[2], b0[1], b1[2]); mc.add_tri(b0[1], b1[1], b1[2])


def build_grass_cluster(lod=0):
    mc, rng = MeshCollector(), random.Random(101)
    clumps = [(0.0, 0.0, 15), (0.14, 0.09, 10), (-0.13, 0.10, 10), (0.02, -0.14, 9)] if lod == 0 else (
        [(0.0, 0.0, 9), (0.13, 0.08, 6), (-0.12, 0.09, 6)] if lod == 1 else [(0.0, 0.0, 9), (0.10, -0.08, 5)])
    segs = 5 if lod == 0 else (3 if lod == 1 else 2)
    strip_ranges = [(0.02, 0.16), (0.21, 0.35), (0.40, 0.54), (0.58, 0.72)]
    for c_idx, (cx, cz, count) in enumerate(clumps):
        for i in range(count):
            ang = (i / count) * math.tau + rng.uniform(-0.22, 0.22) + c_idx * 0.7
            rad = rng.uniform(0.01, 0.11)
            u0, u1 = strip_ranges[(c_idx + i) % 4]
            tier = i % 3
            h = rng.uniform(0.32, 0.52) if tier == 0 else (rng.uniform(0.52, 0.78) if tier == 1 else rng.uniform(0.74, 0.94))
            mc.add_blade((cx + math.cos(ang) * rad, 0.0, cz + math.sin(ang) * rad), ang,
                         rng.uniform(0.08, 0.26), h, rng.uniform(0.032, 0.052),
                         rng.uniform(0.10, 0.24), segs, u0, u1)
    culm_count = 3 if lod == 0 else (2 if lod == 1 else 0)
    for k in range(culm_count):
        ang = k * (math.tau / culm_count) + 0.55
        bx, bz, h = math.cos(ang) * 0.05, math.sin(ang) * 0.05, rng.uniform(0.92, 1.08)
        fwd = (math.sin(ang), 0.0, math.cos(ang))
        pts = [(bx + fwd[0] * (t ** 1.7) * 0.28, h * (t - 0.12 * (t ** 2.6)), bz + fwd[2] * (t ** 1.7) * 0.28)
               for t in (0.0, 0.32, 0.65, 0.85, 1.0)]
        mc.add_tube(pts, 0.008, 0.0025, 4, (0.03, 0.15), (1.0, 0.0))
        floret_pairs = 5 if lod == 0 else 3
        for fp in range(floret_pairs):
            ft = 0.74 + 0.24 * (fp / max(1, floret_pairs - 1))
            f_org = (bx + fwd[0] * (ft ** 1.7) * 0.28, h * (ft - 0.12 * (ft ** 2.6)), bz + fwd[2] * (ft ** 1.7) * 0.28)
            for side in (-1, 1):
                fang = ang + side * 0.38 + fp * 0.35
                fr = vnorm((math.sin(fang) * 0.65 + fwd[0] * 0.35, 0.55 - 0.35 * (fp / floret_pairs), math.cos(fang) * 0.65 + fwd[2] * 0.35))
                f_ortho = vnorm(vcross(fr, (0.0, 1.0, 0.0)))
                p_mid = vadd(f_org, vmul(fr, 0.026))
                p_tip = vadd(f_org, vadd(vmul(fr, 0.052), (0.0, -0.012, 0.0)))
                fn = vnorm(vadd((0.0, 0.80, 0.0), vmul(fr, 0.35)))
                i0 = mc.add_vert(f_org, fn, (0.87, 0.90))
                i1 = mc.add_vert(vadd(p_mid, vmul(f_ortho, 0.012)), fn, (0.94, 0.50))
                i2 = mc.add_vert(vsub(p_mid, vmul(f_ortho, 0.012)), fn, (0.80, 0.50))
                i3 = mc.add_vert(p_tip, fn, (0.87, 0.10))
                mc.add_tri(i0, i1, i3); mc.add_tri(i0, i3, i2)
                mc.add_tri(i0, i3, i1); mc.add_tri(i0, i2, i3)
    return mc


def build_bush_cluster(lod=0):
    mc, rng, canopy_center = MeshCollector(), random.Random(202), (0.0, 0.36, 0.0)
    limb_count = 7 if lod == 0 else (5 if lod == 1 else 3)
    twig_tips = []
    for b in range(limb_count):
        ang = (b / limb_count) * math.tau + rng.uniform(-0.18, 0.18)
        dx, dz, r_spread, h_tip = math.sin(ang), math.cos(ang), rng.uniform(0.24, 0.38), rng.uniform(0.36, 0.54)
        p0 = (dx * 0.02, -0.02, dz * 0.02)
        p1 = (dx * r_spread * 0.34, h_tip * 0.38, dz * r_spread * 0.34)
        p2 = (dx * r_spread * 0.74, h_tip * 0.72, dz * r_spread * 0.74)
        p3 = (dx * r_spread, h_tip, dz * r_spread)
        mc.add_tube([p0, p1, p2, p3], 0.024, 0.006, 5 if lod == 0 else 4, (0.02, 0.22), (1.0, 0.0))
        twig_tips.append((p1, ang + 0.15))
        twig_tips.append((p2, ang - 0.25))
        twig_tips.append((p3, ang))
        if lod <= 1:
            for side in (-1, 1) if lod == 0 else (1,):
                sub_ang = ang + side * rng.uniform(0.45, 0.85)
                s_tip = (p1[0] + math.sin(sub_ang) * 0.24, p1[1] + 0.22, p1[2] + math.cos(sub_ang) * 0.24)
                mc.add_tube([p1, vadd(vmul(vadd(p1, s_tip), 0.5), (0.0, 0.04, 0.0)), s_tip], 0.013, 0.004, 4, (0.02, 0.22), (1.0, 0.0))
                twig_tips.append((s_tip, sub_ang))
    crown_tip = (0.01, 0.60, -0.01)
    mc.add_tube([(0.0, -0.02, 0.0), (-0.01, 0.30, 0.01), crown_tip], 0.028, 0.007, 5 if lod == 0 else 4, (0.02, 0.22), (1.0, 0.0))
    twig_tips.append(((0.0, 0.38, 0.0), 1.0))
    twig_tips.append((crown_tip, 0.0))

    hue_centers = [0.375, 0.625, 0.875]
    leaves_per_node = 10 if lod == 0 else (5 if lod == 1 else 3)
    leaf_segs = 4 if lod == 0 else 2
    for n_idx, (tip, base_ang) in enumerate(twig_tips):
        for k in range(leaves_per_node):
            yaw = base_ang + (k / leaves_per_node) * math.tau + rng.uniform(-0.28, 0.28)
            pitch = rng.uniform(-0.18, 0.65)
            roll = rng.uniform(-0.55, 0.55)
            leaf_len = rng.uniform(0.11, 0.17) if lod == 0 else rng.uniform(0.16, 0.23)
            leaf_w = leaf_len * rng.uniform(0.56, 0.74)
            org = vadd(tip, (math.sin(yaw) * 0.02, rng.uniform(-0.03, 0.05), math.cos(yaw) * 0.02))
            u_c = hue_centers[(n_idx + k) % 3]
            add_organic_leaf(mc, org, yaw, pitch, roll, leaf_len, leaf_w, u_c, 0.08, 0.92, 0.08,
                             canopy_center, segs=leaf_segs, droop=0.16)

    skirt_n = 16 if lod == 0 else (9 if lod == 1 else 5)
    for k in range(skirt_n):
        yaw = (k / skirt_n) * math.tau + rng.uniform(-0.15, 0.15)
        org = (math.sin(yaw) * rng.uniform(0.12, 0.26), rng.uniform(0.06, 0.18), math.cos(yaw) * rng.uniform(0.12, 0.26))
        u_c = hue_centers[k % 3]
        add_organic_leaf(mc, org, yaw, rng.uniform(-0.08, 0.28), rng.uniform(-0.35, 0.35),
                         0.14 if lod == 0 else 0.20, 0.09 if lod == 0 else 0.13,
                         u_c, 0.08, 0.92, 0.08, canopy_center, segs=leaf_segs, droop=0.18)
    return mc


def build_wild_flower(lod=0):
    mc, rng = MeshCollector(), random.Random(303)
    blade_n = 14 if lod == 0 else (8 if lod == 1 else 5)
    for i in range(blade_n):
        ang = (i / blade_n) * math.tau + rng.uniform(-0.2, 0.2)
        rad = rng.uniform(0.02, 0.10)
        mc.add_blade((math.cos(ang) * rad, 0.0, math.sin(ang) * rad), ang, rng.uniform(0.06, 0.16),
                     rng.uniform(0.22, 0.42), rng.uniform(0.024, 0.040), rng.uniform(0.08, 0.16),
                     4 if lod == 0 else 2, 0.02, 0.28)
    rosette_n = 9 if lod == 0 else 4
    for i in range(rosette_n):
        ang = (i / rosette_n) * math.tau + 0.25
        add_organic_leaf(mc, (math.sin(ang) * 0.03, 0.015, math.cos(ang) * 0.03), ang, 0.25, 0.0,
                         0.20, 0.085, 0.15, 0.10, 0.94, 0.08, (0.0, 0.14, 0.0),
                         segs=4 if lod == 0 else 2, droop=0.20)

    stems = [
        (0.0, 0.0, 0.56, 0.11, 0.2, "white"),
        (0.07, 0.05, 0.46, 0.15, 1.3, "blue"),
        (-0.08, 0.04, 0.50, 0.13, 2.6, "gold"),
        (0.03, -0.08, 0.40, 0.14, 4.1, "blue"),
        (-0.05, -0.06, 0.44, 0.12, 5.2, "white"),
    ]
    if lod == 1:
        stems = stems[:3]
    elif lod >= 2:
        stems = stems[:2]

    petal_uvs = {
        "white": ((0.35, 0.62), (0.04, 0.44)),
        "blue": ((0.68, 0.96), (0.04, 0.44)),
        "gold": ((0.68, 0.96), (0.54, 0.96)),
    }

    for sx, sz, sh, lean, ang, color_key in stems:
        fwd = (math.sin(ang), 0.0, math.cos(ang))
        pts = [(sx + fwd[0] * lean * (t ** 1.35), sh * t, sz + fwd[2] * lean * (t ** 1.35))
               for t in (0.0, 0.35, 0.70, 1.0)]
        mc.add_tube(pts, 0.010, 0.005, 5 if lod == 0 else 4, (0.04, 0.26), (1.0, 0.0))
        head = pts[-1]
        tilt = vnorm((fwd[0] * 0.42, 1.0, fwd[2] * 0.42))
        u_ref = (1.0, 0.0, 0.0) if abs(tilt[1]) > 0.9 else (0.0, 1.0, 0.0)
        bx = vnorm(vcross(u_ref, tilt)); bz = vnorm(vcross(tilt, bx))

        calyx_n = 6 if lod == 0 else 4
        for cs in range(calyx_n):
            ca = (cs / calyx_n) * math.tau + 0.3
            add_rounded_petal(mc, vsub(head, vmul(tilt, 0.006)), bx, bz, tilt, ca, 0.006, 0.032, 0.018,
                              0.005, 0.010, (0.06, 0.24), (0.15, 0.85), segs=2)

        disc_r, disc_sides = 0.030, (10 if lod == 0 else 6)
        c_idx = mc.add_vert(vadd(head, vmul(tilt, 0.022)), tilt, (0.49, 0.76))
        mid_ring, out_ring = [], []
        for s in range(disc_sides):
            a = (s / disc_sides) * math.tau
            d = vadd(vmul(bx, math.cos(a)), vmul(bz, math.sin(a)))
            mid_ring.append(mc.add_vert(vadd(head, vadd(vmul(d, disc_r * 0.55), vmul(tilt, 0.018))),
                                        vnorm(vadd(tilt, vmul(d, 0.3))), (0.49 + 0.06 * math.cos(a), 0.76 + 0.09 * math.sin(a))))
            out_ring.append(mc.add_vert(vadd(head, vadd(vmul(d, disc_r), vmul(tilt, 0.005))),
                                        vnorm(vadd(tilt, vmul(d, 0.55))), (0.49 + 0.12 * math.cos(a), 0.76 + 0.18 * math.sin(a))))
        for s in range(disc_sides):
            ns = (s + 1) % disc_sides
            mc.add_tri(c_idx, mid_ring[s], mid_ring[ns])
            mc.add_tri(mid_ring[s], out_ring[s], out_ring[ns])
            mc.add_tri(mid_ring[s], out_ring[ns], mid_ring[ns])

        pu, pv = petal_uvs[color_key]
        p_segs = 4 if lod == 0 else 2
        outer_n = 10 if lod == 0 else (7 if lod == 1 else 6)
        for p in range(outer_n):
            pa = (p / outer_n) * math.tau + rng.uniform(-0.04, 0.04)
            add_rounded_petal(mc, head, bx, bz, tilt, pa, disc_r * 0.72, rng.uniform(0.072, 0.088),
                              0.036, 0.022, 0.016, pu, pv, segs=p_segs)
        if lod == 0:
            inner_n = 7
            for p in range(inner_n):
                pa = (p / inner_n) * math.tau + (math.pi / outer_n)
                add_rounded_petal(mc, vadd(head, vmul(tilt, 0.006)), bx, bz, tilt, pa, disc_r * 0.65,
                                  rng.uniform(0.056, 0.068), 0.030, 0.028, 0.008, pu, pv, segs=3)
    return mc


def build_fern_cluster(lod=0):
    mc, rng = MeshCollector(), random.Random(404)
    fronds = 11 if lod == 0 else (7 if lod == 1 else 5)
    for f in range(fronds):
        ang = (f / fronds) * math.tau + rng.uniform(-0.14, 0.14)
        fwd = (math.sin(ang), 0.0, math.cos(ang))
        length, arch_h = rng.uniform(0.62, 0.86), rng.uniform(0.36, 0.52)
        pairs = 12 if lod == 0 else (7 if lod == 1 else 4)
        pts = [(fwd[0] * (t * length), arch_h * math.sin(t * math.pi * 0.82), fwd[2] * (t * length))
               for t in (0.0, 0.2, 0.4, 0.6, 0.8, 1.0)]
        mc.add_tube(pts, 0.010, 0.0025, 4, (0.58, 0.66), (0.90, 0.15))
        pinna_segs = 3 if lod == 0 else 2
        for k in range(1, pairs + 1):
            t = k / (pairs + 0.6)
            origin = (fwd[0] * (t * length), arch_h * math.sin(t * math.pi * 0.82), fwd[2] * (t * length))
            pinna_len = 0.22 * math.sin(math.pi * (t ** 0.72))
            pinna_w = 0.048 * (1.0 - 0.28 * t)
            for side in (-1, 1):
                p_yaw = ang + side * 1.18
                add_organic_leaf(mc, origin, p_yaw, 0.18 * (1.0 - t), side * 0.18,
                                 pinna_len, pinna_w, 0.625 if (k % 2 == 0) else 0.375,
                                 0.08, 0.90, 0.10, (0.0, 0.25, 0.0),
                                 segs=pinna_segs, droop=0.14)
        add_organic_leaf(mc, pts[-1], ang, -0.25, 0.0, 0.09, 0.032, 0.375, 0.08, 0.90, 0.10,
                         (0.0, 0.25, 0.0), segs=2, droop=0.18)

    if lod == 0:
        for c in range(3):
            cang = c * (math.tau / 3.0) + 0.4
            cfwd = (math.sin(cang), 0.0, math.cos(cang))
            cpts = []
            for st in range(7):
                u = st / 6.0
                if u < 0.65:
                    cpts.append((cfwd[0] * 0.05 * u, 0.32 * u, cfwd[2] * 0.05 * u))
                else:
                    cu = (u - 0.65) / 0.35 * math.pi * 1.35
                    r_coil = 0.025 * (1.0 - 0.45 * (u - 0.65) / 0.35)
                    cpts.append((cfwd[0] * (0.032 + r_coil * math.sin(cu)),
                                 0.21 + r_coil * (1.0 - math.cos(cu)),
                                 cfwd[2] * (0.032 + r_coil * math.sin(cu))))
            mc.add_tube(cpts, 0.009, 0.004, 4, (0.34, 0.42), (0.90, 0.15))
    return mc


def build_scatter_pebble(lod=0):
    mc = MeshCollector()
    stones = [
        ((0.0, 0.0, 0.0), (0.28, 0.18, 0.23), 101, 0.0),
        ((0.26, 0.0, 0.12), (0.14, 0.09, 0.12), 202, 0.8),
        ((-0.24, 0.0, 0.10), (0.16, 0.10, 0.14), 303, 1.9),
        ((0.06, 0.0, -0.25), (0.13, 0.08, 0.11), 404, 3.1),
        ((-0.14, 0.0, -0.22), (0.09, 0.06, 0.08), 505, 4.4),
    ]
    if lod >= 3:
        stones = stones[:3]
    if lod >= 5:
        stones = stones[:1]
    seg_table = [(18, 12), (14, 9), (10, 7), (8, 6), (7, 5), (6, 4)]
    segs, rings = seg_table[min(lod, len(seg_table) - 1)]

    def rock_disp(nx, ny, nz, seed, ang):
        ca, sa = math.cos(ang), math.sin(ang)
        rx, rz = nx * ca - nz * sa, nx * sa + nz * ca
        n1 = math.sin(rx * 2.8 + seed) * math.cos(ny * 2.4 + seed * 0.7) * math.sin(rz * 2.9 - seed * 0.4)
        n2 = math.sin((rx + rz) * 5.2 + seed * 1.3) * math.cos((ny - rx) * 4.7 + seed)
        facet = abs(math.sin(rx * 2.1 + rz * 1.7 + seed)) * 0.06
        return 1.0 + 0.15 * n1 + 0.07 * n2 - facet

    for (cx, cy, cz), (rx, ry, rz), seed, ang in stones:
        base_idx = len(mc.verts)
        grid = []
        for r in range(rings + 1):
            v = r / rings
            phi = v * math.pi
            row = []
            for s in range(segs + 1):
                u = s / segs
                theta = u * math.tau
                nx = math.sin(phi) * math.cos(theta)
                ny = math.cos(phi)
                nz = math.sin(phi) * math.sin(theta)
                d = rock_disp(nx, ny, nz, seed, ang)
                px = cx + nx * rx * d
                py = cy + max(-0.01, (ny * 0.85 + 0.65) * ry * d)
                pz = cz + nz * rz * d
                row.append(mc.add_vert((px, py, pz), (nx / max(0.2, rx), ny / max(0.2, ry), nz / max(0.2, rz)), (u, v)))
            grid.append(row)
        for r in range(rings):
            for s in range(segs):
                a, b, c, d = grid[r][s] - base_idx, grid[r][s + 1] - base_idx, grid[r + 1][s] - base_idx, grid[r + 1][s + 1] - base_idx
                mc.add_tri(base_idx + a, base_idx + b, base_idx + c)
                mc.add_tri(base_idx + b, base_idx + d, base_idx + c)
    return mc


def write_materials():
    MAT_DIR.mkdir(parents=True, exist_ok=True)
    wf = "\n".join([
        "# WorldEngine built-in foliage material.",
        "FormatVersion: 3",
        "AssetId: 0x0F011A6E00000004",
        "Name: \"Wild Flower\"",
        "BaseColor: [1, 1, 1, 1]",
        "Metallic: 0.0",
        "Roughness: 0.82",
        "Emissive: [0, 0, 0]",
        "AlbedoTexture: \"engine/textures/foliage/wild_flower.png\"",
        "NormalTexture: \"\"",
        "BlendMode: Opaque",
        "DoubleSided: true",
        "",
    ])
    (MAT_DIR / "wild_flower.wmat").write_text(wf, encoding="utf-8")
    fern = "\n".join([
        "# WorldEngine built-in foliage material.",
        "FormatVersion: 3",
        "AssetId: 0x0F011A6E00000005",
        "Name: \"Fern Fronds\"",
        "BaseColor: [1, 1, 1, 1]",
        "Metallic: 0.0",
        "Roughness: 0.78",
        "Emissive: [0, 0, 0]",
        "AlbedoTexture: \"engine/textures/foliage/bush_leaves.png\"",
        "NormalTexture: \"\"",
        "BlendMode: Opaque",
        "DoubleSided: true",
        "",
    ])
    (MAT_DIR / "fern_fronds.wmat").write_text(fern, encoding="utf-8")


def export_asset(stem, builder_fn, mat_slot, lod_levels, asset_id_base):
    FIXTURE_MOD_DIR.mkdir(parents=True, exist_ok=True)
    gltf_path = FIXTURE_MOD_DIR / f"{stem}.gltf"
    mc0 = builder_fn(0)
    write_gltf(gltf_path, mc0.verts, mc0.indices, stem)
    src_bytes = gltf_path.read_bytes()
    src_rel = f"engine/models/foliage/{stem}.gltf"
    write_wmodel_v6(MOD_DIR / f"{stem}.wmodel", mc0.verts, mc0.indices, mat_slot, stem, src_rel, src_bytes, asset_id_base)
    print(f"Wrote {stem}.wmodel: verts={len(mc0.verts)} tris={len(mc0.indices)//3}")
    for lod in lod_levels:
        mcl = builder_fn(lod)
        write_wmodel_v6(MOD_DIR / f"{stem}_LOD{lod}.wmodel", mcl.verts, mcl.indices, mat_slot, f"{stem}_LOD{lod}", src_rel, src_bytes, asset_id_base + lod)
        print(f"  Wrote {stem}_LOD{lod}.wmodel: verts={len(mcl.verts)} tris={len(mcl.indices)//3}")


def main():
    TEX_DIR.mkdir(parents=True, exist_ok=True)
    MOD_DIR.mkdir(parents=True, exist_ok=True)
    gen_grass_texture()
    gen_bush_texture()
    gen_wild_flower_texture()
    write_materials()
    export_asset("grass_cluster", build_grass_cluster, "engine/materials/foliage/grass_tuft.wmat", [1, 2], 0x0F01000100000100)
    export_asset("bush_cluster", build_bush_cluster, "engine/materials/foliage/bush_leaves.wmat", [1, 2], 0x0F01000100000200)
    export_asset("wild_flower", build_wild_flower, "engine/materials/foliage/wild_flower.wmat", [1, 2], 0x0F01000100000300)
    export_asset("fern_cluster", build_fern_cluster, "engine/materials/foliage/fern_fronds.wmat", [1, 2], 0x0F01000100000400)
    export_asset("scatter_pebble", build_scatter_pebble, "engine/materials/foliage/scatter_pebble.wmat", [1, 2, 3, 4, 5], 0x0F01000100000500)


if __name__ == "__main__":
    main()
