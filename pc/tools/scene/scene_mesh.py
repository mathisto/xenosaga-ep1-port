"""Decodes a captured mesh block (SCN_ASSET_BLOCK: the 0x190-byte NmlModelBlock
header followed by its VIF stream) into vertices, skin references and triangles.

Phase 3 spike tooling. The VIF walk and the vertex formats are adapted from
lex.py in Xenosaga1PythonExtractor (https://github.com/JessiGodsibb/Xenosaga1PythonExtractor,
commit 0408ce09), which re-implements Lakuwu's xenotool notes. Its license:

    MIT License

    Copyright (c) 2026 Jessi Ray Godsibb

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

Differences from lex.py: the input is one block as the running game holds it
(the header copy, then the data at 0x190 rather than at header+dataOffset);
skin references stay as the engine's bone indices (1-based rows of the
layout's weightedMatrices, from the block's matrixIndices) instead of glTF
joints; numpy arrays out.
"""
import struct
import numpy as np

HDR = 0x190
VU_BONES = 0x2E0      # VU address of matrixIndices[1]'s matrix; [0] (the part) is at 0x2DC


class Mesh:
    __slots__ = ("pos", "uv", "col", "bones", "weights", "tris", "flags", "vfmt", "bone_table",
                 "indexed", "batches", "skipped", "warnings")


