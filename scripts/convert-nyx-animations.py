#!/usr/bin/env python3
"""Convert Zach's animation library (VRMA/GLB/BVH) to animation-only GLBs
retargeted onto the shipped Roxy skeleton (uwp/Assets/nyx-model.glb).

Retarget math (per mapped humanoid bone):
    W_desired = D * R_align * W_tgt_rest,  D = W_src_anim * W_src_rest^-1
R_align is the shortest arc taking the target bone's rest child-direction
to the source bone's rest child-direction. It is identity when both rigs
rest in the same pose (VRMA T-pose -> Roxy T-pose) and corrects A-pose
rigs (Quaternius/KayKit/Mixamo GLBs), whose arms would otherwise stay
stuck straight out: delta-only retargeting preserves the rest-pose
difference, so an A-pose source's arms-down idle lands near T-pose.

Also: settle-spin trim (source VRMA IK convergence in the first ~0.35 s),
single-frame spike repair, quaternion sign continuity, hips grounding,
root-travel trend removal, facing-yaw correction, keyframe decimation.

Outputs: <out>/animations/<id>.glb, <out>/animations/catalog.json,
<out>/nyx_animation_catalog.h (generated C++ table), <out>/report.json.
"""
from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import math
import os
import re
import struct
import sys
from collections import Counter, defaultdict

FPS = 30.0

# ---------------------------------------------------------------- quats/vecs
def qnorm(q):
    l = math.sqrt(sum(x * x for x in q)) or 1.0
    return tuple(x / l for x in q)

def qmul(a, b):
    x, y, z, w = a; X, Y, Z, W = b
    return (w*X + x*W + y*Z - z*Y, w*Y - x*Z + y*W + z*X,
            w*Z + x*Y - y*X + z*W, w*W - x*X - y*Y - z*Z)

def qinv(q):
    return (-q[0], -q[1], -q[2], q[3])

def qrot(q, v):
    x, y, z, w = q
    cx = y*v[2] - z*v[1] + w*v[0]; cy = z*v[0] - x*v[2] + w*v[1]; cz = x*v[1] - y*v[0] + w*v[2]
    return (v[0] + 2*(y*cz - z*cy), v[1] + 2*(z*cx - x*cz), v[2] + 2*(x*cy - y*cx))

def slerp(a, b, t):
    a = qnorm(a); b = qnorm(b)
    d = sum(x*y for x, y in zip(a, b))
    if d < 0:
        b = tuple(-x for x in b); d = -d
    if d > 0.9995:
        return qnorm(tuple(a[i] + t*(b[i]-a[i]) for i in range(4)))
    th = math.acos(max(-1.0, min(1.0, d))); s = math.sin(th)
    return tuple((math.sin((1-t)*th)*a[i] + math.sin(t*th)*b[i]) / s for i in range(4))

def qangle(a, b):
    d = abs(sum(x*y for x, y in zip(qnorm(a), qnorm(b))))
    return 2.0 * math.acos(max(-1.0, min(1.0, d)))

def axis_angle(axis, ang):
    s = math.sin(ang/2.0)
    return (axis[0]*s, axis[1]*s, axis[2]*s, math.cos(ang/2.0))

def vsub(a, b): return tuple(a[i]-b[i] for i in range(3))
def vadd(a, b): return tuple(a[i]+b[i] for i in range(3))
def vscale(a, s): return tuple(x*s for x in a)
def vlen(a): return math.sqrt(sum(x*x for x in a))
def vnorm(a):
    l = vlen(a) or 1.0
    return tuple(x/l for x in a)
def vcross(a, b):
    return (a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0])

def shortest_arc(d_from, d_to):
    """Quaternion rotating unit d_from to unit d_to (shortest arc)."""
    d = sum(x*y for x, y in zip(d_from, d_to))
    if d > 0.9999:
        return (0.0, 0.0, 0.0, 1.0)
    if d < -0.9999:
        axis = vcross(d_from, (1.0, 0.0, 0.0))
        if vlen(axis) < 0.1:
            axis = vcross(d_from, (0.0, 0.0, 1.0))
        return axis_angle(vnorm(axis), math.pi)
    axis = vnorm(vcross(d_from, d_to))
    return axis_angle(axis, math.acos(max(-1.0, min(1.0, d))))

# ---------------------------------------------------------------- glb io
CT = {5120: ('b', 1), 5121: ('B', 1), 5122: ('h', 2), 5123: ('H', 2),
      5125: ('I', 4), 5126: ('f', 4)}
NC = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}

def load_glb(path):
    d = open(path, 'rb').read()
    if d[:4] != b'glTF':
        raise ValueError('not a GLB')
    ln = struct.unpack('<I', d[12:16])[0]
    j = json.loads(d[20:20+ln])
    off = 20 + ln
    binchunk = b''
    if off + 8 <= len(d):
        bl = struct.unpack('<I', d[off:off+4])[0]
        binchunk = d[off+8:off+8+bl]
    return j, binchunk

def accessor_values(j, b, idx):
    a = j['accessors'][idx]
    n = NC[a['type']]
    fmt, sz = CT[a['componentType']]
    count = a['count']
    if 'bufferView' not in a:
        out = [(0.0,)*n for _ in range(count)]
    else:
        bv = j['bufferViews'][a['bufferView']]
        start = bv.get('byteOffset', 0) + a.get('byteOffset', 0)
        stride = bv.get('byteStride', sz*n)
        out = []
        for i in range(count):
            vals = struct.unpack_from('<' + fmt*n, b, start + i*stride)
            if a.get('normalized'):
                mx = {5120: 127, 5121: 255, 5122: 32767, 5123: 65535}[a['componentType']]
                vals = tuple(max(v/mx, -1.0) if a['componentType'] in (5120, 5122)
                             else v/mx for v in vals)
            out.append(tuple(float(v) for v in vals))
    sp = a.get('sparse')
    if sp:
        idxs = accessor_values(j, b, -1) if False else None
        # sparse indices/values have their own bufferViews
        def sparse_part(part, comp_type, typ):
            bv = j['bufferViews'][part['bufferView']]
            nn = NC[typ]; f2, s2 = CT[comp_type]
            base = bv.get('byteOffset', 0) + part.get('byteOffset', 0)
            return [struct.unpack_from('<' + f2*nn, b, base + i*s2*nn)
                    for i in range(sp['count'])]
        sidx = sparse_part(sp['indices'], sp['indices']['componentType'], 'SCALAR')
        svals = sparse_part(sp['values'], a['componentType'], a['type'])
        out = list(out)
        for (ii,), vv in zip(sidx, svals):
            out[ii] = tuple(float(v) for v in vv)
    return out

# ---------------------------------------------------------------- bone names
FINGERS = ('thumb', 'index', 'middle', 'ring', 'little')
HUMANOID_CHILD = {
    'hips': 'spine', 'spine': 'chest', 'chest': 'neck', 'upperChest': 'neck',
    'neck': 'head', 'head': None,
    'leftShoulder': 'leftUpperArm', 'rightShoulder': 'rightUpperArm',
    'leftUpperArm': 'leftLowerArm', 'rightUpperArm': 'rightLowerArm',
    'leftLowerArm': 'leftHand', 'rightLowerArm': 'rightHand',
    'leftHand': 'leftMiddleProximal', 'rightHand': 'rightMiddleProximal',
    'leftUpperLeg': 'leftLowerLeg', 'rightUpperLeg': 'rightLowerLeg',
    'leftLowerLeg': 'leftFoot', 'rightLowerLeg': 'rightFoot',
    'leftFoot': 'leftToes', 'rightFoot': 'rightToes',
    'leftToes': None, 'rightToes': None,
}
for _s in ('left', 'right'):
    for _f in ('Thumb', 'Index', 'Middle', 'Ring', 'Little'):
        HUMANOID_CHILD[f'{_s}{_f}Metacarpal'] = f'{_s}{_f}Proximal'
        HUMANOID_CHILD[f'{_s}{_f}Proximal'] = f'{_s}{_f}Intermediate'
        HUMANOID_CHILD[f'{_s}{_f}Intermediate'] = f'{_s}{_f}Distal'
        HUMANOID_CHILD[f'{_s}{_f}Distal'] = None

