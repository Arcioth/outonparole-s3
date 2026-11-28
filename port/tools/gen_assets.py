#!/usr/bin/env python3
"""
Procedural asset pack generator for shaydex-codes/outonparole.
Generates build/assets.c in the exact binary format unpacked by src/pack.c
using the repository's own tools/meshenc.py and raw LZMA1 stream.
"""
import lzma
import math
import os
import struct
import sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import meshenc

BUILD = os.path.join(HERE, "..", "build")
os.makedirs(BUILD, exist_ok=True)

CM_PLAIN, CM_TAIL, CM_HEAD, CM_GLASS, CM_SIREN, CM_PAINT = 0, 32, 64, 128, 192, 255
R_SKIN, R_SHIRT, R_PANTS, R_SHOES, R_HAIR, R_EYES = 0, 1, 2, 3, 4, 5
CLIP_Q, HIPS_Q = 256, 1000
LC = 3


class MeshAcc:
    """Accumulates triangulated boxes, prisms, and cylinders with per-face color/material or skinning."""

    def __init__(self, skinned=False):
        self.skinned = skinned
        self.pts = []
        self.tris = []
        self.f_rgba = []   # (N_tri, 4) uint8 when unskinned
        self.v_reg = []    # per-vertex when skinned
        self.v_ao = []
        self.v_bone = []

    def add_quad(self, p0, p1, p2, p3, rgba=(200, 200, 200, 0), reg=0, bone=0, ao=0.9):
        base = len(self.pts)
        for p in (p0, p1, p2, p3):
            self.pts.append(p)
            if self.skinned:
                self.v_reg.append(reg)
                self.v_ao.append(ao)
                self.v_bone.append(bone)
        self.tris.append((base, base + 1, base + 2))
        self.tris.append((base, base + 2, base + 3))
        if not self.skinned:
            self.f_rgba.append(rgba)
            self.f_rgba.append(rgba)

    def add_box(self, cx, cy, cz, sx, sy, sz, rgba=(200, 200, 200, 0), reg=0, bone=0, ao=0.9,
                top_scale_x=1.0, top_scale_z=1.0, top_shift_z=0.0):
        hx, hy, hz = sx * 0.5, sy * 0.5, sz * 0.5
        tx, tz = hx * top_scale_x, hz * top_scale_z
        y0, y1 = cy - hy, cy + hy
        # 8 corners: bottom 0..3, top 4..7
        b0 = (cx - hx, y0, cz - hz)
        b1 = (cx + hx, y0, cz - hz)
        b2 = (cx + hx, y0, cz + hz)
        b3 = (cx - hx, y0, cz + hz)
        t0 = (cx - tx, y1, cz - tz + top_shift_z)
        t1 = (cx + tx, y1, cz - tz + top_shift_z)
        t2 = (cx + tx, y1, cz + tz + top_shift_z)
        t3 = (cx - tx, y1, cz + tz + top_shift_z)
        # Outward CCW winding
        self.add_quad(t3, t2, t1, t0, rgba, reg, bone, ao)          # +Y top
        self.add_quad(b0, b1, b2, b3, rgba, reg, bone, ao * 0.72)   # -Y bottom
        self.add_quad(b3, b2, t2, t3, rgba, reg, bone, ao * 0.95)   # +Z front
        self.add_quad(b1, b0, t0, t1, rgba, reg, bone, ao * 0.88)   # -Z back
        self.add_quad(b2, b1, t1, t2, rgba, reg, bone, ao * 0.90)   # +X left
        self.add_quad(b0, b3, t3, t0, rgba, reg, bone, ao * 0.90)   # -X right

    def add_cylinder_x(self, cx, cy, cz, radius, width, segs=16, rgba_side=(20, 20, 22, 0), rgba_cap=(145, 148, 154, 0)):
        x0, x1 = cx - width * 0.5, cx + width * 0.5
        ring0, ring1 = [], []
        for i in range(segs):
            a = 2.0 * math.pi * i / segs
            y = cy + math.cos(a) * radius
            z = cz + math.sin(a) * radius
            ring0.append((x0, y, z))
            ring1.append((x1, y, z))
        # Side tread
        for i in range(segs):
            j = (i + 1) % segs
            self.add_quad(ring0[i], ring0[j], ring1[j], ring1[i], rgba_side)
        # Sidewall + Alloy hub caps (2 rings)
        hub_r = radius * 0.62
        h0, h1 = [], []
        for i in range(segs):
            a = 2.0 * math.pi * i / segs
            y = cy + math.cos(a) * hub_r
            z = cz + math.sin(a) * hub_r
            h0.append((x0 - 0.01, y, z))
            h1.append((x1 + 0.01, y, z))
        c0 = (x0 - 0.02, cy, cz)
        c1 = (x1 + 0.02, cy, cz)
        for i in range(segs):
            j = (i + 1) % segs
            self.add_quad(ring0[j], ring0[i], h0[i], h0[j], rgba_side)
            self.add_quad(ring1[i], ring1[j], h1[j], h1[i], rgba_side)
            b = len(self.pts)
            self.pts.extend([c0, h0[j], h0[i]])
            self.tris.append((b, b + 1, b + 2))
            self.f_rgba.append(rgba_cap)
            b2 = len(self.pts)
            self.pts.extend([c1, h1[i], h1[j]])
            self.tris.append((b2, b2 + 1, b2 + 2))
            self.f_rgba.append(rgba_cap)

    def encode(self):
        p = np.array(self.pts, dtype=np.float64)
        t = np.array(self.tris, dtype=np.int64)
        if not self.skinned:
            fc = np.array(self.f_rgba, dtype=np.uint8)
            _, keys = np.unique(fc, axis=0, return_inverse=True)
            nv, nt, nn, _ = meshenc.split(p, t, keys.ravel(), crease=42.0)
            rgba = np.zeros((len(nv), 4), dtype=np.uint8)
            rgba[nt.ravel()] = np.repeat(fc, 3, axis=0)
            return meshenc.mesh(nv, nt, nn, rgba=rgba)
        else:
            nrm = meshenc.smooth(p, t)
            n = len(p)
            reg = np.array(self.v_reg, dtype=np.uint8)
            ao = np.array(self.v_ao, dtype=np.float64)
            ids = np.zeros((n, 4), dtype=np.uint8)
            w = np.zeros((n, 4), dtype=np.float64)
            ids[:, 0] = np.array(self.v_bone, dtype=np.uint8)
            w[:, 0] = 1.0
            return meshenc.mesh(p, t, nrm, skin=(reg, ao, ids, w))