def decode_block(payload):
    h = payload[:HDR]
    data = payload[HDR:]
    m = Mesh()
    m.flags = struct.unpack_from("<I", h, 0x20)[0]
    m.bone_table = struct.unpack_from("<32H", h, 0x30)
    m.vfmt = h[0xC0] & 0xF0
    m.indexed = bool(m.flags & 0x10)
    m.batches = m.skipped = 0
    m.warnings = []
    wf = m.flags & 0x0F
    P, U, C, B, W, T = [], [], [], [], [], []
    nv = 0
    p, end = 0, len(data)
    blocks, count = [], 0

    def bone_of(vaddr):
        k = (vaddr - VU_BONES) // 4
        if vaddr == 0 or k < 0 or k + 1 >= 32:
            return 0
        return m.bone_table[k + 1]

    def emit(blocks, n):
        nonlocal nv
        one = len(blocks) == 1 and len(blocks[0][1]) >= n * 48
        if m.vfmt == 0x80 or (m.vfmt in (0x10, 0x30) and one):
            if len(blocks) == 1:
                b0 = blocks[0][1]
                pos, col, wgt = b0[:n * 32], b0[n * 32:n * 48], b0[n * 48:]
            else:
                pos, col = blocks[0][1], blocks[1][1]
                wgt = blocks[2][1] if len(blocks) > 2 else b""
            if len(pos) < n * 32 or len(col) < n * 16:
                raise ValueError("short vertex batch")
            xyzu = np.frombuffer(pos, "<f4", n * 4).reshape(n, 4)
            nnnv = np.frombuffer(pos, "<f4", n * 4, n * 16).reshape(n, 4)
            rgba = np.frombuffer(col, "<f4", n * 4).reshape(n, 4)
            uv = np.stack([xyzu[:, 3], nnnv[:, 3]], 1)
            cols = np.minimum(rgba / 128.0, 1.0)
        elif m.vfmt in (0x10, 0x30):
            if len(blocks) < 3:
                raise ValueError("format 0x10 with a single upload")
            pos, vb = blocks[0][1], blocks[1][1]
            xyzu = np.frombuffer(pos, "<f4", n * 4).reshape(n, 4)
            if len(vb) >= n * 16:
                vs = np.frombuffer(vb, "<f4", n * 4).reshape(n, 4)[:, 3]
            else:
                vs = np.frombuffer(vb, "<f4", n)
            uv = np.stack([xyzu[:, 3], vs], 1)
            cblk = next((b for _, b in blocks[2:] if len(b) >= n * 4), b"")
            cols = (np.minimum(np.frombuffer(cblk, "u1", n * 4).reshape(n, 4) / 128.0, 1.0)
                    if cblk else np.ones((n, 4)))
            wgt = blocks[2][1] if len(blocks) > 3 else b""
        else:
            raise ValueError(f"vertex format {m.vfmt:#x}")
        bones = np.zeros((n, 4), np.int32)
        weights = np.zeros((n, 4), np.float32)
        if wf == 1 and len(wgt) >= n * 32:
            ids = np.frombuffer(wgt, "<u4", n * 4).reshape(n, 4)
            weights = np.frombuffer(wgt, "<f4", n * 4, n * 16).reshape(n, 4).copy()
            bones = np.vectorize(bone_of)(ids)
        elif wf == 3 and len(wgt) >= n * 16:
            ids = np.frombuffer(wgt, "<u4", n * 4).reshape(n, 4)
            bones = np.vectorize(bone_of)(ids)
            weights = (ids != 0).astype(np.float32)
        elif wf == 5 and len(wgt) >= n * 16:
            q = np.frombuffer(wgt, "<u4", n * 4).reshape(n, 4)
            bones[:, 0] = [bone_of(int(v)) for v in q[:, 0]]
            bones[:, 1] = [bone_of(int(v)) for v in q[:, 1]]
            weights[:, :2] = q[:, 2:4].copy().view("<f4")
        P.append(xyzu[:, :3].astype(np.float32))
        U.append(uv)
        C.append(cols)
        B.append(np.asarray(bones, np.int32).reshape(n, 4))
        W.append(weights)
        for v in range(n - 2):
            a, b, c = v, v + 1, v + 2
            if v & 1:
                b, c = c, b
            T.append((nv + a, nv + b, nv + c))
        nv += n
        m.batches += 1

    try:
        while p + 4 <= end:
            imm, num, cmd = struct.unpack_from("<HBB", data, p)
            p += 4
            cmd &= 0x7F       # the interrupt bit
            if cmd in (0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x10, 0x11, 0x13):
                continue      # NOP, STCYCL, OFFSET, BASE, ITOP, STMOD, FLUSHE, FLUSH, FLUSHA
            if cmd == 0x20:   # STMASK
                p += 4
                continue
            if cmd in (0x30, 0x31):   # STROW, STCOL
                p += 16
                continue
            if cmd in (0x14, 0x15, 0x17):   # MSCAL, MSCALF, MSCNT: run the batch
                if blocks and count and blocks[0][0] == 0:
                    emit(blocks, count)
                elif blocks:
                    m.skipped += 1
                blocks, count = [], 0
                continue
            if 0x60 <= cmd < 0x80:
                utype = cmd & 0xF
                comps, cbytes = (utype >> 2) + 1, (4, 2, 1, 0)[utype & 3]
                if cbytes == 0:
                    raise ValueError(f"bad unpack type {utype:#x}")
                vaddr = imm & 0x3FF
                if num == 0:
                    num = 256
                if vaddr == 0:
                    hdr = data[p:p + 16]
                    p += 16
                    num -= 1
                    if hdr[5] == 0x40:      # material block
                        p += num * comps * cbytes
                        continue
                    if hdr[5] != 0:
                        raise ValueError(f"block header tag {hdr[5]:#x}")
                    count = hdr[0]
                size = (num * comps * cbytes + 3) & ~3
                blocks.append((vaddr, data[p:p + size]))
                p += size
                continue
            raise ValueError(f"VIF command {cmd:#x} at {p - 4:#x}")
    except (ValueError, struct.error) as e:
        m.warnings.append(str(e))
    if P:
        m.pos, m.uv, m.col = np.concatenate(P), np.concatenate(U), np.concatenate(C)
        m.bones, m.weights = np.concatenate(B), np.concatenate(W)
    else:
        m.pos = np.zeros((0, 3), np.float32)
        m.uv, m.col = np.zeros((0, 2)), np.zeros((0, 4))
        m.bones, m.weights = np.zeros((0, 4), np.int32), np.zeros((0, 4), np.float32)
    m.tris = np.array(T, np.int32).reshape(-1, 3)
    return m
