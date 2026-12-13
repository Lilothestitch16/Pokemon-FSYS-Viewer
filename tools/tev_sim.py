#!/usr/bin/env python3
"""GX TEV simulator: decodes the MDL0 material/shader registers of a BRRES and
runs them on test vectors written by `fsysview brawl --tev-test`, comparing
the result with fsysview's reference evaluation of the decompiled program.

usage: tev_sim.py file.brres vectors.json
"""
import json
import struct
import sys

sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
import brres_check as bc  # noqa: E402


def bp_list(d, start, end):
    """Collect BP writes (reg -> list of values) from a display list region."""
    out = []
    o = start
    while o < end:
        if d[o] == 0x61:
            out.append((d[o + 1], int.from_bytes(d[o + 2:o + 5], "big")))
            o += 5
        elif d[o] == 0x10:
            n = struct.unpack_from(">H", d, o + 1)[0]
            o += 5 + 4 * (n + 1)
        else:
            o += 1
    return out


def s11(v):
    v &= 0x7FF
    return v - 0x800 if v & 0x400 else v


def material_state(d, mo):
    dl = mo + bc.u32(d, mo + 0x38)
    regs = bp_list(d, dl, dl + 0xE0)
    konst = [[0.0] * 4 for _ in range(4)]
    creg = [[0.0] * 4 for _ in range(4)]
    for reg, v in regs:
        if 0xE0 <= reg <= 0xE7:
            i = (reg - 0xE0) // 2
            hi = reg & 1
            a, b = (v >> 12) & 0x7FF, v & 0x7FF
            tgt = konst if v & 0x800000 else creg
            conv = (lambda x: (x & 0xFF) / 255.0) if tgt is konst else (lambda x: s11(x) / 255.0)
            if hi: tgt[i][1], tgt[i][2] = conv(a), conv(b)
            else: tgt[i][3], tgt[i][0] = conv(a), conv(b)
    return konst, creg