def make_car(kind, w, h, l, cab_l, cab_z, wheel_r, mass, is_pickup=False, is_cop=False, is_taxi=False):
    # Wheel mesh (centered at origin)
    wm = MeshAcc(False)
    wm.add_cylinder_x(0, 0, 0, wheel_r, 0.26, segs=14)
    w_blob = wm.encode()

    bm = MeshAcc(False)
    paint = (255, 255, 255, CM_PAINT)
    trim = (36, 38, 42, CM_PLAIN)
    chrome = (195, 200, 208, CM_PLAIN)
    glass = (22, 34, 48, CM_GLASS)
    head = (255, 248, 210, CM_HEAD)
    tail = (240, 32, 32, CM_TAIL)

    # Lower sill / undercarriage + bumpers
    base_y = wheel_r * 0.72
    body_h = h * 0.44
    bm.add_box(0, base_y + body_h * 0.5, 0, w, body_h, l * 0.94, paint, top_scale_x=0.96, top_scale_z=0.97)
    bm.add_box(0, base_y + 0.14, l * 0.48, w * 0.98, 0.28, 0.22, trim)
    bm.add_box(0, base_y + 0.14, -l * 0.48, w * 0.98, 0.28, 0.22, trim)
    # Front grille
    bm.add_box(0, base_y + body_h * 0.48, l * 0.475, w * 0.46, body_h * 0.42, 0.08, trim)
    # Headlights (+Z front) & Taillights (-Z rear)
    for sx in (-1, 1):
        bm.add_box(sx * w * 0.34, base_y + body_h * 0.56, l * 0.475, w * 0.22, body_h * 0.28, 0.09, head)
        bm.add_box(sx * w * 0.34, base_y + body_h * 0.56, -l * 0.475, w * 0.24, body_h * 0.26, 0.09, tail)

    # Cabin & Glass greenhouse
    cab_h = h - (base_y + body_h)
    cab_y = base_y + body_h + cab_h * 0.5
    cab_col = (242, 244, 248, CM_PLAIN) if is_cop else paint
    bm.add_box(0, cab_y, cab_z, w * 0.84, cab_h, cab_l, cab_col, top_scale_x=0.84, top_scale_z=0.74)
    # Glass bands slightly proud of cabin sides/front/back
    bm.add_box(0, cab_y - 0.02, cab_z, w * 0.86, cab_h * 0.68, cab_l * 0.72, glass, top_scale_x=0.86, top_scale_z=0.82)
    bm.add_box(0, cab_y - 0.02, cab_z, w * 0.72, cab_h * 0.68, cab_l * 0.94, glass, top_scale_x=0.86, top_scale_z=0.78)

    if is_pickup:
        # Open cargo bed rails behind cab
        bm.add_box(0, base_y + body_h * 0.65, -l * 0.24, w * 0.86, body_h * 0.5, l * 0.40, trim)

    if is_cop:
        # White doors + push bar + red/blue lightbar
        bm.add_box(0, base_y + body_h * 0.52, cab_z, w * 1.01, body_h * 0.78, cab_l * 0.85, (242, 244, 248, CM_PLAIN))
        bm.add_box(0, base_y + 0.32, l * 0.51, w * 0.44, 0.42, 0.14, trim)
        bm.add_box(0, h + 0.08, cab_z + 0.05, w * 0.56, 0.10, 0.22, trim)
        bm.add_box(-0.28, h + 0.15, cab_z + 0.05, 0.42, 0.14, 0.20, (255, 24, 24, CM_SIREN))
        bm.add_box(0.28, h + 0.15, cab_z + 0.05, 0.42, 0.14, 0.20, (32, 92, 255, CM_SIREN))
    elif is_taxi:
        bm.add_box(0, h + 0.05, cab_z, 0.56, 0.08, 0.22, trim)
        bm.add_box(0, h + 0.16, cab_z, 0.52, 0.18, 0.20, (255, 232, 110, CM_HEAD))
        # Black/white checker side stripe
        bm.add_box(0, base_y + body_h * 0.56, 0, w * 1.01, 0.14, l * 0.72, chrome)

    b_blob = bm.encode()
    wx = w * 0.46
    wf = l * 0.31
    wr = -l * 0.31
    wp = [wx, wheel_r, wf, -wx, wheel_r, wf, wx, wheel_r, wr, -wx, wheel_r, wr]
    seat = [0.38, base_y + body_h * 0.65, cab_z + 0.12]
    head_bytes = struct.pack("<12f", *wp) + struct.pack("<f3f3ff", wheel_r, w, h, l, *seat, mass)
    return head_bytes + w_blob + b_blob