def map_bone_name(raw):
    """Node name -> VRM humanoid bone name or None."""
    if not raw:
        return None
    name = raw.strip()
    # strip common prefixes
    name = re.sub(r'^(mixamorig\d*[:_]|armature[|:_]|rig[|:_])', '', name, flags=re.I)
    # VRoid J_Bip_L_UpperArm / J_Bip_C_Hips
    m = re.match(r'J_Bip_([LRC])_(.+)', name)
    if m:
        side = {'L': 'left', 'R': 'right', 'C': ''}[m.group(1)]
        core = m.group(2)
        return map_core(side, core)
    low = name.lower()
    # side detection
    side = ''
    core = name
    for pat, s in ((r'^left[ _\-]?', 'left'), (r'^right[ _\-]?', 'right'),
                   (r'^l[ _\-]', 'left'), (r'^r[ _\-]', 'right'),
                   (r'[ _\-]l$', 'left'), (r'[ _\-]r$', 'right'),
                   (r'\.l$', 'left'), (r'\.r$', 'right'),
                   (r'_left$', 'left'), (r'_right$', 'right')):
        m = re.search(pat, low)
        if m:
            side = s
            core = name[:m.start()] + name[m.end():] if m.start() == 0 else name[:m.start()]
            break
    return map_core(side, core)

def map_core(side, core_raw):
    core = re.sub(r'[^a-z0-9]', '', core_raw.lower())
    # fingers first: thumb1, indexproximal, handthumb2, pinky...
    for f in FINGERS + ('pinky',):
        if f in core:
            fname = 'little' if f == 'pinky' else f
            rest = core.replace('hand', '').replace(f, '')
            seg = None
            if 'metacarpal' in rest or rest.endswith('0'):
                seg = 'Metacarpal'
            elif 'proximal' in rest or rest.endswith('1'):
                seg = 'Proximal'
            elif 'intermediate' in rest or 'middle' in rest and f != 'middle' or rest.endswith('2'):
                seg = 'Intermediate'
            elif 'distal' in rest or rest.endswith('3'):
                seg = 'Distal'
            if seg and side:
                return f"{side}{fname.capitalize()}{seg}"
            return None
    table = {
        'hips': 'hips', 'hip': 'hips', 'pelvis': 'hips', 'root': 'hips',
        'spine': 'spine', 'spine1': 'chest', 'chest': 'chest',
        'spine2': 'upperChest', 'upperchest': 'upperChest',
        'neck': 'neck', 'head': 'head',
        'shoulder': 'Shoulder', 'clavicle': 'Shoulder', 'collar': 'Shoulder',
        'upperarm': 'UpperArm', 'arm': 'UpperArm', 'humerus': 'UpperArm',
        'lowerarm': 'LowerArm', 'forearm': 'LowerArm', 'elbow': 'LowerArm',
        'hand': 'Hand', 'wrist': 'Hand',
        'upperleg': 'UpperLeg', 'upleg': 'UpperLeg', 'thigh': 'UpperLeg',
        'lowerleg': 'LowerLeg', 'shin': 'LowerLeg', 'calf': 'LowerLeg',
        'foot': 'Foot', 'ankle': 'Foot',
        'toe': 'Toes', 'toes': 'Toes', 'toebase': 'Toes', 'ball': 'Toes',
    }
    if core == 'leg':  # Mixamo LeftLeg = lower leg (LeftUpLeg is upper)
        return f'{side}LowerLeg' if side else None
    if core in ('hipjoint', 'shoulderjoint'):
        return None
    hit = table.get(core)
    if hit is None:
        return None
    if hit[0].isupper():  # sided bone
        return f'{side}{hit}' if side else None
    return hit

# ---------------------------------------------------------------- target rig
class Target:
    def __init__(self, model_path):
        j, _ = load_glb(model_path)
        self.j = j
        self.nodes = j['nodes']
        self.parent = {}
        for i, n in enumerate(self.nodes):
            for c in n.get('children', []):
                self.parent[c] = i
        hb = j['extensions']['VRMC_vrm']['humanoid']['humanBones']
        self.human = {k: v['node'] for k, v in hb.items() if k not in ('leftEye', 'rightEye')}
        self.restW, self.restP = {}, {}
        for i in range(len(self.nodes)):
            self._solve(i)
        # topo order parents-first over humanoid + ancestors
        keep = set()
        for node in self.human.values():
            i = node
            while True:
                keep.add(i)
                if i not in self.parent:
                    break
                i = self.parent[i]
        self.keep = keep
        topo, seen = [], set()
        def visit(i):
            if i in seen:
                return
            if i in self.parent:
                visit(self.parent[i])
            seen.add(i); topo.append(i)
        for i in sorted(keep):
            visit(i)
        self.topo = topo
        self.hips_node = self.human['hips']
        self.hips_rest_world = self.restP[self.hips_node]
        self.toe_rest_y = min(self.restP[self.human['leftToes']][1],
                              self.restP[self.human['rightToes']][1])
        # rest child direction per humanoid bone (world)
        self.child_dir = {}
        for bone, node in self.human.items():
            child = HUMANOID_CHILD.get(bone)
            if child and child in self.human:
                d = vsub(self.restP[self.human[child]], self.restP[node])
                if vlen(d) > 1e-6:
                    self.child_dir[bone] = vnorm(d)

    def _solve(self, i):
        if i in self.restW:
            return
        n = self.nodes[i]
        lr = qnorm(tuple(n.get('rotation', (0, 0, 0, 1))))
        lt = tuple(n.get('translation', (0, 0, 0)))
        if i in self.parent:
            self._solve(self.parent[i])
            self.restW[i] = qnorm(qmul(self.restW[self.parent[i]], lr))
            self.restP[i] = vadd(self.restP[self.parent[i]],
                                 qrot(self.restW[self.parent[i]], lt))
        else:
            self.restW[i] = lr; self.restP[i] = lt

# ---------------------------------------------------------------- sources
class SourceClip:
    """nodes: [{name,parent,rest_t,rest_q,rest_s}]; human: bone->node;
    channels: {(node,path):(times,vals,interp)}"""
    def __init__(self, name, nodes, human, channels, duration):
        self.name = name
        self.nodes = nodes
        self.human = human
        self.channels = channels
        self.duration = duration
        self.restW, self.restP, self.restS = {}, {}, {}
        for i in range(len(nodes)):
            self._solve(i)
        keep = set()
        for node in human.values():
            i = node
            while i is not None:
                keep.add(i)
                i = nodes[i]['parent']
        self.keep = sorted(keep, key=lambda i: self._depth(i))

    def _depth(self, i):
        d = 0
        while self.nodes[i]['parent'] is not None:
            i = self.nodes[i]['parent']; d += 1
        return d

    def _solve(self, i):
        if i in self.restW:
            return
        n = self.nodes[i]
        lr, lt, ls = n['rest_q'], n['rest_t'], n['rest_s']
        p = n['parent']
        if p is not None:
            self._solve(p)
            self.restW[i] = qnorm(qmul(self.restW[p], lr))
            off = qrot(self.restW[p], tuple(lt[k]*self.restS[p][k] for k in range(3)))
            self.restP[i] = vadd(self.restP[p], off)
            self.restS[i] = tuple(self.restS[p][k]*ls[k] for k in range(3))
        else:
            self.restW[i] = lr; self.restP[i] = lt; self.restS[i] = ls

    def sample_channel(self, node, path, t):
        ch = self.channels.get((node, path))
        if not ch:
            return None
        times, vals, interp = ch
        if not times:
            return None
        if t <= times[0]:
            return vals[0]
        if t >= times[-1]:
            return vals[-1]
        k = bisect.bisect_right(times, t) - 1
        k = max(0, min(k, len(vals)-2))
        if interp == 'STEP':
            return vals[k]
        span = times[k+1] - times[k]
        f = 0.0 if span == 0 else (t - times[k]) / span
        if path == 'rotation':
            return slerp(vals[k], vals[k+1], f)
        return tuple(vals[k][i] + f*(vals[k+1][i]-vals[k][i]) for i in range(len(vals[k])))

    def fk(self, t):
        """World (quat,pos,scale) for kept nodes at time t."""
        W = {}
        for i in self.keep:
            n = self.nodes[i]
            lr = self.sample_channel(i, 'rotation', t)
            lr = qnorm(lr) if lr else n['rest_q']
            lt = self.sample_channel(i, 'translation', t) or n['rest_t']
            ls = self.sample_channel(i, 'scale', t) or n['rest_s']
            p = n['parent']
            if p is not None and p in W:
                pq, pp, ps = W[p]
                wr = qnorm(qmul(pq, lr))
                off = qrot(pq, tuple(lt[k]*ps[k] for k in range(3)))
                W[i] = (wr, vadd(pp, off), tuple(ps[k]*ls[k] for k in range(3)))
            else:
                W[i] = (lr, tuple(lt), tuple(ls))
        return W