def shader_stages(d, so, n):
    stages = []
    for st in range(n):
        g = so + 0x80 + (st // 2) * 0x30
        regs = dict(bp_list(d, g, g + 0x30))
        ksel = regs[0xF6 + st // 2]
        tref = regs[0x28 + st // 2] >> (12 if st & 1 else 0)
        stages.append(dict(
            kc=(ksel >> (14 if st & 1 else 4)) & 0x1F, ka=(ksel >> (19 if st & 1 else 9)) & 0x1F,
            texmap=tref & 7, texcoord=(tref >> 3) & 7, tex_en=(tref >> 6) & 1, chan=(tref >> 7) & 7,
            cenv=regs[0xC0 + 2 * st], aenv=regs[0xC1 + 2 * st]))
    return stages


KFRAC = [1, 7 / 8, 6 / 8, 5 / 8, 4 / 8, 3 / 8, 2 / 8, 1 / 8]


def konst_val(sel, konst, alpha):
    if sel < 8: return [KFRAC[sel]] * 4
    if 0x0C <= sel <= 0x0F and not alpha: return konst[sel - 0x0C]
    if 0x10 <= sel <= 0x1F:
        reg, ch = (sel - 0x10) % 4, (sel - 0x10) // 4
        return [konst[reg][ch]] * 4
    raise ValueError(f"bad konst sel {sel:#x}")


def run(stages, konst, creg, case):
    R = [list(creg[0]), list(creg[0]), list(creg[1]), list(creg[2])]  # PREV, C0..C2
    R[0] = [0.0] * 4
    R[1], R[2], R[3] = list(creg[0]), list(creg[1]), list(creg[2])
    for s in stages:
        tex = case["tex"][s["texmap"]] if s["tex_en"] and s["texmap"] < len(case["tex"]) else [1, 1, 1, 1]
        ras = case["ras0"] if s["chan"] == 0 else case["ras1"] if s["chan"] == 1 else [0, 0, 0, 0]
        kc, ka = konst_val(s["kc"], konst, False), konst_val(s["ka"], konst, True)

        def cin(i):
            if i < 8:
                r = R[i // 2]
                return list(r[:3]) if i % 2 == 0 else [r[3]] * 3
            return {8: tex[:3], 9: [tex[3]] * 3, 10: ras[:3], 11: [ras[3]] * 3, 12: [1] * 3, 13: [.5] * 3,
                    14: kc[:3], 15: [0] * 3}[i]

        def ain(i):
            return {0: R[0][3], 1: R[1][3], 2: R[2][3], 3: R[3][3], 4: tex[3], 5: ras[3], 6: ka[3], 7: 0}[i]

        def combine(a, b, c, d, env, a0, b0):
            bias, sub, clamp, scale, dest = (env >> 16) & 3, (env >> 18) & 1, (env >> 19) & 1, (env >> 20) & 3, (env >> 22) & 3
            if bias == 3:
                op = 8 + scale * 2 + sub
                cond = {8: a0 > b0, 9: abs(a0 - b0) < 0.002}.get(op)
                if cond is None: cond = a > b if op in (14,) else abs(a - b) < 0.002
                r = d + (c if cond else 0)
            else:
                r = a * (1 - c) + b * c
                r = d - r if sub else d + r
                r += {0: 0, 1: .5, 2: -.5}[bias]
                r *= {0: 1, 1: 2, 2: 4, 3: .5}[scale]
            r = min(max(r, 0.0), 1.0) if clamp else min(max(r, -1024 / 255), 1023 / 255)
            return r, dest

        ce, ae = s["cenv"], s["aenv"]
        A, B, C, D = cin((ce >> 12) & 15), cin((ce >> 8) & 15), cin((ce >> 4) & 15), cin(ce & 15)
        out = []
        for k in range(3):
            r, cd = combine(A[k], B[k], C[k], D[k], ce, A[0], B[0])
            out.append(r)
        a_ = [ain((ae >> sh) & 7) for sh in (13, 10, 7, 4)]
        ra, ad = combine(*a_, ae, a_[0], a_[1])
        R[cd][:3] = out
        R[ad][3] = ra
    return R[0]


def main():
    d = open(sys.argv[1], "rb").read()
    vec = {m["name"]: m["cases"] for m in json.load(open(sys.argv[2]))}
    root = bc.u16(d, 0xC)
    folders = bc.group(d, root + 8)
    mdl = list(bc.group(d, folders["3DModels(NW4R)"]).values())[0]
    G6 = bc.group(d, mdl + bc.s32(d, mdl + 0x10 + 6 * 4))
    worst, bad = 0, []
    for name, mo in G6.items():
        n = d[mo + 0x16]
        so = mo + bc.s32(d, mo + 0x28)
        konst, creg = material_state(d, mo)
        st = shader_stages(d, so, n)
        mw = 0
        for case in vec[name]:
            out = run(st, konst, creg, case)
            e = max(abs(out[k] - case["out"][k]) for k in range(4))
            mw = max(mw, e)
        worst = max(worst, mw)
        if mw > 3 / 255: bad.append((name, mw, n))
    print(f"{sys.argv[1]}: {len(G6)} shaders simulated, worst error {worst*255:.2f}/255")
    for b in bad: print(f"   MISMATCH {b[0]}: {b[1]*255:.1f}/255 ({b[2]} stages)")
    if bc.ERR: print("  parse errors:", bc.ERR[:5])
    sys.exit(1 if bad else 0)


if __name__ == "__main__" and not (len(sys.argv) > 3 and sys.argv[3] == "--anim"):
    main()


# ------------------------------------------------------------- animation checks
def anim_check(path, anim_json):
    """SRT0: Maya(SRT0(frame)) * M0 must equal the animated texture matrix.
    CLR0: the TEV registers with CLR0 applied must reproduce the animated shader output."""
    d = open(path, 'rb').read()
    root = bc.u16(d, 0xC)
    folders = bc.group(d, root + 8)
    mdl = list(bc.group(d, folders["3DModels(NW4R)"]).values())[0]
    G6 = bc.group(d, mdl + bc.s32(d, mdl + 0x10 + 6 * 4))
    srt = {n: bc.parse_srt0(d, o, n) for n, o in bc.group(d, folders["AnmTexSrt(NW4R)"]).items()} if "AnmTexSrt(NW4R)" in folders else {}
    clr = {n: bc.parse_clr0(d, o, n) for n, o in bc.group(d, folders["AnmClr(NW4R)"]).items()} if "AnmClr(NW4R)" in folders else {}
    worst_srt = worst_clr = 0.0
    nsrt = nclr = 0
    bad = []
    for rec in json.load(open(anim_json)):
        an, f = rec["anim"], rec["frame"]
        for t in rec["srt"]:
            vals = srt[an]["entries"][t["mat"]][t["ref"]]
            v = [bc.eval_comp(vals[k], f) for k in range(5)]
            A = maya_srt_mat(*v)
            M0 = t["M0"]
            comp = [A[0] * M0[0] + A[1] * M0[3], A[0] * M0[1] + A[1] * M0[4], A[0] * M0[2] + A[1] * M0[5] + A[2],
                    A[3] * M0[0] + A[4] * M0[3], A[3] * M0[1] + A[4] * M0[4], A[3] * M0[2] + A[4] * M0[5] + A[5]]
            e = max(abs(comp[k] - t["M"][k]) for k in range(6))
            worst_srt = max(worst_srt, e); nsrt += 1
            if e > 1e-3: bad.append(f"SRT0 {an} {t['mat']} ref {t['ref']} frame {f}: error {e:.4f}")
        for mrec in rec["clr"]:
            mo = G6[mrec["name"]]
            konst, creg = material_state(d, mo)
            ent = clr.get(an, {"entries": {}})["entries"].get(mrec["name"], {})
            for tgt, (mask, cols) in ent.items():
                col = cols[0] if len(cols) == 1 else cols[min(f, len(cols) - 1)]
                regs = {4: creg[0], 5: creg[1], 6: creg[2], 7: konst[0], 8: konst[1], 9: konst[2], 10: konst[3]}
                if tgt not in regs: continue
                r = regs[tgt]
                for k in range(4):
                    sh = 24 - 8 * k
                    if (mask >> sh) & 0xFF != 0xFF: r[k] = ((col >> sh) & 0xFF) / 255.0
            n = d[mo + 0x16]
            st = shader_stages(d, mo + bc.s32(d, mo + 0x28), n)
            for case in mrec["cases"]:
                out = run(st, konst, creg, case)
                e = max(abs(out[k] - case["out"][k]) for k in range(4))
                worst_clr = max(worst_clr, e); nclr += 1
                if e > 3 / 255: bad.append(f"CLR0 {an} {mrec['name']} frame {f}: error {e*255:.1f}/255")
    print(f"  animated: {nsrt} SRT0 samples, worst matrix error {worst_srt:.2e}; {nclr} shader cases under CLR0, worst {worst_clr*255:.2f}/255")
    for b_ in bad[:10]: print("   MISMATCH", b_)
    return not bad


def maya_srt_mat(sx, sy, r, tx, ty):
    import math
    c, s_ = math.cos(math.radians(r)), math.sin(math.radians(r))
    sn, cs = 0.5 * s_ - 0.5, -0.5 * c
    return [sx * c, sx * s_, sx * (cs - sn - tx), -sy * s_, sy * c, sy * (cs + sn + ty) + 1.0]


if __name__ == "__main__" and len(sys.argv) > 3 and sys.argv[3] == "--anim":
    sys.exit(0 if anim_check(sys.argv[1], sys.argv[4]) else 1)
