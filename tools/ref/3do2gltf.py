#!/usr/bin/env python3
"""`.3DO` -> glTF 2.0 converter (Omikron: The Nomad Soul).

Reads a `.3DO` mesh (geometry + texture descriptors) and its companion `.3DT`
(palettes + LZSS textures), and writes a glTF 2.0 + `.bin` + one PNG per texture.

Format notes:
- a node's vertices are **local**, centered on the origin; the part's position is the
  float triple at `node+0x24` (node translation) -> applied here;
- triangle (0x1C) and quad (0x20) vertex indices are **local** to the node's vertex
  block; bit **0x8000** marks a vertex taken from the **linked object** (chained through
  `node+0x30`) -> resolved here;
- UVs are bytes 0..w-1 / 0..h-1, normalized by the texture size;
- the model frame is Y **down** -> converted to glTF Y-up `(x, -y, -z)`;
- each texture entry = `[palette][texture]` in the `.3DT` (see `3dt.py`).

Usage:
    python3 tools/ref/3do2gltf.py model.3do [-o out.gltf] [--no-textures] [--keep-hidden] [--no-skin]

Unrendered anchor/link objects (`flags & 0x01`, e.g. `*Epauled`, `*Epauleg`, `*Ventre`)
are left out by default (as in the game); `--keep-hidden` keeps them.

Default output: next to the `.3DO`, `model.gltf` + `model.bin` + `model_<i>.png`.
"""

import argparse
import json
import os
import struct
import sys
import zlib

MAGIC_3DO = 0x5833444F
NODE_STRIDE = 0x8C
TEX_STRIDE = 0x50
VERT_STRIDE = 0x20
TRI_STRIDE = 0x1C
QUAD_STRIDE = 0x20

NO_TEXTURE = 0xFFFFFFFF
# Mask tested by CullAndRenderSceneObjects: if (flags & 0x800043) != 0 the object is
# never rendered (bits 0x01 = anchor/link, 0x02, 0x40 = hidden, 0x800000).
HIDDEN_MASK = 0x800043


# --- .3DT codec (DecompressLZSS (0x4b4b40)) ----------------------------------------
def decompress_lzss(src):
    """Decompresses a `.3DT` texture block."""
    if len(src) < 2:
        return b""
    out = bytearray()
    out.append(src[0])                      # 1st byte = initial literal
    flags = src[1]                          # 2nd byte = first flags
    bits = 8
    i = 2
    n = len(src)
    while i < n:
        if (flags & 0x80) == 0:             # literal
            out.append(src[i]); i += 1
        else:                               # reference
            token = src[i]; i += 1
            kind = token & 3
            val = token >> 2
            if kind == 0:                   # RLE: repeat the last byte
                out.extend(bytes([out[-1]]) * (val + 2))
            elif kind == 1:                 # backref distance 1..256
                off = 1 + src[i]; i += 1
                for _ in range(val + 3):
                    out.append(out[-off])
            elif kind == 2:                 # backref distance 1..65536
                off = 1 + src[i + 1] + src[i] * 0x100
                i += 2
                for _ in range(val + 3):
                    out.append(out[-off])
            else:                           # backref distance multiple of 256
                off = src[i] * 0x100
                i += 1
                for _ in range(val + 3):
                    out.append(out[-off])
        bits -= 1
        if bits == 0:
            if i < n:
                flags = src[i]; i += 1
            bits = 8
        else:
            flags = (flags << 1) & 0xFF
    return bytes(out)


def write_png(path, width, height, rgb):
    """Writes a 24-bit PNG from RGB bytes (w*h*3)."""
    stride = width * 3
    raw = b"".join(b"\x00" + rgb[y * stride:(y + 1) * stride] for y in range(height))

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    open(path, "wb").write(png)


# --- reading the .3DO -----------------------------------------------------------------
def _cstr(b):
    return b.split(b"\0")[0].decode("latin1", "replace")