def clips_from_glb(path):
    j, b = load_glb(path)
    nodes_raw = j.get('nodes', [])
    parent = {}
    for i, n in enumerate(nodes_raw):
        for c in n.get('children', []):
            parent[c] = i
    nodes = []
    for i, n in enumerate(nodes_raw):
        nodes.append({
            'name': n.get('name', ''),
            'parent': parent.get(i),
            'rest_t': tuple(n.get('translation', (0, 0, 0))),
            'rest_q': qnorm(tuple(n.get('rotation', (0, 0, 0, 1)))),
            'rest_s': tuple(n.get('scale', (1, 1, 1))),
        })
    human = {}
    ext = j.get('extensions', {})
    if 'VRMC_vrm_animation' in ext:
        hb = ext['VRMC_vrm_animation'].get('humanoid', {}).get('humanBones', {})
        human = {k: v['node'] for k, v in hb.items()}
    elif 'VRMC_vrm' in ext:
        hb = ext['VRMC_vrm'].get('humanoid', {}).get('humanBones', {})
        human = {k: v['node'] for k, v in hb.items()}
    elif 'VRM' in ext:
        for h in ext['VRM'].get('humanoid', {}).get('humanBones', []):
            human[h['bone']] = h['node']
    if not human:
        for i, n in enumerate(nodes):
            bone = map_bone_name(n['name'])
            if bone and bone not in human:
                human[bone] = i
    human = {k: v for k, v in human.items()
             if k not in ('leftEye', 'rightEye') and 0 <= v < len(nodes)}
    if 'hips' not in human:
        # Numbered spine chain with no hips/head names (Blender rigify
        # exports: spine, spine.001 ... spine.006): assign by order.
        chain = []
        for i, n in enumerate(nodes):
            m = re.fullmatch(r'spine(?:\.(\d+))?', n['name'].strip().lower())
            if m:
                chain.append((int(m.group(1) or 0), i))
        chain.sort()
        if len(chain) >= 4:
            for bone, (_, node) in zip(
                    ('hips', 'spine', 'chest', 'upperChest', 'neck', 'head'), chain):
                human[bone] = node
    # upperChest folds into chest when target has no upperChest (handled later)
    anims = j.get('animations', [])
    clips = []
    for anim in anims:
        channels = {}
        duration = 0.0
        for ch in anim.get('channels', []):
            s = anim['samplers'][ch['sampler']]
            node = ch['target'].get('node')
            path = ch['target']['path']
            if node is None or path not in ('rotation', 'translation', 'scale'):
                continue
            times = [v[0] for v in accessor_values(j, b, s['input'])]
            vals = accessor_values(j, b, s['output'])
            interp = s.get('interpolation', 'LINEAR')
            if interp == 'CUBICSPLINE':
                vals = vals[1::3]
                interp = 'LINEAR'
            if not times or not vals:
                continue
            channels[(node, path)] = (times, vals, interp)
            duration = max(duration, times[-1])
        if channels:
            clips.append(SourceClip(anim.get('name', ''), nodes, dict(human),
                                    channels, duration))
    return clips, len(anims)

def clips_from_bvh(path):
    text = open(path, 'r', errors='replace').read()
    lines = text.splitlines()
    nodes = []       # name,parent,offset,channels[(kind,axis)]
    stack = []
    i = 0
    frames = 0
    frame_time = 1.0/30.0
    motion = []
    in_motion = False
    while i < len(lines):
        line = lines[i].strip(); i += 1
        if not line:
            continue
        if in_motion:
            if line.startswith('Frames:') or line.startswith('Frame Time:'):
                continue
            motion.append([float(x) for x in line.split()])
            continue
        parts = line.split()
        kw = parts[0].upper()
        if kw in ('ROOT', 'JOINT'):
            name = parts[1] if len(parts) > 1 else f'joint{len(nodes)}'
            parent = stack[-1] if stack else None
            nodes.append({'name': name, 'parent': parent, 'offset': (0, 0, 0),
                          'channels': []})
            stack.append(len(nodes)-1)
        elif kw == 'END':
            parent = stack[-1] if stack else None
            nodes.append({'name': f'EndSite{len(nodes)}', 'parent': parent,
                          'offset': (0, 0, 0), 'channels': []})
            stack.append(len(nodes)-1)
        elif kw == 'OFFSET':
            nodes[stack[-1]]['offset'] = tuple(float(x) for x in parts[1:4])
        elif kw == 'CHANNELS':
            nodes[stack[-1]]['channels'] = parts[2:]
        elif kw == '}':
            if stack:
                stack.pop()
        elif kw == 'MOTION':
            in_motion = True
        elif kw == 'FRAMES:':
            frames = int(parts[1])
        elif kw == 'FRAME':
            frame_time = float(parts[2])
    # Frames:/Frame Time: come after MOTION in the file; reparse header
    m = re.search(r'Frames:\s*(\d+)', text)
    if m:
        frames = int(m.group(1))
    m = re.search(r'Frame Time:\s*([0-9.eE+-]+)', text)
    if m:
        frame_time = float(m.group(1))
    motion = [row for row in motion if row]
    if not nodes or not motion:
        raise ValueError('empty BVH')
    total_channels = sum(len(n['channels']) for n in nodes)
    if motion and len(motion[0]) < total_channels:
        raise ValueError(f'BVH channel mismatch {len(motion[0])} < {total_channels}')
    # decimate motion to <=30fps keys
    step = max(1, int(round((1.0/30.0) / frame_time))) if frame_time > 0 else 1
    rows = motion[::step]
    if rows[-1] is not motion[-1]:
        rows.append(motion[-1])
    times = [min(k*step, len(motion)-1) * frame_time for k in range(len(rows))]
    src_nodes = []
    human = {}
    for idx, n in enumerate(nodes):
        src_nodes.append({'name': n['name'], 'parent': n['parent'],
                          'rest_t': tuple(n['offset']),
                          'rest_q': (0, 0, 0, 1), 'rest_s': (1, 1, 1)})
        bone = map_bone_name(n['name'])
        if bone and bone not in human:
            human[bone] = idx
    channels = {}
    col = 0
    for idx, n in enumerate(nodes):
        chans = n['channels']
        if chans:
            pos = {}
            rot_axes = []
            for c_i, cname in enumerate(chans):
                axis = cname[0].lower()
                if cname.lower().endswith('position'):
                    pos[axis] = col + c_i
                elif cname.lower().endswith('rotation'):
                    rot_axes.append((axis, col + c_i))
            if pos:
                vals = []
                for row in rows:
                    vals.append(tuple(row[pos[a]] if a in pos else n['offset'][k]
                                      for k, a in enumerate('xyz')))
                channels[(idx, 'translation')] = (times, vals, 'LINEAR')
            if rot_axes:
                vals = []
                for row in rows:
                    q = (0.0, 0.0, 0.0, 1.0)
                    for axis, c_i in rot_axes:
                        ang = math.radians(row[c_i])
                        ax = {'x': (1, 0, 0), 'y': (0, 1, 0), 'z': (0, 0, 1)}[axis]
                        q = qmul(q, axis_angle(ax, ang))
                    vals.append(qnorm(q))
                channels[(idx, 'rotation')] = (times, vals, 'LINEAR')
        col += len(chans)
    duration = times[-1] if times else 0.0
    return [SourceClip(os.path.splitext(os.path.basename(path))[0],
                       src_nodes, human, channels, duration)], 1

# ---------------------------------------------------------------- retarget
class Retargeted:
    pass

