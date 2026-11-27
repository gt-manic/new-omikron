#!/usr/bin/env python3
"""Generates tests/data/ui_objects_golden.tsv by running the machine code of the object-name text providers.

Covers the `GetObjectName` scenario command (`ExecuteScenarOpcode` 0x4067d0, via `ExecuteScenarCommand` 0x4083f0),
`CopyObjectDisplayName` 0x42aa00 (with `GetVisibleObjectName` 0x40e540), `FormatUiElementDisplayText` 0x49dc20 (Sneak),
`FormatShopTitleText` 0x4aee30, `FormatSelectedObjectValue` 0x4aef60 (with `GetObjectFieldValue` 0x42b300),
`DisplaySelectedObjectName` 0x4aefd0, `FormatMultiplanTitleText` 0x4b0b60 and `CopySelectedObjectName` 0x4b0c30, on the real
elements and pages of `Runtime.exe`, with synthetic object lists, page states, on-screen messages and stats.

Setup as in `gen_ui_providers_golden.py` (fonts, `IAM\\Sneak` / `IAM\\Buy` / `IAM\\Multip` string tables, C library hooks,
`FetchCharacterStatValue` hooked); `GetTimerSlot` and `CopyUiElementDisplayText` run for real. The output keeps the inputs and
the FNV-1a 64 hash of the rendered text. `tests/test_ui_objects.cpp` replays the cases.

Usage:
    python3 tools/gen_ui_objects_golden.py --game-dir <installation> --ui-tables <ui_tables.cpp>
"""

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from x86emu import Machine  # noqa: E402
import gen_ui_text_golden as ut  # noqa: E402
import gen_save_text_golden as st  # noqa: E402
from gen_ui_text_golden import fnv1a, Lcg  # noqa: E402

EXEC, COPY_NAME = 0x4083F0, 0x42AA00
FETCH_STAT = 0x42B1C0
G_LIST, DESC_TABLE, G_ACTIVE = 0x4C0B64, 0x69BD60, 0x69BC6C
G_VISIBLE_CTX, G_SCENARIO_CTX = 0x4E6D90, 0x4E6D94
TIMER_TABLE, MESSAGE = 0x4C3EA0, 0x6A4CA0
ENTRIES, ACTIVE, OUT, ARGS, VCTX, DESTS, SCTX, BITS = 0x7E700000, 0x7E800000, 0x7E600000, 0x7E620000, 0x7E900000, 0x7E910000, 0x7E920000, 0x7E930000

# page groups: classes whose state is randomized
SNEAK_CLASSES = [0x4DED80, 0x4DEDE8, 0x4DEE50, 0x4DEEB8, 0x4DEF88, 0x4DF058, 0x4DF0C0, 0x4DEFF0, 0x4DEF20, 0x4DF128, 0x4DF190]
SHOP_CLASSES = [0x4E3970, 0x4E3A40, 0x4E39D8]
MULTIPLAN_CLASSES = [0x4E5930, 0x4E5998, 0x4E5A00]


def parse_tables(path):
    """Classes, widgets and elements of `ui_tables.cpp`: address -> (widget count, first index), (element count, first index), element addresses per widget."""
    src = open(path, encoding="utf-8").read()
    elements = [int(x, 16) for x in re.findall(r"^    \{0x([0-9a-f]{8}), ", src[src.index("kElementDefs[]"):src.index("kElementDefCount")], re.M)]
    widget_src = src[src.index("kWidgetDefs[]"):src.index("kWidgetDefCount")]
    widgets = [(int(a, 16), int(c), int(f)) for a, c, f in re.findall(r"^    \{0x([0-9a-f]{8}), (\d+), -?\d+, (?:0x[0-9a-f]+|\d+), (?:0x[0-9a-f]+|\d+), (\d+),", widget_src, re.M)]
    elem_block = src[src.index("kWidgetElements[]"):]
    elem_block = elem_block[elem_block.index("{") + 1:elem_block.index("};")]
    flat = []
    for line in elem_block.split("\n"):
        line = line.split("//")[0]
        flat += [int(x) for x in re.findall(r"-?\d+", line)]
    class_src = src[src.index("kClassDefs[]"):src.index("kClassDefCount")]
    cls_rows = re.findall(r"^    \{0x([0-9a-f]{8}), (-?\d+), (0x[0-9a-f]+|0), (0x[0-9a-f]+|0), (0x[0-9a-f]+|0), (-?\d+), (\d+), (\d+),", class_src, re.M)
    class_widgets_block = src[src.index("kClassWidgets[]"):src.index("kClassDefs[]")]
    class_widgets_block = class_widgets_block[class_widgets_block.index("{") + 1:class_widgets_block.index("};")]
    cw = []
    for line in class_widgets_block.split("\n"):
        line = line.split("//")[0]
        cw += [int(x) for x in re.findall(r"-?\d+", line)]
    classes = {int(a, 16): (int(count), int(first)) for a, _p, _e, _x, _h, _cur, count, first in cls_rows}
    return elements, widgets, flat, cw, classes