def load_3do(path):
    """Parses the `.3DO`. Returns (scene, dt_path)."""
    d = open(path, "rb").read()
    if len(d) < 0x2C or struct.unpack_from("<I", d, 0)[0] != MAGIC_3DO:
        raise ValueError(f"{path}: magic 3DO (OD3X) absent")
    root, tex_t, vert_t, tri_t, quad_t, node_t, _mat_t, _tab_e, _light_t = \
        struct.unpack_from("<9I", d, 8)

    n_vert = struct.unpack_from("<I", d, root + 0xC4)[0]
    n_tri = struct.unpack_from("<I", d, root + 0xBC)[0]
    n_quad = struct.unpack_from("<I", d, root + 0xC0)[0]
    n_obj = struct.unpack_from("<I", d, root + 0xE0)[0]
    n_tex = struct.unpack_from("<I", d, root + 0xD0)[0]

    nodes = []
    for i in range(n_obj):
        b = node_t + i * NODE_STRIDE
        nodes.append(dict(
            name=_cstr(d[b + 0x10:b + 0x30]) or f"node{i}",
            node_id=struct.unpack_from("<I", d, b + 0x08)[0],
            flags=struct.unpack_from("<I", d, b + 0x00)[0],
            # Parse3DOScene (0x44df10): node+0x30 = PARENT id (and linked object for shared
            # vertices), +0x34 = first child, +0x38 = next sibling.
            next=struct.unpack_from("<I", d, b + 0x30)[0],
            parent=struct.unpack_from("<I", d, b + 0x30)[0],
            child=struct.unpack_from("<I", d, b + 0x34)[0],
            sibling=struct.unpack_from("<I", d, b + 0x38)[0],
            track_id=struct.unpack_from("<I", d, b + 0x0C)[0],  # animation track id
            n_vert=struct.unpack_from("<I", d, b + 0x40)[0],
            n_tri=struct.unpack_from("<I", d, b + 0x44)[0],
            n_quad=struct.unpack_from("<I", d, b + 0x48)[0],
            center=struct.unpack_from("<3f", d, b + 0x24),
            v0=0, t0=0, q0=0,
        ))
    v0 = t0 = q0 = 0
    for n in nodes:
        n["v0"], n["t0"], n["q0"] = v0, t0, q0
        v0 += n["n_vert"]; t0 += n["n_tri"]; q0 += n["n_quad"]
    if (v0, t0, q0) != (n_vert, n_tri, n_quad):
        raise ValueError(f"{path}: compteurs de table incoherents "
                         f"({v0}/{t0}/{q0} != {n_vert}/{n_tri}/{n_quad})")

    entries = []
    for i in range(n_tex):
        b = tex_t + i * TEX_STRIDE
        entries.append(dict(
            index=i,
            name=_cstr(d[b:b + 0x14]) or f"tex{i}",
            texture_name=_cstr(d[b + 0x14:b + 0x28]),
            palette_name=_cstr(d[b + 0x28:b + 0x3B]),
            data_size=struct.unpack_from("<I", d, b + 0x3C)[0],
            format_code=d[b + 0x48],
            width=struct.unpack_from("<h", d, b + 0x4C)[0],
            height=struct.unpack_from("<h", d, b + 0x4E)[0],
        ))

    scene = dict(data=d, nodes=nodes, entries=entries,
                 vert_t=vert_t, tri_t=tri_t, quad_t=quad_t,
                 n_vert=n_vert, n_tri=n_tri, n_quad=n_quad, n_obj=n_obj, n_tex=n_tex)

    directory, base = os.path.split(path)
    want = os.path.splitext(base)[0].lower() + ".3dt"  # whatever the case (`Jangir.3DO` goes with `jangir.3DT`)
    dt_path = next((os.path.join(directory, n) for n in os.listdir(directory or ".") if n.lower() == want), None)
    return scene, dt_path


# --- geometry -----------------------------------------------------------------------
def _vertex(scene, i):
    return struct.unpack_from("<3f", scene["data"], scene["vert_t"] + i * VERT_STRIDE)


def _normal(scene, i):
    x, y, z = struct.unpack_from("<3f", scene["data"],
                                 scene["vert_t"] + i * VERT_STRIDE + 0x0C)
    length = (x * x + y * y + z * z) ** 0.5
    if length < 1e-6:            # some vertices (degenerate objects) have a zero normal
        return (0.0, 0.0, 1.0)
    return (x / length, y / length, z / length)


def _tri(scene, i):
    """Raw triangle: (RAW indices (bit 0x8000 kept), uvs, texture_index)."""
    b = scene["tri_t"] + i * TRI_STRIDE
    v = struct.unpack_from("<3H", scene["data"], b)
    uv = struct.unpack_from("<6B", scene["data"], b + 6)
    tex, = struct.unpack_from("<I", scene["data"], b + 0x0C)
    return (v[0], v[1], v[2]), \
        ((uv[0], uv[1]), (uv[2], uv[3]), (uv[4], uv[5])), tex