def cars_section():
    specs = [
        ("sedan",   1.88, 1.46, 4.55, 2.25, -0.15, 0.34, 1500, False, False, False),
        ("compact", 1.72, 1.40, 3.70, 1.95, -0.18, 0.31, 1200, False, False, False),
        ("hatch",   1.78, 1.44, 3.95, 2.25, -0.32, 0.32, 1250, False, False, False),
        ("minivan", 1.96, 1.78, 4.75, 3.10, -0.22, 0.35, 1900, False, False, False),
        ("pickup",  2.02, 1.74, 5.00, 1.85,  0.42, 0.39, 2000, True,  False, False),
        ("suv",     2.02, 1.82, 4.70, 2.95, -0.25, 0.40, 2000, False, False, False),
        ("wagon",   1.88, 1.50, 4.65, 2.85, -0.34, 0.34, 1600, False, False, False),
        ("offroad", 2.04, 1.90, 4.45, 2.45, -0.18, 0.43, 2100, False, False, False),
        ("cop",     1.92, 1.48, 4.65, 2.30, -0.15, 0.35, 1700, False, True,  False),
        ("taxi",    1.88, 1.50, 4.60, 2.45, -0.20, 0.34, 1600, False, False, True),
    ]
    return b"".join(make_car(*s) for s in specs)