def retarget(src: SourceClip, tgt: Target, trim=True, window=None, loop_hint=False):
    """Returns dict with per-frame local quats per target node, hips track,
    desired world quats per humanoid bone, metrics."""
    human = dict(src.human)
    # fold upperChest into chest if needed
    if 'upperChest' in human and 'upperChest' not in tgt.human:
        if 'chest' not in human:
            human['chest'] = human.pop('upperChest')
        else:
            # keep chest; upperChest motion is lost but neck/head are world-based
            human.pop('upperChest')
    mapped = {tgt.human[b]: (b, sn) for b, sn in human.items() if b in tgt.human}
    if 'hips' not in human or len(mapped) < 8:
        raise ValueError(f'too few mapped bones ({len(mapped)}): {sorted(human)}')
    # facing yaw from rest left/right upper arms (fallback shoulders/legs)
    yaw = 0.0
    for lb, rb in (('leftUpperArm', 'rightUpperArm'), ('leftShoulder', 'rightShoulder'),
                   ('leftUpperLeg', 'rightUpperLeg')):
        if lb in human and rb in human:
            lp = src.restP[human[lb]]; rp = src.restP[human[rb]]
            left_dir = vsub(lp, rp)
            if abs(left_dir[0]) + abs(left_dir[2]) > 1e-6:
                # forward = left x up... left=+X,up=+Y -> fwd=+Z via cross(left,up)? XxY=Z yes
                fwd = vcross(vnorm((left_dir[0], 0, left_dir[2])), (0, 1, 0))
                yaw = math.atan2(fwd[0], fwd[2])  # rotation about Y from +Z
            break
    yaw_q = axis_angle((0, 1, 0), -yaw)
    yaw_q_inv = qinv(yaw_q)
    def fix_dir(d):
        return qrot(yaw_q, d)
    # R_align per bone
    r_align = {}
    for bone, sn in human.items():
        if bone not in tgt.human:
            continue
        child = HUMANOID_CHILD.get(bone)
        R = (0.0, 0.0, 0.0, 1.0)
        if child and child in human and bone in tgt.child_dir:
            d_src = vsub(src.restP[human[child]], src.restP[sn])
            if vlen(d_src) > 1e-6:
                d_src = fix_dir(vnorm(d_src))
                ang = math.acos(max(-1, min(1, sum(x*y for x, y in
                                                   zip(tgt.child_dir[bone], d_src)))))
                if ang < math.radians(100):
                    R = shortest_arc(tgt.child_dir[bone], d_src)
        r_align[bone] = R
    src_hips_rest = src.restP[human['hips']]
    # Scale by leg length (hips->toe), not hips height: BVH rigs rest with
    # hips at the origin and legs below, in inches, while animated hips sit
    # at standing height. The hips reference is the standing position.
    src_toe_rest_y = min(src.restP[human[b]][1] for b in
                         ('leftToes', 'rightToes', 'leftFoot', 'rightFoot') if b in human)
    leg_src = src_hips_rest[1] - src_toe_rest_y
    leg_tgt = tgt.hips_rest_world[1] - tgt.toe_rest_y
    scale = leg_tgt / leg_src if leg_src > 1e-6 else 1.0
    hips_ref_y = src_hips_rest[1] if abs(src_toe_rest_y) < 0.2 * leg_src else leg_src
    src_hips_ref = (src_hips_rest[0], hips_ref_y, src_hips_rest[2])
    toe_ref_y = src_toe_rest_y + (hips_ref_y - src_hips_rest[1])
    win_start, win_dur = window if window else (0.0, src.duration)
    dur = min(win_dur, src.duration - win_start)
    is_pose = dur < 0.2
    if is_pose:
        frame_times = [0.0, 0.5]
        sample_times = [0.0, 0.0]
    else:
        n = max(2, int(round(dur * FPS)) + 1)
        frame_times = [min(i / FPS, dur) for i in range(n)]
        sample_times = [win_start + t for t in frame_times]
    # pass 1: desired world quats + hips world pos (target space)
    desired = []   # per frame {bone: quat}
    hips_world = []
    toe_y = []
    for t in sample_times:
        W = src.fk(t)
        frame = {}
        for bone, sn in human.items():
            if bone not in tgt.human:
                continue
            D = qmul(W[sn][0], qinv(src.restW[sn]))
            if abs(yaw) > 1e-4:
                D = qmul(qmul(yaw_q, D), yaw_q_inv)
            frame[bone] = qnorm(qmul(qmul(D, r_align[bone]),
                                     tgt.restW[tgt.human[bone]]))
        desired.append(frame)
        hp = W[human['hips']][1]
        off = fix_dir(vsub(hp, src_hips_ref))
        hips_world.append(vadd(tgt.hips_rest_world, vscale(off, scale)))
        toes = [W[human[b]][1][1] for b in ('leftToes', 'rightToes', 'leftFoot', 'rightFoot')
                if b in human]
        toe_y.append(min(toes) if toes else src_hips_rest[1])
    # root travel trend removal (XZ linear drift)
    if len(hips_world) > 2 and not is_pose:
        n = len(hips_world)
        drift = (hips_world[-1][0]-hips_world[0][0], hips_world[-1][2]-hips_world[0][2])
        if math.hypot(*drift) > 0.25:
            hips_world = [(p[0] - drift[0]*i/(n-1), p[1], p[2] - drift[1]*i/(n-1))
                          for i, p in enumerate(hips_world)]
    # Center hips XZ on the origin (median): root-motion clips start metres
    # from origin; the companion stays on her disc.
    if len(hips_world) > 2 and not is_pose:
        med_x = sorted(p[0] for p in hips_world)[len(hips_world)//2]
        med_z = sorted(p[2] for p in hips_world)[len(hips_world)//2]
        hips_world = [(p[0] - med_x, p[1], p[2] - med_z) for p in hips_world]
    # grounding
    hips_ratio = sorted(p[1] for p in hips_world)[len(hips_world)//2] / tgt.hips_rest_world[1]
    shift = 0.0
    if hips_ratio > 0.6:
        shift = -(min(toe_y) - toe_ref_y) * scale
        shift = max(-0.18, min(0.18, shift))
    hips_world = [(p[0], p[1] + shift, p[2]) for p in hips_world]

    def locals_from_desired(desired_frames):
        """Local quats per target node for mapped bones."""
        tracks = {tn: [] for tn in mapped}
        for frame in desired_frames:
            Wd = {}
            for tn in tgt.topo:
                if tn in mapped:
                    Wd[tn] = frame[mapped[tn][0]]
                elif tn in tgt.parent and tgt.parent[tn] in Wd:
                    rel = qmul(qinv(tgt.restW[tgt.parent[tn]]), tgt.restW[tn])
                    Wd[tn] = qnorm(qmul(Wd[tgt.parent[tn]], rel))
                else:
                    Wd[tn] = tgt.restW[tn]
            for tn in mapped:
                pw = Wd[tgt.parent[tn]] if tn in tgt.parent else (0, 0, 0, 1)
                local = qnorm(qmul(qinv(pw), Wd[tn]))
                if tracks[tn] and sum(a*b for a, b in zip(local, tracks[tn][-1])) < 0:
                    local = tuple(-x for x in local)
                tracks[tn].append(local)
        return tracks

    tracks = locals_from_desired(desired)
    # settle-spin repair
    settle_trim = 0.0
    if trim and not is_pose and len(frame_times) > 10:
        steps = []
        for i in range(1, len(frame_times)):
            steps.append(max(qangle(tracks[tn][i], tracks[tn][i-1]) for tn in tracks))
        early = [s for s in steps[:int(0.6*FPS)]]
        if early and max(early) > math.radians(25):
            settle = None
            for i in range(len(steps)-3):
                if frame_times[i] > 0.6:
                    break
                if all(s < math.radians(20) for s in steps[i:i+3]):
                    settle = i
                    break
            if settle:
                remaining = frame_times[-1] - frame_times[settle]
                loop_intent = loop_hint or 'loop' in src.name.lower()
                if loop_intent:
                    # Blend the garbage head from the last pose into the
                    # settled pose: loop seam becomes exact, no spin.
                    for i in range(settle):
                        f = i / settle
                        f = f * f * (3 - 2 * f)
                        for bone in desired[i]:
                            desired[i][bone] = slerp(desired[-1][bone],
                                                     desired[settle][bone], f)
                        hips_world[i] = tuple(hips_world[-1][k] +
                                              f * (hips_world[settle][k] -
                                                   hips_world[-1][k]) for k in range(3))
                    tracks = locals_from_desired(desired)
                    settle_trim = -frame_times[settle]  # negative: blended, not trimmed
                elif remaining >= 0.7:
                    settle_trim = frame_times[settle]
                    frame_times = [t - settle_trim for t in frame_times[settle:]]
                    desired = desired[settle:]
                    hips_world = hips_world[settle:]
                    tracks = {tn: v[settle:] for tn, v in tracks.items()}
                else:
                    # hold the settled pose over the garbage head
                    for tn in tracks:
                        for i in range(settle):
                            tracks[tn][i] = tracks[tn][settle]
                    for i in range(settle):
                        desired[i] = dict(desired[settle])
                        hips_world[i] = hips_world[settle]
    # spike repair (single-frame glitches)
    spikes = 0
    if not is_pose:
        for _ in range(2):
            for tn, vals in tracks.items():
                for i in range(1, len(vals)-1):
                    s_in = qangle(vals[i], vals[i-1])
                    s_out = qangle(vals[i+1], vals[i])
                    s_skip = qangle(vals[i+1], vals[i-1])
                    if s_in > math.radians(35) and s_out > math.radians(35) \
                            and s_skip < s_in * 0.6:
                        vals[i] = slerp(vals[i-1], vals[i+1], 0.5)
                        spikes += 1
    # Flip-segment repair: BVH Euler gimbal flips (and some VRMA keys) jump
    # >50 deg for 1-4 frames then return near the anchor pose. Replace the
    # segment with a slerp between anchors. Legit fast motion that does not
    # return (pirouette whip) is kept.
    if not is_pose:
        for tn, vals in tracks.items():
            i = 1
            while i < len(vals) - 1:
                if qangle(vals[i], vals[i-1]) > math.radians(50):
                    anchor = vals[i-1]
                    j = None
                    for k in range(i+1, min(len(vals), i+5)):
                        if qangle(vals[k], anchor) < math.radians(50):
                            j = k
                            break
                    if j is not None:
                        for m in range(i, j):
                            vals[m] = slerp(anchor, vals[j], (m - i + 1) / (j - i + 1))
                        spikes += j - i
                        i = j
                        continue
                i += 1
    # Angular-velocity clamp: remaining >60 deg/frame steps (transition
    # flips longer than the segment window, whip keys) spread over frames
    # instead of snapping. Forward+backward passes keep endpoints exact.
    if not is_pose:
        cap = math.radians(60)
        for vals in tracks.values():
            for _ in range(2):
                for i in range(1, len(vals)):
                    step = qangle(vals[i], vals[i-1])
                    if step > cap:
                        vals[i] = slerp(vals[i-1], vals[i], cap / step)
                for i in range(len(vals) - 2, -1, -1):
                    step = qangle(vals[i], vals[i+1])
                    if step > cap:
                        vals[i] = slerp(vals[i+1], vals[i], cap / step)
    # finger pop smoothing: distal finger keys in some VRMA clips jump
    # 30-60 deg in one frame (UAL1_Dance_Loop pop); fingers are small on
    # screen, so blend outliers toward their neighbours.
    for _ in range(3):
        for tn, vals in tracks.items():
            bone = mapped[tn][0]
            if not any(f in bone for f in ('Thumb', 'Index', 'Middle', 'Ring', 'Little')):
                continue
            for i in range(1, len(vals)-1):
                if qangle(vals[i], vals[i-1]) > math.radians(20):
                    vals[i] = slerp(vals[i], slerp(vals[i-1], vals[i+1], 0.5), 0.6)
    # hips local track (parent = armature, rest transform)
    hips_parent = tgt.parent[tgt.hips_node]
    hips_track = []
    for p in hips_world:
        d = vsub(p, tgt.restP[hips_parent])
        hips_track.append(qrot(qinv(tgt.restW[hips_parent]), d))
    out = Retargeted()
    out.times = frame_times
    out.tracks = tracks          # target node -> [quat]
    out.mapped = mapped          # target node -> (bone, src node)
    out.desired = desired        # per frame bone -> world quat
    out.hips_world = hips_world
    out.hips_track = hips_track
    out.duration = frame_times[-1] if frame_times else 0.0
    out.is_pose = is_pose
    out.scale = scale
    out.yaw_deg = math.degrees(yaw)
    out.settle_trim = settle_trim
    out.spikes = spikes
    out.ground_shift = shift
    out.human = human
    return out

def target_fk_positions(rt, tgt):
    """World positions of humanoid bones per frame (for metrics)."""
    frames = []
    for fi, frame in enumerate(rt.desired):
        Wd, P = {}, {}
        for tn in tgt.topo:
            if tn in rt.mapped:
                Wd[tn] = frame[rt.mapped[tn][0]]
            elif tn in tgt.parent and tgt.parent[tn] in Wd:
                rel = qmul(qinv(tgt.restW[tgt.parent[tn]]), tgt.restW[tn])
                Wd[tn] = qnorm(qmul(Wd[tgt.parent[tn]], rel))
            else:
                Wd[tn] = tgt.restW[tn]
            if tn == tgt.hips_node:
                P[tn] = rt.hips_world[fi]
            elif tn in tgt.parent and tgt.parent[tn] in P:
                lt = tuple(tgt.nodes[tn].get('translation', (0, 0, 0)))
                P[tn] = vadd(P[tgt.parent[tn]], qrot(Wd[tgt.parent[tn]], lt))
            else:
                P[tn] = tgt.restP[tn]
        frames.append({bone: P[node] for bone, node in tgt.human.items() if node in P})
    return frames

def clip_metrics(rt, tgt):
    pos = target_fk_positions(rt, tgt)
    def med(vals):
        s = sorted(vals)
        return s[len(s)//2] if s else 0.0
    hands_y = [p[b][1] for p in pos for b in ('leftHand', 'rightHand') if b in p]
    hands_z = [p[b][2] for p in pos for b in ('leftHand', 'rightHand') if b in p]
    hands_x = [abs(p[b][0]) for p in pos for b in ('leftHand', 'rightHand') if b in p]
    hips_y = [p['hips'][1] for p in pos if 'hips' in p]
    max_step = 0.0
    for vals in rt.tracks.values():
        for i in range(1, len(vals)):
            max_step = max(max_step, qangle(vals[i], vals[i-1]))
    seam = 0.0
    if len(rt.times) > 2:
        seam = max(qangle(vals[0], vals[-1]) for vals in rt.tracks.values())
    # joint travel (rad, summed over core bones)
    travel = 0.0
    for tn, vals in rt.tracks.items():
        bone = rt.mapped[tn][0]
        if 'Thumb' in bone or 'Index' in bone or 'Middle' in bone or \
           'Ring' in bone or 'Little' in bone:
            continue
        for i in range(1, len(vals)):
            travel += qangle(vals[i], vals[i-1])
    return {
        'hand_y_med': round(med(hands_y), 3), 'hand_y_min': round(min(hands_y), 3),
        'hand_y_max': round(max(hands_y), 3), 'hand_z_med': round(med(hands_z), 3),
        'hand_x_med': round(med(hands_x), 3),
        'hips_y_med': round(med(hips_y), 3),
        'max_step_deg': round(math.degrees(max_step), 1),
        'seam_deg': round(math.degrees(seam), 1),
        'travel_rad': round(travel, 2),
        'positions': pos,
    }

# ---------------------------------------------------------------- classify
# Token-prefix rules: a token matches when it starts with a prefix, so
# "chop" is not "hop" and "sitting" is "sit". Order is priority.
CATEGORY_RULES = [
    ('dance', ('dance', 'dancing', 'salsa', 'hiphop', 'breakdance', 'twerk', 'groove')),
    ('walk', ('walk', 'stroll', 'march')),
    ('run', ('run', 'running', 'jog', 'sprint')),
    ('combat', ('punch', 'kick', 'fight', 'sword', 'attack', 'block', 'boxing',
                'karate', 'mma', 'slash', 'shoot', 'pistol', 'ranged', 'melee',
                'shield', 'aim', 'reload', 'stab', 'chop', 'hook', 'hit')),
    ('magic', ('spell', 'magic', 'summon', 'transform', 'cast')),
    ('jump', ('jump', 'hop', 'leap')),
    ('swim', ('swim', 'dive')),
    ('exercise', ('pushup', 'squat', 'plank', 'yoga', 'stretch', 'situp',
                  'exercise', 'workout', 'burpee', 'salutation')),
    ('fall', ('fall', 'death', 'die', 'knock', 'trip', 'stumble', 'ragdoll',
              'collapse', 'spawn')),
    ('tools', ('dig', 'fish', 'hammer', 'saw', 'pickax', 'farm', 'work',
               'holding', 'lockpick', 'chop', 'watering', 'harvest', 'plant')),
    ('shy', ('shy', 'cute', 'embarrass', 'bashful', 'kawaii', 'nervous', 'fidget')),
    ('sit', ('sit', 'sitting', 'seated', 'chair', 'kneel', 'driving')),
    ('lie', ('lie', 'lying', 'sleep', 'lay', 'bed', 'nap', 'awaken')),
    ('wave', ('wave', 'waving', 'hello', 'greet', 'bye')),
    ('celebrate', ('celebrat', 'cheer', 'clap', 'victory', 'win', 'yay',
                   'applause', 'congrat')),
    ('think', ('think', 'ponder', 'confused', 'shrug')),
    ('look', ('look', 'glance', 'search', 'scan', 'peek')),
    ('talk', ('talk', 'speak', 'chat', 'conversation', 'explain', 'present')),
    ('emotion', ('cry', 'laugh', 'angry', 'sad', 'happy', 'surprise', 'fear',
                 'scared', 'excited', 'love', 'kiss', 'hug', 'bow', 'taunt',
                 'zombie')),
    ('gesture', ('point', 'nod', 'shake', 'yes', 'gesture', 'beckon', 'come',
                 'stop', 'thumbs', 'heart', 'blow', 'interact', 'pickup',
                 'consume', 'throw', 'use', 'scratch', 'agree', 'alert', 'pick', 'open')),
    ('locomotion', ('crawl', 'climb', 'crouch', 'sneak', 'tiptoe', 'turn',
                    'spin', 'strafe', 'dodge', 'roll', 'dash', 'slide', 'push',
                    'transition', 'arise')),
    ('idle', ('idle', 'stand', 'breath', 'sway', 'relax')),
]
INTENSITY = {'idle': 0, 'talk': 0, 'think': 0, 'look': 0, 'shy': 0, 'sit': 0,
             'lie': 0, 'wave': 1, 'gesture': 1, 'emotion': 1, 'other': 1,
             'tools': 1, 'magic': 1,
             'dance': 2, 'celebrate': 2, 'walk': 2, 'run': 2, 'jump': 2,
             'swim': 2, 'combat': 2, 'exercise': 2, 'fall': 2, 'locomotion': 2}

def name_tokens(rel_path, clip_name):
    blob = rel_path + ' ' + clip_name
    blob = re.sub(r'([a-z])([A-Z])', r'\1 \2', blob)
    return [t for t in re.split(r'[^a-z]+', blob.lower()) if t]

def classify(rel_path, clip_name, rt, metrics, tgt):
    name_blob = (rel_path + ' ' + clip_name).lower().replace('-', '_')
    hips_ratio = metrics['hips_y_med'] / tgt.hips_rest_world[1]
    static = rt.is_pose or metrics['travel_rad'] < 0.05
    tags = sorted(set(re.findall(r'[a-z]+', name_blob)) -
                  {'vrma', 'glb', 'bvh', 'loop', 'anim', 'animation', 'the', 'a'})
    if static:
        if 'sexy' in name_blob or '18' in rel_path:
            cat = 'sexy-pose'
        elif hips_ratio < 0.35:
            cat = 'pose-lying'
        elif hips_ratio < 0.75:
            cat = 'pose-sitting'
        else:
            cat = 'pose-standing'
        return 'pose', cat, tags[:8], False, 2
    cat = 'other'
    tokens = name_tokens(os.path.basename(rel_path), clip_name)
    for c, prefixes in CATEGORY_RULES:
        if any(tok.startswith(pre) for tok in tokens for pre in prefixes):
            cat = c
            break
    if cat == 'other':
        if hips_ratio < 0.4:
            cat = 'lie'
        elif hips_ratio < 0.75:
            cat = 'sit'
    loop_name = 'loop' in name_blob
    seam_ok = metrics['seam_deg'] < 25 and rt.duration >= 0.8
    loopable = bool(loop_name or seam_ok) and rt.duration >= 0.5
    if cat in ('fall', 'jump', 'wave'):
        loopable = loop_name and seam_ok
    return 'animation', cat, tags[:8], loopable, INTENSITY.get(cat, 1)

# ---------------------------------------------------------------- output glb
def decimate(times, vals, is_quat, tol):
    if len(times) <= 2:
        return times, vals
    keep = [0]
    for i in range(1, len(times)-1):
        a, b = keep[-1], i+1
        # error of interpolating i from a..b (check midpoint-ish: actual i)
        span = times[b] - times[a]
        f = 0 if span == 0 else (times[i]-times[a])/span
        if is_quat:
            interp = slerp(vals[a], vals[b], f)
            err = qangle(interp, vals[i])
        else:
            interp = tuple(vals[a][k] + f*(vals[b][k]-vals[a][k]) for k in range(3))
            err = vlen(vsub(interp, vals[i]))
        if err > tol:
            keep.append(i)
    keep.append(len(times)-1)
    return [times[i] for i in keep], [vals[i] for i in keep]

def write_clip_glb(path, clip_id, rt, tgt):
    # nodes: mapped target nodes, parent = nearest mapped ancestor
    mapped_nodes = sorted(rt.tracks.keys())
    idx_of = {tn: i for i, tn in enumerate(mapped_nodes)}
    nodes = []
    children = defaultdict(list)
    roots = []
    for tn in mapped_nodes:
        p = tgt.parent.get(tn)
        while p is not None and p not in idx_of:
            p = tgt.parent.get(p)
        node = {'name': tgt.nodes[tn].get('name', f'node{tn}')}
        lt = tgt.nodes[tn].get('translation')
        lr = tgt.nodes[tn].get('rotation')
        if lt:
            node['translation'] = list(lt)
        if lr:
            node['rotation'] = list(lr)
        nodes.append(node)
        if p is None:
            roots.append(idx_of[tn])
        else:
            children[idx_of[p]].append(idx_of[tn])
    for i, ch in children.items():
        nodes[i]['children'] = ch
    blobs = []
    accessors = []
    buffer_views = []
    def add_accessor(data, comp, count, typ, minmax=None):
        blobs.append(data)
        a = {'bufferView': len(buffer_views), 'componentType': comp,
             'count': count, 'type': typ}
        if minmax:
            a['min'], a['max'] = minmax
        accessors.append(a)
        buffer_views.append(None)  # filled below
        return len(accessors)-1
    samplers, channels = [], []
    for tn in mapped_nodes:
        times, vals = decimate(rt.times, rt.tracks[tn], True, math.radians(0.4))
        t_acc = add_accessor(b''.join(struct.pack('<f', t) for t in times),
                             5126, len(times), 'SCALAR', ([times[0]], [times[-1]]))
        v_acc = add_accessor(b''.join(struct.pack('<4f', *v) for v in vals),
                             5126, len(vals), 'VEC4')
        samplers.append({'input': t_acc, 'interpolation': 'LINEAR', 'output': v_acc})
        channels.append({'sampler': len(samplers)-1,
                         'target': {'node': idx_of[tn], 'path': 'rotation'}})
    times, vals = decimate(rt.times, rt.hips_track, False, 0.002)
    t_acc = add_accessor(b''.join(struct.pack('<f', t) for t in times),
                         5126, len(times), 'SCALAR', ([times[0]], [times[-1]]))
    v_acc = add_accessor(b''.join(struct.pack('<3f', *v) for v in vals),
                         5126, len(vals), 'VEC3')
    samplers.append({'input': t_acc, 'interpolation': 'LINEAR', 'output': v_acc})
    channels.append({'sampler': len(samplers)-1,
                     'target': {'node': idx_of[tgt.hips_node], 'path': 'translation'}})
    out_bin = bytearray()
    for i, blob in enumerate(blobs):
        while len(out_bin) % 4:
            out_bin.append(0)
        buffer_views[i] = {'buffer': 0, 'byteOffset': len(out_bin),
                           'byteLength': len(blob)}
        out_bin.extend(blob)
    doc = {
        'asset': {'version': '2.0', 'generator': 'xllama convert-nyx-animations'},
        'scene': 0,
        'scenes': [{'nodes': roots}],
        'nodes': nodes,
        'animations': [{'name': clip_id, 'samplers': samplers, 'channels': channels}],
        'accessors': accessors,
        'bufferViews': buffer_views,
        'buffers': [{'byteLength': len(out_bin)}],
    }
    js = json.dumps(doc, separators=(',', ':')).encode()
    while len(js) % 4:
        js += b' '
    while len(out_bin) % 4:
        out_bin.append(0)
    glb = (struct.pack('<III', 0x46546C67, 2, 12+8+len(js)+8+len(out_bin))
           + struct.pack('<II', len(js), 0x4E4F534A) + js
           + struct.pack('<II', len(out_bin), 0x004E4942) + bytes(out_bin))
    with open(path, 'wb') as f:
        f.write(glb)
    return len(glb)

# ---------------------------------------------------------------- main
def slugify(s):
    s = s.lower()
    s = re.sub(r'[^a-z0-9]+', '-', s).strip('-')
    return s[:64].strip('-') or 'clip'

# Starter id -> (source file stem, clip name or None, path hint or None).
# Dance/walk/talk/think/sit use the Quaternius GLB originals: FK-verified
# natural arms, where the VRMA conversions had zombie straight-out arms
# (walk hand y 1.09 -> 0.71, talk 1.24 -> 0.84, dance step 19.6 -> 10.6).
STARTERS = {
    'idle': ('Standing-Idle', None, None),
    'wave': ('KayKit_Waving', None, None),
    'celebrate': ('KayKit_Cheering', None, None),
    'shy-sway': ('ACCAD_Female1_A02_Sway', None, None),
    'think': ('Idle_FoldArms_Loop', None, 'quaternius-ual2'),
    'pose': ('KayKit_Idle_B', None, None),
    'dance': ('Dance_Loop', None, 'quaternius-ual1'),
    'sit': ('Sitting_Idle_Loop', None, 'quaternius-ual1'),
    'walk': ('Walk_Loop', None, 'quaternius-ual1'),
    'talk': ('Idle_Talking_Loop', None, 'quaternius-ual1'),
    'look-around': ('ACCAD_Female1_A04_Look', None, None),
}

STARTER_WINDOWS = {'shy-sway': (3.0, 3.0), 'look-around': (1.0, 5.0)}

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--source', required=True, help='animation library root')
    ap.add_argument('--model', required=True, help='nyx-model.glb')
    ap.add_argument('--out', required=True, help='output dir (animations/ + header + report)')
    ap.add_argument('--starter-overrides', default='',
                    help='JSON file: starter id -> {file_stem, clip, arm_repair}')
    args = ap.parse_args()
    tgt = Target(args.model)
    overrides = {}
    if args.starter_overrides and os.path.exists(args.starter_overrides):
        overrides = json.load(open(args.starter_overrides))
    anim_dir = os.path.join(args.out, 'animations')
    os.makedirs(anim_dir, exist_ok=True)
    for old in os.listdir(anim_dir):
        os.remove(os.path.join(anim_dir, old))

    files = []
    for root, dirs, names in os.walk(args.source):
        dirs.sort()
        for name in sorted(names):
            if os.path.splitext(name)[1].lower() in ('.glb', '.vrma', '.bvh'):
                files.append(os.path.join(root, name))
    files.sort()
    print(f'{len(files)} animation files under {args.source}')
    print(f'target: {len(tgt.human)} humanoid bones, hips y={tgt.hips_rest_world[1]:.3f}')

    entries = []
    excluded = []
    file_hashes = {}
    clip_hashes = {}
    used_ids = {}
    starter_sources = {}  # (file stem, clip name) -> starter id
    for sid, (stem, clip, hint) in STARTERS.items():
        ov = overrides.get(sid, {})
        starter_sources[(ov.get('file_stem', stem), ov.get('clip', clip))] = sid
        if hint and 'path_hint' not in ov:
            overrides.setdefault(sid, {})['path_hint'] = hint

    # first pass: convert everything, keep rt for starter arm repair reference
    converted = []  # dicts with rt etc.
    for path in files:
        rel = os.path.relpath(path, args.source)
        data = open(path, 'rb').read()
        fh = hashlib.sha256(data).hexdigest()
        if fh in file_hashes:
            excluded.append({'file': rel, 'reason': f'exact duplicate of {file_hashes[fh]}'})
            continue
        file_hashes[fh] = rel
        ext = os.path.splitext(path)[1].lower()
        try:
            if ext == '.bvh':
                clips, n_anims = clips_from_bvh(path)
            else:
                clips, n_anims = clips_from_glb(path)
        except Exception as e:
            excluded.append({'file': rel, 'reason': f'unparseable: {e}'})
            continue
        if not clips:
            excluded.append({'file': rel, 'reason': 'no animation tracks'})
            continue
        stem = os.path.splitext(os.path.basename(path))[0]
        kept_any = False
        for clip in clips:
            # clip content hash (channels of mapped bones, rounded)
            h = hashlib.sha256()
            for (node, path_), (times, vals, interp) in sorted(clip.channels.items()):
                h.update(f'{node}:{path_}:{len(times)}:'.encode())
                for v in vals[::max(1, len(vals)//50)]:
                    h.update(struct.pack('<4f', *(list(v) + [0]*4)[:4]))
            ch = h.hexdigest()
            # only dedupe within same bone-name rig: include node names
            rig = hashlib.sha256(','.join(n['name'] for n in clip.nodes).encode()).hexdigest()[:8]
            key = (rig, ch)
            starter_id = starter_sources.get((stem, clip.name)) or \
                starter_sources.get((stem, None))
            if starter_id:
                hint = overrides.get(starter_id, {}).get('path_hint')
                if hint and hint not in rel:
                    starter_id = None
            if key in clip_hashes and not starter_id:
                excluded.append({'file': rel, 'clip': clip.name,
                                 'reason': f'duplicate clip of {clip_hashes[key]}'})
                continue
            clip_hashes.setdefault(key, f'{rel}#{clip.name}')
            try:
                window = STARTER_WINDOWS.get(starter_id) if starter_id else None
                if starter_id and overrides.get(starter_id, {}).get('window'):
                    window = tuple(overrides[starter_id]['window'])
                rt = retarget(clip, tgt, window=window, loop_hint='loop' in (rel + clip.name).lower())
            except Exception as e:
                excluded.append({'file': rel, 'clip': clip.name,
                                 'reason': f'retarget failed: {e}'})
                continue
            metrics = clip_metrics(rt, tgt)
            kind, cat, tags, loopable, intensity = classify(rel, clip.name, rt, metrics, tgt)
            if starter_id:
                cid = starter_id
                kind = 'animation'
                loopable = starter_id not in ('wave', 'celebrate')
                intensity = {'idle': 0, 'talk': 0, 'think': 0, 'shy-sway': 0,
                             'look-around': 0, 'sit': 0, 'wave': 1, 'pose': 1}.get(starter_id, 2)
                cat = {'idle': 'idle', 'wave': 'wave', 'celebrate': 'celebrate',
                       'shy-sway': 'shy', 'think': 'think', 'pose': 'gesture',
                       'dance': 'dance', 'sit': 'sit', 'walk': 'walk',
                       'talk': 'talk', 'look-around': 'look'}[starter_id]
            else:
                base = slugify(stem)
                if len(clips) > 1 and clip.name:
                    base = slugify(stem + '-' + clip.name) \
                        if slugify(clip.name) not in base else base
                cid = base
                if cid in used_ids:
                    parent = slugify(os.path.basename(os.path.dirname(rel)))
                    cid = f'{parent}-{base}' if parent else base
                if cid in used_ids:
                    cid = f'{base}-{hashlib.sha256((rel+clip.name).encode()).hexdigest()[:6]}'
            used_ids[cid] = rel
            converted.append({
                'id': cid, 'name': clip.name or stem, 'kind': kind, 'category': cat,
                'tags': tags, 'loop': loopable, 'intensity': intensity,
                'duration': round(rt.duration, 3), 'source': rel,
                'starter': bool(starter_id), 'rt': rt, 'metrics': metrics,
                'bones': len(rt.tracks),
            })
            kept_any = True
        if not kept_any and not any(e['file'] == rel for e in excluded):
            excluded.append({'file': rel, 'reason': 'no usable clips'})

    # Arm-naturalness repair. Many source VRMA clips were pre-retargeted
    # onto this skeleton with an IK pass that left both arms stuck straight
    # out front at shoulder/head height (Zach: shy-sway, look-around, walk
    # "T-pose arms"). FK-verified detection: calm-category animation whose
    # median hand height is above the chest and well in front of the body.
    # Repair replaces the arm chain with the natural idle reference arms
    # (talk adds a gentle gesture oscillation, walk/run a leg-phase swing).
    # Poses and intentional arm-up categories (dance/wave/celebrate/combat/
    # exercise/gesture/emotion) are never touched.
    by_id = {c['id']: c for c in converted}
    repairs = []
    REPAIR_CATS = {'idle', 'talk', 'shy', 'look', 'walk', 'run', 'sit', 'lie',
                   'think', 'other', 'locomotion'}
    if 'idle' in by_id:
        idle_rt = by_id['idle']['rt']
        for c in converted:
            if c['kind'] != 'animation' or c['category'] not in REPAIR_CATS:
                continue
            if c['id'] == 'idle':
                continue
            ov = overrides.get(c['id'], {})
            if ov.get('arm_repair') == 'none':
                continue
            before = {k: c['metrics'][k] for k in ('hand_y_med', 'hand_z_med', 'hand_x_med')}
            zombie = (before['hand_y_med'] > 0.98 and before['hand_z_med'] > 0.18) or before['hand_y_med'] > 1.08
            starter_forced = c['id'] in ('shy-sway', 'look-around', 'walk')
            if not zombie and not starter_forced:
                continue
            if starter_forced and before['hand_y_med'] < 0.95:
                continue
            rt = c['rt']
            arm_bones = [b for b in rt.desired[0]
                         if any(s in b for s in ('Shoulder', 'UpperArm', 'LowerArm', 'Hand',
                                                 'Thumb', 'Index', 'Middle', 'Ring', 'Little'))]
            pos = c['metrics']['positions']
            leg_z = [p.get('leftFoot', (0, 0, 0))[2] - p.get('rightFoot', (0, 0, 0))[2]
                     for p in pos]
            for fi, frame in enumerate(rt.desired):
                t = rt.times[fi]
                idle_frame = idle_rt.desired[min(len(idle_rt.desired)-1,
                                                 int(t * FPS) % len(idle_rt.desired))]
                swing = 0.0
                if c['category'] in ('walk', 'run'):
                    swing = max(-1.0, min(1.0, leg_z[fi] * 2.2)) * 0.38
                elif c['category'] == 'talk':
                    swing = math.sin(t * 2.4) * 0.16
                for bone in arm_bones:
                    if bone not in idle_frame:
                        continue
                    q = idle_frame[bone]
                    if swing and 'UpperArm' in bone:
                        s_ = swing if bone.startswith('left') else -swing
                        q = qnorm(qmul(axis_angle((1, 0, 0), s_), q))
                    elif swing and ('LowerArm' in bone or 'Hand' in bone):
                        s_ = (swing if bone.startswith('left') else -swing) * 0.7
                        q = qnorm(qmul(axis_angle((1, 0, 0), s_), q))
                    frame[bone] = q
            new_tracks = {}
            for fi, frame in enumerate(rt.desired):
                Wd = {}
                for tn in tgt.topo:
                    if tn in rt.mapped:
                        Wd[tn] = frame[rt.mapped[tn][0]]
                    elif tn in tgt.parent and tgt.parent[tn] in Wd:
                        rel = qmul(qinv(tgt.restW[tgt.parent[tn]]), tgt.restW[tn])
                        Wd[tn] = qnorm(qmul(Wd[tgt.parent[tn]], rel))
                    else:
                        Wd[tn] = tgt.restW[tn]
                for tn in rt.mapped:
                    bone = rt.mapped[tn][0]
                    if bone not in arm_bones:
                        continue
                    pw = Wd[tgt.parent[tn]] if tn in tgt.parent else (0, 0, 0, 1)
                    local = qnorm(qmul(qinv(pw), Wd[tn]))
                    prev = new_tracks.setdefault(tn, [])
                    if prev and sum(a*b for a, b in zip(local, prev[-1])) < 0:
                        local = tuple(-x for x in local)
                    prev.append(local)
            rt.tracks.update(new_tracks)
            c['metrics'] = clip_metrics(rt, tgt)
            after = {k: c['metrics'][k] for k in ('hand_y_med', 'hand_z_med', 'hand_x_med')}
            repairs.append({'id': c['id'], 'category': c['category'],
                            'action': 'arms from idle reference'
                            + (' + leg-phase swing' if c['category'] in ('walk', 'run')
                               else ' + talk gesture' if c['category'] == 'talk' else ''),
                            'before': before, 'after': after})

    # representatives per category (brain shortlist + LT/RT cycle)
    by_cat = defaultdict(list)
    for c in converted:
        if c['kind'] == 'animation':
            by_cat[c['category']].append(c)
    for cat, lst in by_cat.items():
        lst.sort(key=lambda c: (not c['starter'], not c['loop'],
                                abs(c['duration']-3.0), c['id']))
        for c in lst[:3]:
            c['rep'] = True
    for c in converted:
        c.setdefault('rep', False)

    total_bytes = 0
    for c in sorted(converted, key=lambda c: (c['category'], c['id'])):
        out_path = os.path.join(anim_dir, c['id'] + '.glb')
        size = write_clip_glb(out_path, c['id'], c['rt'], tgt)
        total_bytes += size
        m = c['metrics']
        entries.append({
            'id': c['id'], 'name': c['name'], 'kind': c['kind'],
            'category': c['category'], 'tags': c['tags'], 'loop': c['loop'],
            'duration': c['duration'], 'source': c['source'],
            'file': c['id'] + '.glb', 'bytes': size,
            'intensity': c['intensity'], 'rep': c['rep'], 'starter': c['starter'],
            'bones': c['bones'],
            'hand_y_med': m['hand_y_med'], 'hand_z_med': m['hand_z_med'],
            'hips_y_med': m['hips_y_med'], 'max_step_deg': m['max_step_deg'],
            'seam_deg': m['seam_deg'],
        })
    catalog = {'version': 1, 'count': len(entries), 'clips': entries}
    with open(os.path.join(anim_dir, 'catalog.json'), 'w') as f:
        json.dump(catalog, f, separators=(',', ':'))
    # generated C++ header
    hdr = ['// Copyright (c) 2024 Gianluca Mazza',
           '// SPDX-License-Identifier: MIT',
           '//',
           '// GENERATED by scripts/convert-nyx-animations.py from Zach\'s',
           '// animation library; do not hand-edit. One row per bundled clip in',
           '// Assets/animations/ (catalog.json carries the same rows for the',
           '// renderer). Regenerate when the library changes.',
           '#pragma once',
           '',
           '#include <array>',
           '#include <cstdint>',
           '#include <string_view>',
           '',
           'namespace xllama {',
           '',
           'struct NyxBundledClip {',
           '    std::string_view id;',
           '    std::string_view category;',
           '    bool pose;      // static pose: hold, never a brain animation pick',
           '    bool loop;',
           '    std::uint8_t intensity; // 0 calm, 1 gesture, 2 big',
           '    bool rep;       // category representative (prompt shortlist)',
           '    bool starter;   // one of the original 11 baked names',
           '    std::uint32_t bytes;',
           '};',
           '',
           f'inline constexpr std::array<NyxBundledClip, {len(entries)}> kNyxBundledClips = {{{{']
    for e in sorted(entries, key=lambda e: e['id']):
        hdr.append('    {"%s", "%s", %s, %s, %d, %s, %s, %du},' % (
            e['id'], e['category'], 'true' if e['kind'] == 'pose' else 'false',
            'true' if e['loop'] else 'false', e['intensity'],
            'true' if e['rep'] else 'false', 'true' if e['starter'] else 'false',
            e['bytes']))
    hdr += ['}};', '', '} // namespace xllama', '']
    with open(os.path.join(args.out, 'nyx_animation_catalog.h'), 'w') as f:
        f.write('\n'.join(hdr))
    report = {
        'source_files': len(files),
        'included_clips': len(entries),
        'included_files': len(set(e['source'] for e in entries)),
        'excluded': excluded,
        'total_bytes': total_bytes,
        'categories': dict(Counter(e['category'] for e in entries)),
        'kinds': dict(Counter(e['kind'] for e in entries)),
        'loopable': sum(1 for e in entries if e['loop']),
        'arm_repairs': repairs,
        'starters': {e['id']: {k: e[k] for k in ('source', 'duration', 'hand_y_med',
                                                 'hand_z_med', 'max_step_deg', 'seam_deg')}
                     for e in entries if e['starter']},
        'max_step_overall_deg': max((e['max_step_deg'] for e in entries), default=0),
        'clips_max_step_over_45': [e['id'] for e in entries if e['max_step_deg'] > 45],
    }
    with open(os.path.join(args.out, 'report.json'), 'w') as f:
        json.dump(report, f, indent=1)
    print(json.dumps({k: report[k] for k in
                      ('source_files', 'included_clips', 'included_files',
                       'total_bytes', 'categories', 'kinds', 'loopable',
                       'max_step_overall_deg')}, indent=1))
    print('excluded:', len(excluded))
    for e in excluded:
        print('  EXCL', e)
    print('arm repairs:', json.dumps(repairs, indent=1))
    print('starters:', json.dumps(report['starters'], indent=1))

if __name__ == '__main__':
    main()