def _quad(scene, i):
    """Raw quad: (RAW indices, uvs, texture_index)."""
    b = scene["quad_t"] + i * QUAD_STRIDE
    v = struct.unpack_from("<4H", scene["data"], b)
    uv = struct.unpack_from("<8B", scene["data"], b + 8)
    tex, = struct.unpack_from("<I", scene["data"], b + 0x10)
    uvs = tuple((uv[2 * k], uv[2 * k + 1]) for k in range(4))
    return (v[0], v[1], v[2], v[3]), uvs, tex


def _faces(scene, node):
    """Returns a list of (RAW indices, uvs, texture_index), quads split in 2."""
    out = []
    for k in range(node["n_tri"]):
        out.append(_tri(scene, node["t0"] + k))
    for k in range(node["n_quad"]):
        idx, uvs, tex = _quad(scene, node["q0"] + k)
        out.append(((idx[0], idx[1], idx[2]),
                    (uvs[0], uvs[1], uvs[2]), tex))
        out.append(((idx[0], idx[2], idx[3]),
                    (uvs[0], uvs[2], uvs[3]), tex))
    return out


def _resolve_link(node, id2node, max_depth=32):
    """Object the 0x8000-marked vertices come from (chained through node+0x30 while flags&1)."""
    link = id2node.get(node["next"])
    depth = 0
    while link is not None and (link["flags"] & 1) and depth < max_depth:
        link = id2node.get(link["next"]); depth += 1
    return link


def _convert(v):  # model (Y down) -> glTF (Y up): 180 deg rotation about X
    return (v[0], -v[1], -v[2])


# --- textures ------------------------------------------------------------------------
def decode_textures(scene, dt_path, out_stem, want_png):
    """Decodes the `.3DT`. Returns a list of `{name,file,w,h}` (file=None if no image)."""
    if dt_path is None:
        return [None] * scene["n_tex"]
    blob = open(dt_path, "rb").read()
    off = 0
    images = []
    for e in scene["entries"]:
        pal_n = (1 << (e["format_code"] & 0x1F)) * 3
        palette = blob[off:off + pal_n]; off += pal_n
        raw = blob[off:off + e["data_size"]]; off += e["data_size"]
        target = e["width"] * e["height"]
        indices = raw if e["data_size"] == target else decompress_lzss(raw)
        if len(indices) != target:
            raise ValueError(f"{dt_path}: entree {e['index']} : {len(indices)} != {target} octets")
        n_col = pal_n // 3
        rgb = bytearray(target * 3)
        for j, ix in enumerate(indices):
            c = (ix % n_col) * 3
            rgb[3 * j:3 * j + 3] = palette[c:c + 3]
        fn = f"{out_stem}_{e['index']:02d}.png"
        if want_png:
            write_png(fn, e["width"], e["height"], bytes(rgb))
        images.append(dict(name=e["name"], file=os.path.basename(fn),
                           w=e["width"], h=e["height"]))
    return images