def q_axis(ax, ay, az, rad):
    s = math.sin(rad * 0.5)
    c = math.cos(rad * 0.5)
    if c < 0:
        s, c = -s, -c
    return (ax * s, ay * s, az * s, c)


def q_mul(a, b):
    x1, y1, z1, w1 = a
    x2, y2, z2, w2 = b
    x = w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2
    y = w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2
    z = w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2
    w = w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2
    if w < 0:
        return (-x, -y, -z, -w)
    return (x, y, z, w)


def chars_and_clips_sections():
    # 17-bone humanoid rig (bind pose y=0 feet, facing +Z, ~1.78m tall)
    # 0:Hips 1:Spine 2:Spine2 3:Neck 4:Head
    # 5:UpArmL 6:LoArmL 7:HandL 8:UpArmR 9:LoArmR 10:HandR
    # 11:ThighL 12:ShinL 13:FootL 14:ThighR 15:ShinR 16:FootR
    parent = [-1, 0, 1, 2, 3, 2, 5, 6, 2, 8, 9, 0, 11, 12, 0, 14, 15]
    bind_pos = np.array([
        [0.00, 0.94, 0.00],  # 0 Hips
        [0.00, 0.16, 0.00],  # 1 Spine
        [0.00, 0.24, 0.00],  # 2 Spine2
        [0.00, 0.18, 0.00],  # 3 Neck
        [0.00, 0.12, 0.00],  # 4 Head
        [0.24, 0.14, 0.00],  # 5 UpArmL (+X is character's left)
        [0.00, -0.28, 0.00], # 6 LoArmL
        [0.00, -0.24, 0.00], # 7 HandL
        [-0.24, 0.14, 0.00], # 8 UpArmR
        [0.00, -0.28, 0.00], # 9 LoArmR
        [0.00, -0.24, 0.00], # 10 HandR
        [0.11, -0.04, 0.00], # 11 ThighL
        [0.00, -0.44, 0.00], # 12 ShinL
        [0.00, -0.42, 0.04], # 13 FootL
        [-0.11, -0.04, 0.00],# 14 ThighR
        [0.00, -0.44, 0.00], # 15 ShinR
        [0.00, -0.42, 0.04], # 16 FootR
    ], dtype=np.float32)
    nb = len(parent)
    bind_rot = np.zeros((nb, 4), dtype=np.float32)
    bind_rot[:, 3] = 1.0

    # Compute world bind positions for building skinned body geometry
    wpos = np.zeros((nb, 3), dtype=np.float64)
    for i in range(nb):
        wpos[i] = bind_pos[i] if parent[i] < 0 else wpos[parent[i]] + bind_pos[i]

    def build_body(slim=False):
        sc = 0.88 if slim else 1.0
        m = MeshAcc(skinned=True)
        # Pelvis / Hips (pants)
        m.add_box(0, 0.94, 0, 0.34 * sc, 0.18, 0.22 * sc, reg=R_PANTS, bone=0, ao=0.88)
        # Lower & Upper Torso (shirt)
        m.add_box(0, 1.12, 0, 0.36 * sc, 0.22, 0.23 * sc, reg=R_SHIRT, bone=1, ao=0.95)
        m.add_box(0, 1.35, 0, 0.42 * sc, 0.28, 0.24 * sc, reg=R_SHIRT, bone=2, ao=1.0)
        # Neck & Head (skin + eyes)
        m.add_box(0, 1.53, 0, 0.12, 0.10, 0.12, reg=R_SKIN, bone=3, ao=0.85)
        m.add_box(0, 1.67, 0.01, 0.22, 0.25, 0.23, reg=R_SKIN, bone=4, ao=1.0)
        m.add_box(0.055, 1.69, 0.125, 0.036, 0.028, 0.02, reg=R_EYES, bone=4, ao=1.0)
        m.add_box(-0.055, 1.69, 0.125, 0.036, 0.028, 0.02, reg=R_EYES, bone=4, ao=1.0)
        # Left & Right Arms
        for side, ub, lb, hb in ((1, 5, 6, 7), (-1, 8, 9, 10)):
            ax = side * 0.24 * sc
            m.add_box(ax, 1.34, 0, 0.12 * sc, 0.28, 0.12 * sc, reg=R_SHIRT, bone=ub, ao=0.95)
            m.add_box(ax, 1.08, 0, 0.10 * sc, 0.25, 0.10 * sc, reg=R_SKIN, bone=lb, ao=0.92)
            m.add_box(ax, 0.92, 0.01, 0.09, 0.11, 0.11, reg=R_SKIN, bone=hb, ao=0.92)
        # Left & Right Legs + Shoes
        for side, tb, sb, fb in ((1, 11, 12, 13), (-1, 14, 15, 16)):
            lx = side * 0.11 * sc
            m.add_box(lx, 0.68, 0, 0.15 * sc, 0.44, 0.16 * sc, reg=R_PANTS, bone=tb, ao=0.92)
            m.add_box(lx, 0.26, 0, 0.13 * sc, 0.42, 0.14 * sc, reg=R_PANTS, bone=sb, ao=0.88)
            m.add_box(lx, 0.05, 0.05, 0.13, 0.10, 0.24, reg=R_SHOES, bone=fb, ao=0.80)
        return m.encode()

    def build_hair(style):
        m = MeshAcc(skinned=True)
        # Skinned to head bone 4
        if style == 0:   # Buzz
            m.add_box(0, 1.77, -0.01, 0.23, 0.08, 0.24, reg=R_HAIR, bone=4)
        elif style == 1: # Parted
            m.add_box(0, 1.78, -0.01, 0.25, 0.11, 0.25, reg=R_HAIR, bone=4)
            m.add_box(0, 1.70, -0.11, 0.24, 0.15, 0.06, reg=R_HAIR, bone=4)
        elif style == 2: # Long
            m.add_box(0, 1.78, -0.02, 0.26, 0.11, 0.26, reg=R_HAIR, bone=4)
            m.add_box(0, 1.56, -0.12, 0.26, 0.36, 0.08, reg=R_HAIR, bone=4)
        elif style == 3: # Buns
            m.add_box(0, 1.78, -0.01, 0.24, 0.09, 0.24, reg=R_HAIR, bone=4)
            m.add_box(0.14, 1.82, -0.04, 0.10, 0.10, 0.10, reg=R_HAIR, bone=4)
            m.add_box(-0.14, 1.82, -0.04, 0.10, 0.10, 0.10, reg=R_HAIR, bone=4)
        elif style == 4: # Beard + short hair
            m.add_box(0, 1.77, -0.01, 0.23, 0.08, 0.24, reg=R_HAIR, bone=4)
            m.add_box(0, 1.58, 0.08, 0.19, 0.11, 0.11, reg=R_HAIR, bone=4)
        else:            # Cap (used for cops / civilians!)
            m.add_box(0, 1.79, 0.00, 0.25, 0.10, 0.26, reg=R_HAIR, bone=4)
            m.add_box(0, 1.75, 0.16, 0.22, 0.03, 0.14, reg=R_HAIR, bone=4)
        return m.encode()

    # Pack skeleton header + 2 bodies + 6 hairs
    chars = struct.pack("<B", nb) + np.array(parent, dtype=np.int8).tobytes()
    chars += bind_pos.tobytes() + bind_rot.tobytes()
    # head=4, hand_r=10, hand_l=7, hips=0, spine=2
    chars += bytes([4, 10, 7, 0, 2])
    chars += build_body(slim=False)
    chars += build_body(slim=True)
    for st in range(6):
        chars += build_hair(st)

    # Procedural skeletal animations for all 22 clips (A_IDLE .. A_CROUCH_WALK)
    def encode_clip(nf, loop, fn):
        rot = np.zeros((nf, nb, 4), dtype=np.float64)
        rot[:, :, 3] = 1.0
        hips = np.zeros((nf, 3), dtype=np.float64)
        for f in range(nf):
            t = f / max(1, nf)
            rot[f], hips[f] = fn(t, nb, bind_pos[0])
        q = (np.round(rot[:, :, :3] * CLIP_Q).astype(np.int64) * (4096 // CLIP_Q)).transpose(1, 2, 0).reshape(nb * 3, nf)
        h = (np.round(hips * HIPS_Q).astype(np.int64) * (1000 // HIPS_Q)).T
        return struct.pack("<HB", nf, int(loop)) + meshenc.planes(meshenc.delta16(q)) + meshenc.planes(meshenc.delta16(h))

    def pose_base(base_hip):
        r = np.zeros((nb, 4), dtype=np.float64)
        r[:, 3] = 1.0
        return r, np.array(base_hip, dtype=np.float64)

    def make_stride(amp, arm_amp, bob, lean=0.0, crouch=0.0):
        def fn(t, _, bh):
            r, h = pose_base(bh)
            s = math.sin(t * 2.0 * math.pi)
            c = math.cos(t * 2.0 * math.pi)
            h[1] += abs(s) * bob - crouch
            r[1] = q_axis(1, 0, 0, lean)
            r[11] = q_axis(1, 0, 0, -s * amp - crouch * 1.4)
            r[14] = q_axis(1, 0, 0,  s * amp - crouch * 1.4)
            r[12] = q_axis(1, 0, 0, max(0.0, c * amp * 1.1) + crouch * 2.4)
            r[15] = q_axis(1, 0, 0, max(0.0, -c * amp * 1.1) + crouch * 2.4)
            r[5]  = q_axis(1, 0, 0,  s * arm_amp)
            r[8]  = q_axis(1, 0, 0, -s * arm_amp)
            r[6]  = q_axis(1, 0, 0, -0.25)
            r[9]  = q_axis(1, 0, 0, -0.25)
            return r, h
        return fn

    def clip_idle(t, _, bh):
        r, h = pose_base(bh)
        r[2] = q_axis(1, 0, 0, math.sin(t * 2 * math.pi) * 0.03)
        return r, h

    def clip_drive(t, _, bh):
        r, h = pose_base(bh)
        h[1] -= 0.34
        r[11] = q_axis(1, 0, 0, -1.45); r[14] = q_axis(1, 0, 0, -1.45)
        r[12] = q_axis(1, 0, 0, 1.35);  r[15] = q_axis(1, 0, 0, 1.35)
        r[5]  = q_axis(1, 0, 0, -1.05); r[8]  = q_axis(1, 0, 0, -1.05)
        return r, h

    def clip_death(t, _, bh):
        r, h = pose_base(bh)
        p = min(1.0, t * 1.4)
        h[1] = bh[1] * (1.0 - 0.85 * p)
        r[0] = q_axis(1, 0, 0, -1.52 * p)
        return r, h

    def clip_aim(recoil=0.0):
        def fn(t, _, bh):
            r, h = pose_base(bh)
            k = math.sin(min(1.0, t * 3.0) * math.pi) * recoil
            r[8] = q_axis(1, 0, 0, -1.48 - k)
            r[5] = q_mul(q_axis(1, 0, 0, -1.25 - k), q_axis(0, 1, 0, -0.45))
            return r, h
        return fn

    def clip_punch(side):
        def fn(t, _, bh):
            r, h = pose_base(bh)
            p = math.sin(t * math.pi)
            arm = 8 if side == 0 else 5
            r[arm] = q_axis(1, 0, 0, -1.55 * p)
            r[2] = q_axis(0, 1, 0, (0.45 if side == 0 else -0.45) * p)
            return r, h
        return fn

    def clip_cower(t, _, bh):
        r, h = pose_base(bh)
        h[1] -= 0.25
        r[1] = q_axis(1, 0, 0, 0.35)
        r[5] = q_axis(1, 0, 0, -2.1); r[8] = q_axis(1, 0, 0, -2.1)
        r[11] = q_axis(1, 0, 0, -0.6); r[14] = q_axis(1, 0, 0, -0.6)
        r[12] = q_axis(1, 0, 0, 1.1); r[15] = q_axis(1, 0, 0, 1.1)
        return r, h

    clip_specs = [
        (24, True,  clip_idle),                                   # 0 A_IDLE
        (28, True,  make_stride(0.42, 0.35, 0.03, 0.04)),         # 1 A_WALK
        (22, True,  make_stride(0.68, 0.65, 0.05, 0.12)),         # 2 A_JOG
        (16, True,  make_stride(0.95, 0.95, 0.08, 0.22)),         # 3 A_SPRINT
        (10, False, make_stride(0.35, 0.40, 0.08, 0.10)),         # 4 A_JUMP_START
        (12, True,  make_stride(0.25, 0.30, 0.02, 0.05)),         # 5 A_JUMP_LOOP
        (10, False, make_stride(0.20, 0.20, 0.02, 0.12, 0.12)),   # 6 A_JUMP_LAND
        (24, False, clip_death),                                  # 7 A_DEATH
        (8,  True,  clip_drive),                                  # 8 A_DRIVE
        (12, False, clip_idle),                                   # 9 A_HIT_CHEST
        (12, False, clip_idle),                                   # 10 A_HIT_HEAD
        (16, True,  clip_aim(0.0)),                               # 11 A_PISTOL_IDLE
        (16, True,  clip_aim(0.0)),                               # 12 A_PISTOL_AIM
        (10, False, clip_aim(0.22)),                              # 13 A_PISTOL_SHOOT
        (24, False, clip_aim(0.10)),                              # 14 A_PISTOL_RELOAD
        (12, False, clip_punch(0)),                               # 15 A_PUNCH_JAB
        (14, False, clip_punch(1)),                               # 16 A_PUNCH_CROSS
        (20, True,  clip_cower),                                  # 17 A_COWER
        (16, False, make_stride(0.55, 0.55, 0.04, 0.5, 0.25)),    # 18 A_ROLL
        (16, False, clip_aim(0.05)),                              # 19 A_INTERACT
        (24, True,  clip_idle),                                   # 20 A_TALK
        (26, True,  make_stride(0.36, 0.25, 0.02, 0.22, 0.26)),   # 21 A_CROUCH_WALK
    ]
    clips = b"".join(encode_clip(nf, lp, fn) for nf, lp, fn in clip_specs)
    return chars, clips


def guns_section():
    metal = (48, 52, 58, 0)
    dark = (26, 28, 32, 0)
    wood = (128, 76, 40, 0)

    # Pistol
    p = MeshAcc(False)
    p.add_box(0, 0.06, 0.10, 0.04, 0.05, 0.24, metal)
    p.add_box(0, -0.02, 0.01, 0.036, 0.13, 0.055, dark)

    # SMG
    s = MeshAcc(False)
    s.add_box(0, 0.07, 0.16, 0.055, 0.08, 0.42, dark)
    s.add_box(0, 0.07, 0.44, 0.025, 0.025, 0.18, metal)
    s.add_box(0, -0.03, 0.02, 0.04, 0.14, 0.06, dark)
    s.add_box(0, -0.05, 0.22, 0.032, 0.18, 0.045, metal)

    # Shotgun
    g = MeshAcc(False)
    g.add_box(0, 0.06, 0.28, 0.05, 0.07, 0.56, metal)
    g.add_box(0, 0.03, 0.34, 0.056, 0.045, 0.20, wood)
    g.add_box(0, 0.01, -0.10, 0.046, 0.11, 0.26, wood)

    return p.encode() + s.encode() + g.encode()


def heli_section():
    dark = (26, 28, 32, 0)
    blue = (24, 52, 148, 0)
    white = (238, 240, 244, 0)
    glass = (16, 26, 38, 0)

    body = MeshAcc(False)
    body.add_box(0, -1.25, 0.4, 2.2, 1.75, 4.8, dark, top_scale_x=0.82, top_scale_z=0.78)
    body.add_box(0, -1.40, 0.4, 2.26, 0.36, 4.4, white)
    body.add_box(0, -1.15, 2.2, 1.9, 1.15, 1.5, glass, top_scale_z=0.65)
    body.add_box(0, -0.85, -3.6, 0.52, 0.55, 4.4, dark)
    body.add_box(0, -0.85, -3.6, 0.56, 0.30, 1.8, blue)
    body.add_box(0, -0.35, -5.6, 0.18, 1.55, 0.9, blue)
    body.add_box(0, -0.25, 0.0, 0.34, 0.55, 0.34, dark)  # rotor mast
    # Landing skids
    for sx in (-1.05, 1.05):
        body.add_box(sx, -2.55, 0.4, 0.14, 0.14, 4.4, dark)
        body.add_box(sx, -2.18, 1.4, 0.12, 0.72, 0.12, dark)
        body.add_box(sx, -2.18, -0.8, 0.12, 0.72, 0.12, dark)

    rotor = MeshAcc(False)
    rotor.add_box(0, 0.0, 0.0, 0.45, 0.22, 0.45, dark)
    for deg in (0, 120, 240):
        rad = math.radians(deg)
        c, s = math.cos(rad), math.sin(rad)
        # Blade quad pair along radial direction
        L, W = 5.4, 0.26
        x0, z0 = -s * W * 0.5, c * W * 0.5
        x1, z1 = s * W * 0.5, -c * W * 0.5
        ex, ez = c * L, s * L
        rotor.add_quad((x0, 0.04, z0), (x1, 0.04, z1), (ex + x1, 0.04, ez + z1), (ex + x0, 0.04, ez + z0), dark)
        rotor.add_quad((x1, -0.04, z1), (x0, -0.04, z0), (ex + x0, -0.04, ez + z0), (ex + x1, -0.04, ez + z1), dark)

    return body.encode() + rotor.encode()


def lz(raw):
    f = [{"id": lzma.FILTER_LZMA1, "preset": 9, "lc": LC, "lp": 0, "pb": 0, "dict_size": 1 << 22}]
    return bytes([LC]) + lzma.compress(raw, format=lzma.FORMAT_RAW, filters=f)


def main():
    cars = cars_section()
    chars, clips = chars_and_clips_sections()
    guns = guns_section()
    heli = heli_section()
    secs = [("cars", cars), ("chars", chars), ("guns", guns), ("clips", clips), ("heli", heli)]
    blob = struct.pack("<I", len(secs)) + b"".join(struct.pack("<I", len(r)) for _, r in secs)
    blob += lz(b"".join(r for _, r in secs))
    print(f"[gen_assets] raw {sum(len(r) for _, r in secs)} B -> lzma {len(blob)} B")
    out_path = os.path.join(BUILD, "assets.c")
    with open(out_path, "w") as fp:
        fp.write("// generated by tools/gen_assets.py\n\n")
        fp.write(f"const int assets_blob_len = {len(blob)};\n")
        fp.write("const unsigned char assets_blob[] = {\n")
        for i in range(0, len(blob), 24):
            fp.write("    " + ",".join(str(x) for x in blob[i : i + 24]) + ",\n")
        fp.write("};\n")
    print(f"[gen_assets] wrote {out_path}")


if __name__ == "__main__":
    main()