def hexs(b):
    return b.hex() if b else "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--ui-tables", required=True, help="generated ui_tables.cpp (tools/generate.py tables)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "tests", "data", "ui_objects_golden.tsv"))
    args = ap.parse_args()
    from pe import Pe  # noqa: E402

    pe = Pe(os.path.join(args.game_dir, "Runtime.exe"))
    iam = os.path.join(args.game_dir, "IAM")
    names = {n.lower(): n for n in os.listdir(iam)}
    texts = {c: open(os.path.join(iam, names[c.lower()]), "rb").read() for c in ("Sneak", "Buy", "Multip")}
    elements, widgets, flat_elements, flat_class_widgets, classes = parse_tables(args.ui_tables)
    widget_of = {a: (count, first) for a, count, first in widgets}
    rng = Lcg(14102027)
    rows = []

    def machine():
        m = ut.build_machine(pe, args.game_dir, [], {"width": 640, "height": 480, "windowed": False}, [])
        st.add_crt_hooks(m)
        m.hooks.pop(0x42B5E0, None)  # run `GetTimerSlot` for real
        return m

    def widgets_of_classes(addresses):
        out = []
        for a in addresses:
            count, first = classes[a]
            for w in flat_class_widgets[first:first + count]:
                if widgets[w][0] not in out:
                    out.append(widgets[w][0])
        return out

    def rand_name():
        n = 2 + rng.next() % 38
        letters = bytes(65 + rng.next() % 26 if rng.next() % 9 else 0xE9 for _ in range(n))
        return letters

    def make_list():
        """Synthetic object list: (current list, entries, ammo per type)."""
        lst = [-1, 0, 0, 0, 1, 2, 3, 3][rng.next() % 8]
        count = rng.next() % 13
        entries = []
        for _ in range(count):
            entries.append((rand_name(), [2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 12, 13][rng.next() % 14], [0x20, 0x21, 0x20, 0, 0x22, 0x30][rng.next() % 6], rng.next() % 60 - 5, rng.next() % 900))
        ammo = [rng.next() % 13 - 3 for _ in range(16)]
        return lst, entries, ammo

    def install_list(m, lst, entries, ammo, announced=None):
        m.write(G_LIST, lst & 0xFFFFFFFF, 4)
        if lst >= 0:
            base = DESC_TABLE + lst * 12
            m.write(base, 0x20, 2)
            m.write(base + 2, len(entries), 2)
            m.write(base + 8, ENTRIES, 4)
            for i, (name, typ, flags, qty, value) in enumerate(entries):
                b = ENTRIES + i * 0x38
                for k in range(0x20):
                    m.wr8(b + k, name[k] if k < len(name) else 0)
                m.write(b + 0x20, i, 2)
                m.write(b + 0x22, typ, 2)
                m.write(b + 0x24, flags, 2)
                m.write(b + 0x2A, value, 2)
                m.write(b + 0x2C, qty & 0xFFFF, 2)
        m.write(G_ACTIVE, ACTIVE, 4)
        for t in range(16):
            m.write(ACTIVE + 0x100 + t * 2, ammo[t] & 0xFFFF, 2)

    def install_destinations(m, dests, enabled):
        m.write(G_VISIBLE_CTX, VCTX, 4)
        m.write(VCTX + 0x10, DESTS, 4)
        m.write(VCTX + 0x1C, len(dests), 2)
        for i, (addr, name) in enumerate(dests):
            b = DESTS + i * 0x24
            m.write(b, addr, 2)
            m.write(b + 2, i, 2)
            for k in range(0x20):
                m.wr8(b + 4 + k, name[k] if k < len(name) else 0)
        m.write(G_SCENARIO_CTX, SCTX, 4)
        m.write(SCTX + 0x18, BITS, 4)
        for k in range(16):
            m.wr8(BITS + k, 0)
        for a in enabled:
            m.wr8(BITS + a // 8, m.rd8(BITS + a // 8) | (1 << (a % 8)))

    def encode_list(lst, entries, ammo):
        return "%d\t%s\t%s" % (lst, ",".join(map(str, ammo)), ";".join("%s:%d:%d:%d:%d" % (hexs(n), t, f, q, v) for n, t, f, q, v in entries) or "-")

    # --- GetObjectName command ---
    for n in range(160):
        m = machine()
        lst, entries, ammo = make_list()
        install_list(m, lst, entries, ammo)
        index = rng.next() % (len(entries) + 2) if entries or rng.next() & 1 else 0
        for k in range(0x40):
            m.wr8(OUT + k, 0x58)  # marked buffer: unwritten bytes show
        m.write(ARGS, index, 4)
        m.write(ARGS + 4, 0, 4)
        m.write(ARGS + 8, OUT, 4)
        m.run(EXEC, [0x21, ARGS])
        text = st.cstr(m, OUT)
        rows.append("\t".join(map(str, ["getname", n, index, encode_list(lst, entries, ammo), "%016x" % fnv1a(text), len(text)])))

    # --- GetObjectTypeCode ---
    for n in range(120):
        m = machine()
        lst, entries, ammo = make_list()
        entries = [(nm, [0xF, 0x10, 2, 5, 0xE, 0x11, 0][rng.next() % 7], fl, q, v) for nm, _t, fl, q, v in entries]
        install_list(m, lst, entries, ammo)
        index = rng.next() % len(entries) if entries else 0
        if lst == -1 or not entries:
            index = rng.next() % 5 if lst == -1 else -1  # out of range reads an unwritten stack field: only the no-list case is defined
        m.run(0x42B330, [index & 0xFFFFFFFF])
        code = m.reg["eax"] & 0xFFFF
        rows.append("\t".join(map(str, ["typecode", n, index, encode_list(lst, entries, ammo), code, 0])))

    # --- CopyObjectDisplayName ---
    for n in range(160):
        m = machine()
        lst, entries, ammo = make_list()
        install_list(m, lst, entries, ammo)
        dests = [(rng.next() % 64, rand_name()[:31]) for _ in range(rng.next() % 7)]  # the file NUL-terminates the label (31 bytes at most)
        enabled = [rng.next() % 64 for _ in range(rng.next() % 20)] + [d[0] for d in dests if rng.next() & 1]
        install_destinations(m, dests, enabled)
        flags = [0, 0, 0x1000, 0x1000, 0x20000800, 0x20001000 | 0x4][rng.next() % 6]
        index = rng.next() % 9 - (1 if rng.next() % 6 == 0 else 0)
        if flags & 0x1000:  # a rank with no visible destination makes the original read address 0 (`strlen(NULL)`): never drawn
            visible = sum(1 for d in dests if d[0] in enabled)
            index = index % visible if visible and index >= 0 else -1
        element = 0x7EA00000
        m.write(element + 0x3C, index & 0xFFFFFFFF, 4)
        m.write(element + 0x30, flags, 4)
        for k in range(0x40):
            m.wr8(OUT + k, 0x58)
        m.run(COPY_NAME, [0, element, OUT])
        text = st.cstr(m, OUT)
        rows.append("\t".join(map(str, ["display", n, index, flags, encode_list(lst, entries, ammo), ";".join("%d:%s" % (a, hexs(nm)) for a, nm in dests) or "-", ",".join(map(str, sorted(set(enabled)))) or "-", "%016x" % fnv1a(text), len(text)])))

    # --- page titles and help lines ---
    def screen_case(kind, fn, category, class_addresses, instance_class_pool, widget_pool, rows_widgets, mode_pool, count):
        for n in range(count):
            m = machine()
            lst, entries, ammo = make_list()
            install_list(m, lst, entries, ammo)
            data = texts[category]
            m.load(ut.TEXTOBJ, data)
            m.write(ut.INSTANCE + 0x30, ut.TEXTOBJ, 4)
            m.write(ut.INSTANCE + 0x34, len(data), 4)
            mode = mode_pool[rng.next() % len(mode_pool)]
            cls = instance_class_pool[rng.next() % len(instance_class_pool)]
            m.write(ut.INSTANCE + 4, mode, 4)
            m.write(ut.INSTANCE + 0x1C, cls, 4)
            pokes = []
            for ca in class_addresses:
                count_w, _ = classes[ca]
                current = rng.next() % count_w
                m.write(ca + 0x18, current, 4)
                pokes.append("c:%x:%d" % (ca, current))
            for wa in widget_pool:
                count_e, first = widget_of[wa]
                index = rng.next() % count_e
                m.write(wa + 2, index, 2)
                pokes.append("i:%x:%d" % (wa, index))
            total = rng.next() % 25
            if kind == "sneak":
                m.write(0x4DE708, total, 4)
                pokes.append("t:%x:%d" % (0x4DE6F0, total))
            for wa in rows_widgets:
                count_e, first = widget_of[wa]
                for k in range(count_e):
                    value = rng.next() % 12 - (1 if rng.next() % 5 == 0 else 0)
                    ea = elements[flat_elements[first + k]]
                    m.write(ea + 0x3C, value & 0xFFFFFFFF, 4)
                    pokes.append("e:%x:%d" % (ea, value))
            armed = rng.next() % 4 == 0
            flags = m.read(TIMER_TABLE + 0xC, 4)
            m.write(TIMER_TABLE + 0xC, (flags & ~1) | (1 if armed else 0), 4)
            message = bytes(97 + rng.next() % 26 for _ in range(3 + rng.next() % 30)) if armed else b""
            for k in range(0x80):
                m.wr8(MESSAGE + k, message[k] if k < len(message) else 0)
            seed = rng.next() % 2000
            elem_arg = fn[2]

            def fetch(mc, seed=seed):
                mc.eip = mc.pop()
                stat = mc.read(mc.reg["esp"], 4)
                mc.reg["eax"] = (seed + stat * 37 - 100) & 0xFFFFFFFF

            m.hooks[FETCH_STAT] = fetch
            m.load(OUT, b"\x00" * 0x200)
            m.run(fn[0], [ut.INSTANCE, elem_arg, OUT])
            text = st.cstr(m, OUT)
            rows.append("\t".join(map(str, [kind, n, mode, cls, seed, hexs(message), encode_list(lst, entries, ammo), ",".join(pokes), "%016x" % fnv1a(text), len(text)])))

    sneak_widgets = widgets_of_classes(SNEAK_CLASSES)
    shop_widgets = widgets_of_classes(SHOP_CLASSES)
    multiplan_widgets = widgets_of_classes(MULTIPLAN_CLASSES)
    screen_case("sneak", (0x49DC20, "fmtui", 0x4DEBC0), "Sneak", SNEAK_CLASSES, SNEAK_CLASSES, sneak_widgets, [0x4DE6F0], [0, 1], 240)
    screen_case("shoptitle", (0x4AEE30, "shop", 0x4E37F8), "Buy", SHOP_CLASSES, SHOP_CLASSES, shop_widgets, [0x4E3640], list(range(10)), 80)
    screen_case("shopvalue", (0x4AEF60, "value", 0x4E3888), "Buy", SHOP_CLASSES, SHOP_CLASSES, shop_widgets, [0x4E3640], list(range(10)), 100)
    screen_case("shopname", (0x4AEFD0, "name", 0x4E36A8), "Buy", SHOP_CLASSES, SHOP_CLASSES, shop_widgets, [0x4E3640], list(range(10)), 60)
    screen_case("multiplantitle", (0x4B0B60, "mtitle", 0x4E58C0), "Multip", MULTIPLAN_CLASSES, MULTIPLAN_CLASSES, multiplan_widgets, [0x4E5670], [0, 1], 80)
    screen_case("multiplanname", (0x4B0C30, "mname", 0x4E56D8), "Multip", MULTIPLAN_CLASSES, MULTIPLAN_CLASSES, multiplan_widgets, [0x4E5670], [0, 1], 60)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# getname: case, index, current list, ammo (16 types), entries (hex name:type:flags:quantity:value), fnv1a64, length; display: case, index, flags +0x30, list, ammo, entries, destinations (address:name), visible addresses, fnv1a64, length; sneak / shoptitle / shopvalue / shopname / multiplantitle / multiplanname: case, mode, class, stat seed, message (hex), list, ammo, entries, states (c:class:current widget; i:widget:index; t:widget:total; e:element:+0x3c), fnv1a64, length\n")
        f.write("\n".join(rows) + "\n")
    print(f"{len(rows)} cases written to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