# --- glTF ----------------------------------------------------------------------------
def build_gltf(scene, images, with_textures, keep_hidden=False, skin=True):
    """`skin=True` (default): bones = nodes without a mesh; each part becomes a *skinned* mesh whose
    vertices are bound 100 % to the bone that owns them (needed for animation: shared vertices).
    `skin=False`: one part = one node carrying its mesh (rest pose, no animation)."""
    nodes = scene["nodes"]
    id2idx = {n["node_id"]: i for i, n in enumerate(nodes)}
    id2node = {n["node_id"]: n for n in nodes}
    linked = [_resolve_link(n, id2node) for n in nodes]

    # global center (for recentering)
    vmin = [1e30] * 3; vmax = [-1e30] * 3
    for n in nodes:
        for k in range(n["n_vert"]):
            p = _vertex(scene, n["v0"] + k)
            for a in range(3):
                w = p[a] + n["center"][a]
                vmin[a] = min(vmin[a], w); vmax[a] = max(vmax[a], w)
    gcen = [(vmin[a] + vmax[a]) / 2 for a in range(3)]

    bin_buf = bytearray(); bviews = []; accessors = []

    def add_bv(data, target=None):
        o = len(bin_buf); bin_buf.extend(data)
        while len(bin_buf) % 4:
            bin_buf.append(0)
        v = dict(buffer=0, byteOffset=o, byteLength=len(data))
        if target:
            v["target"] = target
        bviews.append(v); return len(bviews) - 1

    def add_acc(bv, comp, count, typ, mm=None):
        a = dict(bufferView=bv, componentType=comp, count=count, type=typ)
        if mm:
            a.update(mm)
        accessors.append(a); return len(accessors) - 1

    gltf_nodes = [dict(name=n["name"], children=[]) for n in nodes]
    roots = []
    for i, n in enumerate(nodes):
        if n["parent"] in id2idx:
            gltf_nodes[id2idx[n["parent"]]]["children"].append(i)
            pcen = nodes[id2idx[n["parent"]]]["center"]
        else:
            roots.append(i); pcen = gcen
        rel = _convert([n["center"][a] - pcen[a] for a in range(3)])
        if any(abs(x) > 1e-6 for x in rel):
            gltf_nodes[i]["translation"] = list(rel)

    meshes = []
    mesh_nodes = []
    n_joints = len(nodes)
    for i, n in enumerate(nodes):
        # anchor/link objects (bit 0x01): not rendered by the engine -> no mesh
        if (n["flags"] & HIDDEN_MASK) != 0 and not keep_hidden:
            continue
        tex_w = {e["index"]: max(1, e["width"]) for e in scene["entries"]}
        tex_h = {e["index"]: max(1, e["height"]) for e in scene["entries"]}
        link = linked[i] or n
        buckets = {}
        for idx, uvs, tex in _faces(scene, n):
            b = buckets.setdefault(tex, dict(order={}, pos=[], nrm=[], uv=[], idx=[]))
            w = tex_w.get(tex, 256); h = tex_h.get(tex, 256)
            comp = []
            for corner, raw in enumerate(idx):
                # bit 0x8000: the vertex comes from the linked object (see SubmitMeshGeometry)
                owner = link if (raw & 0x8000) else n
                key = owner["v0"] + (raw & 0x7FFF)
                u, v = uvs[corner]
                ukey = (key, u, v)  # splits seam vertices (distinct UVs)
                if ukey not in b["order"]:
                    b["order"][ukey] = len(b["pos"])
                    gp = _vertex(scene, key)
                    if skin:
                        # model space (rest); the owning bone carries the vertex
                        local = [owner["center"][a] + gp[a] - gcen[a] for a in range(3)]
                        b.setdefault("joint", []).append(id2idx[owner["node_id"]])
                    else:
                        local = [owner["center"][a] + gp[a] - n["center"][a] for a in range(3)]
                    b["pos"].append(_convert(local))
                    b["nrm"].append(_convert(_normal(scene, key)))
                    b["uv"].append((u / w, v / h))
                comp.append(b["order"][ukey])
            b["idx"].append(comp)
        prims = []
        for tex in sorted(buckets, key=lambda x: x if x != NO_TEXTURE else 1 << 30):
            b = buckets[tex]; nvp = len(b["pos"])
            pb = struct.pack("<%df" % (nvp * 3), *[c for p in b["pos"] for c in p])
            nb = struct.pack("<%df" % (nvp * 3), *[c for p in b["nrm"] for c in p])
            ub = struct.pack("<%df" % (nvp * 2), *[c for p in b["uv"] for c in p])
            flat = [j for t in b["idx"] for j in t]
            ib = struct.pack("<%dH" % len(flat), *flat)
            mn = [min(p[a] for p in b["pos"]) for a in range(3)]
            mx = [max(p[a] for p in b["pos"]) for a in range(3)]
            a_pos = add_acc(add_bv(pb, 34962), 5126, nvp, "VEC3", dict(min=mn, max=mx))
            a_nrm = add_acc(add_bv(nb, 34962), 5126, nvp, "VEC3")
            a_uv = add_acc(add_bv(ub, 34962), 5126, nvp, "VEC2")
            attrs = dict(POSITION=a_pos, NORMAL=a_nrm, TEXCOORD_0=a_uv)
            if skin:
                jb = struct.pack("<%dH" % (nvp * 4),
                                 *[c for j in b["joint"] for c in (j, 0, 0, 0)])
                wb = struct.pack("<%df" % (nvp * 4), *([1.0, 0.0, 0.0, 0.0] * nvp))
                attrs["JOINTS_0"] = add_acc(add_bv(jb, 34962), 5123, nvp, "VEC4")
                attrs["WEIGHTS_0"] = add_acc(add_bv(wb, 34962), 5126, nvp, "VEC4")
            a_idx = add_acc(add_bv(ib, 34963), 5123, len(flat), "SCALAR")
            prims.append(dict(attributes=attrs, indices=a_idx, material=(tex if tex != NO_TEXTURE else scene["n_tex"]),
                              mode=4))
        meshes.append(dict(name=n["name"], primitives=prims))
        if skin:
            # one skinned mesh node, outside the bone hierarchy (its transform is ignored)
            mesh_nodes.append(len(gltf_nodes))
            gltf_nodes.append(dict(name="mesh_" + n["name"], mesh=len(meshes) - 1, skin=0))
        else:
            gltf_nodes[i]["mesh"] = len(meshes) - 1

    for gn in gltf_nodes:
        if gn.get("children") == []:
            gn.pop("children")

    materials = [dict(name=e["name"], doubleSided=True,
                      pbrMetallicRoughness=dict(metallicFactor=0.0, roughnessFactor=1.0))
                 for e in scene["entries"]]
    if with_textures:
        for i, im in enumerate(images):
            if im:
                materials[i]["pbrMetallicRoughness"]["baseColorTexture"] = dict(index=i)
    materials.append(dict(name="untextured", doubleSided=True,
                          pbrMetallicRoughness=dict(baseColorFactor=[0.55, 0.55, 0.58, 1.0],
                                                    metallicFactor=0.0, roughnessFactor=1.0)))

    gltf = dict(asset=dict(version="2.0",
                           generator="omikron 3do2gltf (3DO.md + 3DT.md)"),
                scene=0, scenes=[dict(name="scene", nodes=roots + mesh_nodes)],
                nodes=gltf_nodes, meshes=meshes, materials=materials,
                buffers=[dict(uri=None, byteLength=len(bin_buf))],
                bufferViews=bviews, accessors=accessors)
    if skin:
        # inverse bind matrices: bones are pure translations (pivot rest position)
        ibm = bytearray()
        for i in range(n_joints):
            p = _convert([nodes[i]["center"][a] - gcen[a] for a in range(3)])
            ibm += struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -p[0], -p[1], -p[2], 1)
        a_ibm = add_acc(add_bv(bytes(ibm)), 5126, n_joints, "MAT4")
        sk = dict(joints=list(range(n_joints)), inverseBindMatrices=a_ibm)
        if len(roots) == 1:
            sk["skeleton"] = roots[0]
        gltf["skins"] = [sk]
        gltf["buffers"][0]["byteLength"] = len(bin_buf)
    if with_textures:
        gltf["images"] = [dict(uri=im["file"], name=im["name"]) for im in images]
        gltf["textures"] = [dict(source=i, sampler=0) for i in range(len(images))]
        gltf["samplers"] = [dict(magFilter=9729, minFilter=9987, wrapS=33071, wrapT=33071)]
    return gltf, bytes(bin_buf)


