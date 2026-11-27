#!/usr/bin/env python3
"""Generates tests/data/ui_scene_golden.tsv by running the `Runtime.exe` machine code of the UI 3D scene hooks:
`DrawSetekSceneSprite` (0x49df30), `DrawAnneauSceneSprite` (0x49dee0), `DrawImagerSceneSprite` (0x49df80) (hence
`CalculateCameraFitDistance` (0x478de0), `BuildTimerAngleMatrix` (0x478ec0), `BuildRotationMatrix` (0x441eb0),
`QueueUiElementSprite` (0x478360)), `DrawAnimationScenePreview` (0x4779c0), `DrawActiveScenePreview` (0x477ad0),
`DrawActiveSceneSprite` (0x4782b0) and type 2 of `RenderUiElementByType` (0x4780a0), with the real
`QueueSceneLayerCommand` (0x428900) (refusals: priority, pool counters, null scene). Only `InsertRenderCommand`
(0x4284b0) is hooked, to read the 0x54-byte record the command just wrote.

Hooks as in `gen_ui_screens_golden.py` (real `GetTimerSlot`: timer 4 holds the angle). `ResolveActiveObjectRecord`
(0x42b2c0) returns the chosen slot. `GetSceneRecordAt` (0x41cff0) records are the `.data` table at 0x4e7ea0, stride 0x60
(+0 scene, +4 node). Synthetic nodes: `*node` = object (+0x24 position, +0x5c / +0x68 box), +0x38 the matrix that
`BuildRotationMatrix` writes. The output holds the single queued record in clear (priority, {x, y, width, height}
rectangle, scene, the eight camera words the renderer reads, flags) and the node's final matrix (unwritten camera words
are uninitialized stack, never compared). `tests/test_ui_scene.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_scene_golden.py --game-dir <install>
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
import gen_ui_text_golden as ut  # noqa: E402
import gen_ui_draw_golden as dg  # noqa: E402
import gen_ui_objects_golden as og  # noqa: E402
import gen_ui_screens_golden as sg  # noqa: E402
import gen_text_layout_golden as tl  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

INSERT = 0x4284B0
RESOLVE = 0x42B2C0
RECORDS = 0x4E7EA0
ACTIVE_SCENE = 0x93076C
GAME_CAMERA = 0x90E120
ANIMATION_FLOAT = 0x6A48E4
G = {"render_count": 0x4E97B4, "render_pool": 0x4E97A8, "sprite_count": 0x4E97F8, "sprite_pool": 0x4E979C}
# (function, element, scene, node) of the three spinning Sneak objects.
SPRITES = [(0x49DF30, 0x4DE338, 0x670BF8, 0x670BFC), (0x49DEE0, 0x4DE380, 0x670C58, 0x670C5C), (0x49DF80, 0x4DE3C8, 0x670CC0, 0x670CC4)]
ANIMATION_ELEMENTS = [0x4DE8A0]  # the other element citing the hook (0x4cef30) is reached by no page of the tables
PREVIEW_ELEMENT = 0x4E3900
ACTIVE_ELEMENT = 0x4DEA28
TYPE_ELEMENTS = [0x4DE710, 0x4E57E0]
NODE_BASE = 0x7C100000
OBJECT_BASE = 0x7C110000
SCREENS = [(1280, 720), (640, 480), (960, 720), (800, 600), (320, 240)]


def sx(v):
    return Machine.sign(v, 32)


def f32(v):
    return struct.unpack("<I", struct.pack("<f", v))[0]


def float_of(bits):
    return struct.unpack("<f", struct.pack("<I", bits))[0]


class Cases:
    def __init__(self, pe, game_dir):
        self.pe = pe
        self.game_dir = game_dir
        self.rng = Lcg(14102029)

    def real(self, lo, hi):
        """A 32-bit float drawn in [lo, hi] (1/16 steps)."""
        return float_of(f32(lo + (self.rng.next() % int((hi - lo) * 16 + 1)) / 16.0))


def hexes(words):
    return ",".join("%08x" % (w & 0xFFFFFFFF) for w in words) if words else "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_scene_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    texts = {"Sneak": open(os.path.join(iam, names["sneak"]), "rb").read(), "Multip": open(os.path.join(iam, names["multip"]), "rb").read()}
    cases = Cases(pe, args.game_dir)
    rng = cases.rng
    rows = []

    def common():
        w, h = SCREENS[rng.next() % len(SCREENS)]
        return w, h, (0, 77, 200, 255)[rng.next() % 4], (rng.next() % 700) - 30, (rng.next() % 520) - 20

    def setup(m, w, h, timer2, page_x, page_y, screen_text, angle):
        m.write(tl.G_RES, w | (h << 16), 4)
        m.write(dg.TIMER_BASE + 1 * 0x28 + 0x18, rng.next() & 1, 4)
        m.write(dg.TIMER_BASE + 2 * 0x28 + 0x18, timer2, 4)
        m.write(dg.TIMER_BASE + 4 * 0x28 + 0x18, angle, 4)  # timer 4: the angle, in degrees
        m.write(ut.G_MAXW, 0, 4)
        data = texts[screen_text]
        m.load(ut.TEXTOBJ, data)
        m.write(ut.INSTANCE + 0x1C, 0x4DEEB8, 4)
        m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
        m.write(ut.INSTANCE + 0x34, len(data), 4)
        m.write(ut.PAGE + 0x54, page_x & 0xFFFF, 2)
        m.write(ut.PAGE + 0x56, page_y & 0xFFFF, 2)

    def make_node(m, index):
        """A synthetic node: `*node` = object (position, box), node + 0x38 = matrix (primed with a pattern). Returns (node address, parameters for the C++ side)."""
        node = NODE_BASE + index * 0x100
        obj = OBJECT_BASE + index * 0x100
        m.write(node, obj, 4)
        position = [cases.real(-400, 400) for _ in range(3)]
        low = [cases.real(-300, 300) for _ in range(3)]
        size = [cases.real(0, 500) if rng.next() % 5 else 0.0 for _ in range(3)]
        if rng.next() % 6 == 0:
            size[rng.next() % 3] = cases.real(-30, 0)  # an inverted box
        high = [float_of(f32(low[k] + size[k])) for k in range(3)]
        for k in range(3):
            m.write(obj + 0x24 + 4 * k, f32(position[k]), 4)
            m.write(obj + 0x5C + 4 * k, f32(low[k]), 4)
            m.write(obj + 0x68 + 4 * k, f32(high[k]), 4)
        for k in range(9):
            m.write(node + 0x38 + 4 * k, 0x3F000000 + k, 4)  # 0.5 then neighbouring values: a pattern nothing else writes
        return node, [f32(v) for v in position + low + high]

    def fresh(w, h, timer2, page_x, page_y, screen_text, angle, events, calls):
        m = sg.build(pe, args.game_dir, calls, {"width": w, "height": h, "windowed": False}, events)
        setup(m, w, h, timer2, page_x, page_y, screen_text, angle)

        def insert(mc):
            mc.eip = mc.pop()
            base = mc.reg["esp"]
            fn, rec, prio = mc.read(base, 4), mc.read(base + 4, 4), sx(mc.read(base + 8, 4))
            if fn != 0x4812E0:
                events.append(b"?")
                return
            words = [mc.read(rec + 4 * i, 4) for i in range(0x54 // 4)]
            events.append(struct.pack("<ci", b"S", prio) + struct.pack("<%dI" % len(words), *words))
            mc.reg["eax"] = 1

        m.hooks[INSERT] = insert
        return m

    def pools(m):
        """List counters: mostly empty, sometimes full (the command is then refused)."""
        render = ([0] * 8 + [0x12FD, 0x12FE])[rng.next() % 10]
        sprites = ([0] * 6 + [5, 15, 16])[rng.next() % 9]
        m.write(G["render_count"], render, 4)
        m.write(G["render_pool"], 0x7C200000, 4)  # pools are allocated (the port has no allocation failure)
        m.write(G["sprite_count"], sprites, 4)
        m.write(G["sprite_pool"], 0x7C300000, 4)
        return render, sprites

    def set_element(m, element):
        """The element display block (+0 x, +2 y, +4 width, +6 height, +0xB layer): as is, or a variant."""
        variant = rng.next() % 4
        if variant:
            m.write(element + 0, (rng.next() % 600) & 0xFFFF, 2)
            m.write(element + 2, (rng.next() % 440) & 0xFFFF, 2)
            m.write(element + 4, (rng.next() % 500 + 1) & 0xFFFF, 2)
            m.write(element + 6, (rng.next() % 400 + 1) & 0xFFFF, 2)
        original = m.read(element + 0x0B, 1)
        layer = ([original] * 7 + [0x10, 0x11, 0x20, 1])[rng.next() % 11]
        m.write(element + 0x0B, layer, 1)
        return [sx(Machine.sign(m.read(element + o, 2), 16)) for o in (0, 2, 4, 6)] + [layer]

    def decode(events, m, node, camera=True):
        queued = [e for e in events if e[:1] == b"S"]
        assert len(queued) <= 1 and not [e for e in events if e[:1] == b"?"]
        if queued:
            e = queued[0]
            prio = struct.unpack_from("<i", e, 1)[0]
            words = struct.unpack_from("<21I", e, 5)
            # 0..5: rectangle; 6: scene; 7..19: camera (13 words); 20: flags (+0x50)
            q = "%d,%d,%d,%d,%d,%08x,%s,%08x" % (prio, sx(words[0]), sx(words[1]), sx(words[3]), sx(words[4]), words[6], hexes(words[7 + 5:7 + 13]) if camera else "-", words[20])
        else:
            q = "-"
        matrix = [m.read(node + 0x38 + 4 * k, 4) for k in range(9)] if node else None
        if matrix is not None and matrix == [0x3F000000 + k for k in range(9)]:
            matrix = None
        return q, hexes(matrix)

    # --- the three spinning Sneak objects ---------------------------------------------------
    for n in range(240):
        fn, element, scene_addr, node_addr = SPRITES[n % 3]
        w, h, timer2, page_x, page_y = common()
        angle = rng.next() % 360
        calls, events = [], []
        m = fresh(w, h, timer2, page_x, page_y, "Sneak", angle, events, calls)
        render, sprites = pools(m)
        shape = set_element(m, element)
        scene = ([0x7C400000 + n * 0x100] * 6 + [0])[rng.next() % 7]
        with_node = rng.next() % 9 != 0
        node, info = make_node(m, 0) if with_node else (0, [0] * 9)
        m.write(scene_addr, scene, 4)
        m.write(node_addr, node, 4)
        m.run(fn, [ut.INSTANCE, ut.PAGE, element])
        q, matrix = decode(events, m, node, with_node)
        rows.append("\t".join(map(str, ["sprite", n, "%x" % fn, "%x" % element, w, h, timer2, page_x, page_y, angle, render, sprites, ",".join(map(str, shape)), "%x" % scene, int(with_node), hexes(info) if with_node else "-", q, matrix])))

    # --- the animated preview (the player character) ----------------------------------------
    for n in range(160):
        element = ANIMATION_ELEMENTS[0]
        w, h, timer2, page_x, page_y = common()
        angle = rng.next() % 360
        calls, events = [], []
        m = fresh(w, h, timer2, page_x, page_y, "Sneak", angle, events, calls)
        render, sprites = pools(m)
        shape = set_element(m, element)
        scene = ([0x7C500000 + n * 0x100] * 6 + [0])[rng.next() % 7]
        with_node = rng.next() % 6 != 0
        node, info = make_node(m, 1) if with_node else (0, [0] * 9)
        m.write(0x6A4740, scene, 4)
        m.write(0x6A4748, node, 4)
        m.write(ANIMATION_FLOAT, 0xFFFFFFFF, 4)
        m.run(0x4779C0, [ut.INSTANCE, ut.PAGE, element])
        q, matrix = decode(events, m, node, with_node)
        rows.append("\t".join(map(str, ["animation", n, "4779c0", "%x" % element, w, h, timer2, page_x, page_y, angle, render, sprites, ",".join(map(str, shape)), "%x" % scene, int(with_node), hexes(info) if with_node else "-", q, matrix, "%08x" % m.read(ANIMATION_FLOAT, 4)])))

    # --- the active object preview (DrawActiveScenePreview) and type 2 of RenderUiElementByType ------
    for kind, fn, pool, count in (("preview", 0x477AD0, [PREVIEW_ELEMENT], 200), ("bytype3d", 0x4780A0, TYPE_ELEMENTS, 260)):
        for n in range(count):
            element = pool[rng.next() % len(pool)]
            w, h, timer2, page_x, page_y = common()
            angle = rng.next() % 360
            calls, events = [], []
            m = fresh(w, h, timer2, page_x, page_y, "Multip" if element == 0x4E57E0 else "Sneak", angle, events, calls)
            render, sprites = pools(m)
            shape = set_element(m, element)
            slot = [-1, 0, 1, 7, 47][rng.next() % 5]
            scene = ([0x7C600000 + n * 0x100] * 6 + [0])[rng.next() % 7]
            with_node = rng.next() % 6 != 0
            node, info = make_node(m, 2) if with_node else (0, [0] * 9)
            if slot >= 0:
                m.write(RECORDS + slot * 0x60, scene, 4)
                m.write(RECORDS + slot * 0x60 + 4, node, 4)

            def resolve(mc, slot=slot):
                mc.eip = mc.pop()
                mc.reg["eax"] = slot & 0xFFFFFFFF

            m.hooks[RESOLVE] = resolve
            list_index = rng.next() % 12
            if kind == "preview":
                m.write(element + 0x3C, list_index, 4)
                m.run(fn, [ut.INSTANCE, ut.PAGE, element])
                tail = ["-"]
            else:
                # The object list: entry `list_index` is a type-2 object (model: neither 0xF nor 0x10).
                lst = [0, 1, 2, 3][rng.next() % 4]
                entries = [(b"X", [2, 5, 0xE, 0, 0x11][rng.next() % 5], 0, 0, 0) for _ in range(12)]
                sg_install(m, lst, entries)
                m.write(element + 0x3C, list_index, 4)
                desc = b"[alpha beta] [gamma delta kay'l]"
                m.load(sg.DESCRIPTION, desc + b"\0")
                m.write(element + 0x1E, 0xFFFF, 2)
                m.run(fn, [ut.INSTANCE, ut.PAGE, element])
                text = bytearray()
                for x, y, r, g, b, font, prio, t in calls:
                    if t:
                        text += struct.pack("<iiBBBxiI", x, y, r, g, b, font, prio) + t + b"\0"
                tail = ["%d" % lst, ",".join(str(t) for _n, t, _f, _q, _v in entries), "%016x" % fnv1a(bytes(text)), str(len(text))]
            q, matrix = decode(events, m, node, with_node)
            rows.append("\t".join(map(str, [kind, n, "%x" % fn, "%x" % element, w, h, timer2, page_x, page_y, angle, render, sprites, ",".join(map(str, shape)), "%x" % scene, int(with_node), hexes(info) if with_node else "-", q, matrix, slot, list_index] + tail)))

    # --- the window on the world (DrawActiveSceneSprite) -----------------------------------
    for n in range(120):
        w, h, timer2, page_x, page_y = common()
        calls, events = [], []
        m = fresh(w, h, timer2, page_x, page_y, "Sneak", 0, events, calls)
        render, sprites = pools(m)
        shape = set_element(m, ACTIVE_ELEMENT)
        scene = [0x7C700000, 0x7C700000, 0][rng.next() % 3]
        m.write(ACTIVE_SCENE, scene, 4)
        camera = [f32(cases.real(-1000, 1000)) for _ in range(13)]
        for k, v in enumerate(camera):
            m.write(GAME_CAMERA + 4 * k, v, 4)
        m.run(0x4782B0, [ut.INSTANCE, ut.PAGE, ACTIVE_ELEMENT])
        q, _matrix = decode(events, m, 0)
        rows.append("\t".join(map(str, ["active", n, "4782b0", "%x" % ACTIVE_ELEMENT, w, h, timer2, page_x, page_y, 0, render, sprites, ",".join(map(str, shape)), "%x" % scene, hexes(camera), q])))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Common leading columns: kind, case, function, element, screen width and height, timer 2, page x and y. Then: angle (timer 4), command counter, layer counter, element x y width height layer, "
                "scene (address), node present, [box position (3), minimum (3), maximum (3), as hex words], queued (priority,x,y,width,height,scene,position(3),target(3),roll,fov,flags: \"-\" if refused), final node matrix (\"-\": unchanged); "
                "animation: then the float at 0x006a48e4; preview: then the slot returned by ResolveActiveObjectRecord and the element index; bytype3d: same, plus the list, the types, fnv1a64(text), bytes; active: the 13 words of g_adwGameCameraState.\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


def sg_install(m, lst, entries):
    """The current object list (as in `gen_ui_screens_golden`: descriptor table and 0x38-byte entries)."""
    m.write(og.G_LIST, lst & 0xFFFFFFFF, 4)
    base = og.DESC_TABLE + lst * 12
    m.write(base, 0x20, 2)
    m.write(base + 2, len(entries), 2)
    m.write(base + 8, og.ENTRIES, 4)
    for i, (name, typ, flags, qty, value) in enumerate(entries):
        b = og.ENTRIES + i * 0x38
        m.write(b + 0x20, i, 2)
        m.write(b + 0x22, typ, 2)
        m.write(b + 0x24, flags, 2)


if __name__ == "__main__":
    main()