# --- CLI -----------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(description=".3DO -> glTF 2.0 converter (Omikron).")
    ap.add_argument("model", help="source .3DO file")
    ap.add_argument("-o", "--out", metavar="OUT.GLTF", help="output glTF file")
    ap.add_argument("--no-textures", action="store_true",
                    help="do not decode/attach the .3DT textures")
    ap.add_argument("--no-skin", action="store_true",
                    help="one rigid mesh per node (no skin); seams open when animated")
    ap.add_argument("--keep-hidden", action="store_true",
                    help="include the unrendered anchor/link objects (bit 0x01)")
    args = ap.parse_args(argv)

    scene, dt_path = load_3do(args.model)
    out_gltf = args.out or os.path.splitext(args.model)[0] + ".gltf"
    out_bin = os.path.splitext(out_gltf)[0] + ".bin"
    out_stem = os.path.splitext(out_gltf)[0]
    with_textures = (not args.no_textures) and dt_path is not None
    if not args.no_textures and dt_path is None:
        print(f"warning: no companion .3DT for {args.model} -> untextured export")

    images = decode_textures(scene, dt_path, out_stem, with_textures) if with_textures \
        else [None] * scene["n_tex"]

    gltf, bin_data = build_gltf(scene, images, with_textures, keep_hidden=args.keep_hidden,
                               skin=not args.no_skin)
    gltf["buffers"][0]["uri"] = os.path.basename(out_bin)
    with open(out_gltf, "w") as f:
        json.dump(gltf, f, indent=1)
    with open(out_bin, "wb") as f:
        f.write(bin_data)

    n_faces = scene["n_tri"] + 2 * scene["n_quad"]
    print(f"{os.path.basename(args.model)} -> {os.path.basename(out_gltf)} : "
          f"{scene['n_obj']} nodes, {n_faces} triangles "
          f"({scene['n_tri']} tri + {scene['n_quad']} quads), "
          f"{scene['n_tex']} textures"
          + (f" -> {scene['n_tex']} PNG" if with_textures else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
