"""Builds the Wormhole 'explode and compress' animation on top of wormhole_node.blend.

  blender -b wormhole_node.blend --python build_video.py -- [--stills f1,f2,...] [--render]

Adds keyframes, labels and a camera path, saves wormhole_video.blend next to this script.
--stills renders half-size PNG previews of those frames; --render renders the full PNG sequence.
"""
import bpy, math, sys, re, os
from mathutils import Vector, Quaternion

HERE = os.path.dirname(os.path.abspath(__file__))
ARGS = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
S = bpy.context.scene
OBJ = bpy.data.objects
FPS = 24
S.render.fps = FPS
S.frame_start, S.frame_end = 1, 820

# ------------------------------------------------------------------ cleanup / look
for c in bpy.data.collections:
    if c.name.startswith("Dimensions"):
        c.hide_render = True
        c.hide_viewport = True
for n in ("L1_Pi_Power", "L2_Node"):  # drop the old lift animation, we drive everything ourselves
    o = OBJ[n]
    o.animation_data_clear()
    o.location = (0, 0, 0)
bpy.context.view_layer.update()

# ops-created helpers must land in a visible collection (the active one may be a hidden Dimensions one)
bpy.context.view_layer.active_layer_collection = bpy.context.view_layer.layer_collection
cam = OBJ["Camera"]
tgt = OBJ["CamTarget"]
cam.data.lens = 32
cam.data.clip_end = 400


def world_bbox(objs):
    pts = []
    for o in objs:
        if o.type in ("MESH", "CURVE", "FONT"):
            pts += [o.matrix_world @ Vector(c) for c in o.bound_box]
        else:
            pts.append(o.matrix_world.translation.copy())
    mn = Vector([min(p[i] for p in pts) for i in range(3)])
    mx = Vector([max(p[i] for p in pts) for i in range(3)])
    return mn, mx


# ------------------------------------------------------------------ materials
def emissive(name, color, strength):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    for n in list(nt.nodes):
        nt.nodes.remove(n)
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    em = nt.nodes.new("ShaderNodeEmission")
    em.inputs["Color"].default_value = (*color, 1)
    em.inputs["Strength"].default_value = strength
    nt.links.new(em.outputs[0], out.inputs[0])
    return m


M_LABEL = emissive("LblWhite", (0.92, 0.97, 1.0), 3.0)
M_CYAN = emissive("LblCyan", (0.15, 0.85, 1.0), 6.0)
M_WARM = emissive("LblWarm", (1.0, 0.72, 0.25), 5.0)
M_LINE = emissive("LblLine", (0.15, 0.85, 1.0), 4.0)


def key_scale(o, f_show, f_hide=None, dur=8):
    """Pop an object in at f_show (and out at f_hide) by scaling (keeps its own base scale)."""
    base = o.scale.copy()
    o.scale = (0, 0, 0)
    o.keyframe_insert("scale", frame=1)
    if f_show > 2:
        o.keyframe_insert("scale", frame=f_show - 1)
    o.scale = base
    o.keyframe_insert("scale", frame=f_show - 1 + dur)
    if f_hide:
        o.keyframe_insert("scale", frame=f_hide)
        o.scale = (0, 0, 0)
        o.keyframe_insert("scale", frame=f_hide + dur)


def make_text(body, size, loc, align="LEFT", mat=M_LABEL, parent=None, face_camera=True):
    cu = bpy.data.curves.new("t_" + body[:12], "FONT")
    cu.body = body
    cu.size = size
    cu.align_x = align
    cu.align_y = "CENTER"
    cu.extrude = 0.01
    o = bpy.data.objects.new("T_" + body[:14], cu)
    S.collection.objects.link(o)
    cu.materials.append(mat)
    if parent is not None:
        o.parent = parent
        o.location = loc
    else:
        o.location = loc
        if face_camera:
            c = o.constraints.new("TRACK_TO")
            c.target = cam
            c.track_axis = "TRACK_Z"
            c.up_axis = "UP_Y"
    return o


import bmesh


def new_obj(name, bm, mat):
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    me.materials.append(mat)
    o = bpy.data.objects.new(name, me)
    S.collection.objects.link(o)
    return o


def cube_obj(name, mat):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    return new_obj(name, bm, mat)


def sphere_obj(name, r, mat, seg=14):
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=seg, v_segments=max(6, seg // 2), radius=r)
    return new_obj(name, bm, mat)


def torus_obj(name, major, minor, mat, ms=48, ns=6):
    bm = bmesh.new()
    verts = []
    for i in range(ms):
        a = 2 * math.pi * i / ms
        row = []
        for j in range(ns):
            b = 2 * math.pi * j / ns
            r = major + minor * math.cos(b)
            row.append(bm.verts.new((r * math.cos(a), r * math.sin(a), minor * math.sin(b))))
        verts.append(row)
    for i in range(ms):
        for j in range(ns):
            bm.faces.new((verts[i][j], verts[(i + 1) % ms][j], verts[(i + 1) % ms][(j + 1) % ns], verts[i][(j + 1) % ns]))
    return new_obj(name, bm, mat)


def make_line(p1, p2, thick=0.05):
    p1, p2 = Vector(p1), Vector(p2)
    d = p2 - p1
    o = cube_obj("Leader", M_LINE)
    o.location = (p1 + p2) / 2
    o.scale = (thick, thick, d.length)
    o.rotation_mode = "QUATERNION"
    o.rotation_quaternion = d.to_track_quat("Z", "Y")
    return o


def make_dot(p, r=0.17):
    o = sphere_obj("Dot", r, M_CYAN)
    o.location = p
    return o


# ------------------------------------------------------------------ group machinery
class Group:
    def __init__(self, name, names):
        objs = []
        for n in names:
            if "*" in n:
                rx = re.compile("^" + n.replace(".", r"\.").replace("*", ".*") + "$")
                objs += [o for o in OBJ if rx.match(o.name)]
            else:
                objs.append(OBJ[n])
        assert objs, name
        self.name, self.objs = name, objs
        mn, mx = world_bbox(objs)
        self.center = (mn + mx) / 2
        self.pivot = None
        self.rest = None
        if len(objs) == 1 and objs[0].type == "EMPTY":
            self.pivot = objs[0]
            self.rest = objs[0].location.copy()
        else:
            p = bpy.data.objects.new("Pivot_" + name, None)
            S.collection.objects.link(p)
            p.location = self.center
            bpy.context.view_layer.update()
            for o in objs:
                mw = o.matrix_world.copy()
                o.parent = p
                o.matrix_parent_inverse = p.matrix_world.inverted()
                o.matrix_world = mw
            self.pivot = p
            self.rest = p.location.copy()

    def key(self, frame, offset=(0, 0, 0), rot=(0, 0, 0)):
        self.pivot.location = self.rest + Vector(offset)
        self.pivot.rotation_euler = rot
        self.pivot.keyframe_insert("location", frame=frame)
        self.pivot.keyframe_insert("rotation_euler", frame=frame)


GROUPS = {}


def G(name, names):
    GROUPS[name] = Group(name, names)
    return GROUPS[name]


# ---- big node (Pi + Heltec + CC1101 + IR)
G("lid", ["Lid_Group"])
G("shell", ["Shell"])
G("ant", ["Antenna", "AntElbow", "AntennaTip", "SMA_barrel", "SMA_nut", "SMA_nutIn", "Pigtail", "H_IPEX"])
G("h_base", ["H_PCB", "S_LoRa 32 V3"])
G("h_oled", ["H_OLEDglass", "H_OLEDactive"])
G("h_chips", ["H_ESP32S3", "H_SX1262", "H_LED", "H_Buttons", "H_JST"])
G("h_usb", ["H_USBC"])
G("h_pins", ["H_Pins", "H_PinTips", "H_HeaderPlastic"])
G("harness", ["SPI_*", "UART_*"])
G("cc", ["CC1101*"])
G("ir_board", ["IRBoard", "IRPads", "Res*", "NPN*", "IRjump_*"])
G("ir_led", ["IRLED_*"])
G("ir_rx", ["VS1838B*", "RX_*"])
G("carrier", ["CarrierPCB", "CarrierPads", "Rails", "Socket_F"])
G("pi", ["PiPCB", "PiGPIOpads", "PiCamConn", "PiScrew*", "PiSilver", "PiStandoff*", "S_Pi Zero 2 W"])
G("pi_ics", ["PiICs"])
G("sd", ["SDCard"])
G("lipo", ["LiPo", "LiPoBlk", "LiPoJST", "LiPoLabel", "LiPoRed"])
# ---- compact node (Heltec only)
G("c_lid", ["Lid.002", "LidScrew.008", "LidScrew.009", "LidScrew.010", "LidScrew.011"])
G("c_shell", ["Shell.002"])
G("c_ant", ["Antenna.002", "AntElbow.002", "AntennaTip.002", "SMA_barrel.002", "SMA_nut.002",
            "SMA_nutIn.002", "Pigtail.002", "H_IPEX.002"])
G("c_base", ["H_PCB.002", "S_LoRa 32 V3.002"])
G("c_oled", ["H_OLEDglass.002", "H_OLEDactive.002"])
G("c_chips", ["H_ESP32S3.002", "H_SX1262.002", "H_LED.002", "H_Buttons.002", "H_JST.002"])
G("c_usb", ["H_USBC.002"])
G("c_pins", ["H_Pins.002", "H_PinTips.002", "H_HeaderPlastic.002"])
G("c_socket", ["Socket_F_Heltec.001"])

# anything under L2/L1 we forgot to group?
used = {o.name for g in GROUPS.values() for o in g.objs}
missing = [o.name for o in OBJ if o.parent and o.parent.name in ("L1_Pi_Power", "L2_Node", "Lid_Group")
           and o.name not in used]
print("UNGROUPED", missing)

# ------------------------------------------------------------------ timeline
T_MACRO = 66      # big node starts opening
T_MICRO = 262     # parts fly out of the boards
T_C_MACRO = 404   # small node opens
T_C_MICRO = 452
T_SQUASH = 604    # everything compresses
DUR = 38

# name: (macro start, macro offset, micro extra offset, micro rotation extra)
BIG = {
    "lid":      (T_MACRO,      (0, 0, 13.0),    (0, 0, 0)),
    "shell":    (T_MACRO + 10, (0, 9.5, 0.0),   (0, 0, 0)),
    "ant":      (T_MACRO + 24, (0, 0, 9.5),     (0, 0, 0)),
    "h_base":   (T_MACRO + 38, (0, 0, 7.0),     (0, 0, 0)),
    "h_oled":   (T_MACRO + 38, (0, 0, 7.0),     (0, 0, 2.4)),
    "h_chips":  (T_MACRO + 38, (0, 0, 7.0),     (0, -2.3, 1.2)),
    "h_usb":    (T_MACRO + 38, (0, 0, 7.0),     (3.4, 0, 0.4)),
    "h_pins":   (T_MACRO + 38, (0, 0, 7.0),     (0, 0, -1.9)),
    "harness":  (T_MACRO + 52, (0, -3.4, 4.6),  (0, -1.6, 0)),
    "cc":       (T_MACRO + 52, (-1.6, 0, 5.0),  (-1.4, -1.2, 0.8)),
    "ir_board": (T_MACRO + 64, (-4.6, 0, 5.0),  (-1.4, 0, 0)),
    "ir_led":   (T_MACRO + 64, (-4.6, 0, 5.0),  (-2.4, 0, 1.4)),
    "ir_rx":    (T_MACRO + 64, (-4.6, 0, 5.0),  (-1.6, -2.0, -0.6)),
    "carrier":  (T_MACRO + 76, (0, 0, 3.3),     (0, 0, 0)),
    "pi":       (T_MACRO + 88, (0, 0, 1.7),     (0, 0, 0)),
    "pi_ics":   (T_MACRO + 88, (0, 0, 1.7),     (0, 0, 1.0)),
    "sd":       (T_MACRO + 88, (0, 0, 1.7),     (4.0, 0, 0)),
    "lipo":     (T_MACRO + 100, (0, 0, 0.0),    (0, -3.4, 0)),
}
SMALL = {
    "c_lid":    (T_C_MACRO,      (0, 0, 9.5),   (0, 0, 0)),
    "c_shell":  (T_C_MACRO + 8,  (0, 8.5, 0),   (0, 0, 0)),
    "c_ant":    (T_C_MACRO + 20, (0, 0, 6.2),   (0, 0, 0)),
    "c_base":   (T_C_MACRO + 32, (0, 0, 3.4),   (0, 0, 0)),
    "c_oled":   (T_C_MACRO + 32, (0, 0, 3.4),   (0, 0, 2.2)),
    "c_chips":  (T_C_MACRO + 32, (0, 0, 3.4),   (0, -2.2, 1.1)),
    "c_usb":    (T_C_MACRO + 32, (0, 0, 3.4),   (3.0, 0, 0.3)),
    "c_pins":   (T_C_MACRO + 32, (0, 0, 3.4),   (0, 0, -1.4)),
    "c_socket": (T_C_MACRO + 32, (0, 0, 0),     (0, -2.5, 0)),
}

state_after = {}  # name -> final exploded offset (for label anchors)
for table, micro0 in ((BIG, T_MICRO), (SMALL, T_C_MICRO)):
    for name, (t0, macro, micro) in table.items():
        g = GROUPS[name]
        off_a = Vector(macro)
        off_b = off_a + Vector(micro)
        spin = (0, 0, math.radians(8)) if name in ("lid", "c_lid", "ant", "c_ant") else (0, 0, 0)
        g.key(1)
        g.key(t0)
        g.key(t0 + DUR, off_a, spin)
        g.key(micro0 + DUR // 2, off_a, spin)
        g.key(micro0 + DUR // 2 + DUR, off_b)
        # the compress: each part snaps back, top parts last
        delay = {"lid": 18, "c_lid": 18, "shell": 10, "c_shell": 10}.get(name, 0)
        g.key(T_SQUASH + delay, off_b)
        g.key(T_SQUASH + delay + 52, (0, 0, 0))
        state_after[name] = off_b

# lid screws pop up before the lid, then rejoin it
for names, t0, extra in ((["LidScrew", "LidScrew.001", "LidScrew.002", "LidScrew.003"], T_MACRO - 14, 1.8),
                         (["LidScrew.008", "LidScrew.009", "LidScrew.010", "LidScrew.011"], T_C_MACRO - 14, 1.2)):
    for n in names:
        o = OBJ[n]
        base = o.location.copy()
        o.location = base
        o.keyframe_insert("location", frame=1)
        o.keyframe_insert("location", frame=t0)
        o.location = base + Vector((0, 0, extra))
        o.keyframe_insert("location", frame=t0 + 22)
        o.keyframe_insert("location", frame=T_SQUASH - 8 + (18 if extra > 1.5 else 0))
        o.location = base
        o.keyframe_insert("location", frame=T_SQUASH + 56 + 18)

# ------------------------------------------------------------------ labels
SPECS = []  # dicts: column ('big'|'small'), group, text, t_show, mat, size


def label(col, gname, text, t_show, mat=M_LABEL, size=0.72, t_hide=None):
    SPECS.append(dict(col=col, g=gname, text=text, t=t_show, mat=mat, size=size, hide=t_hide))


# big node (left column): phase 1 = the layers, phase 2 = the parts that fly out of the boards
P1H, P2S, P2H = T_MICRO - 6, T_MICRO + 62, 396
label("big", "lid", "LID", T_MACRO + 56, t_hide=P1H)
label("big", "shell", "ENCLOSURE SHELL", T_MACRO + 60, t_hide=P1H)
label("big", "ant", "30 mm ANTENNA  (868 MHz LoRa)", T_MACRO + 70, t_hide=P1H)
label("big", "h_base", "HELTEC LoRa 32 V3  (ESP32-S3 + SX1262)", T_MACRO + 80, t_hide=P1H)
label("big", "carrier", "CARRIER PCB", T_MACRO + 100, t_hide=P1H)
label("big", "cc", "CC1101  (433 MHz: doorbells, plugs)", T_MACRO + 104, t_hide=P1H)
label("big", "ir_board", "IR BOARD  (LED driver + NPN)", T_MACRO + 108, t_hide=P1H)
label("big", "pi", "RASPBERRY Pi ZERO 2 W  =  THE BRAIN", T_MACRO + 118, M_WARM, 0.8, t_hide=P1H)
label("big", "lipo", "LiPo BATTERY", T_MACRO + 124, t_hide=P1H)
label("big", "h_oled", "OLED DISPLAY", P2S, M_CYAN, t_hide=P2H)
label("big", "h_chips", "SX1262 + ESP32-S3 CHIPS", P2S + 4, M_CYAN, t_hide=P2H)
label("big", "h_usb", "USB-C", P2S + 8, M_CYAN, t_hide=P2H)
label("big", "ir_led", "IR LEDs  (the blaster)", P2S + 12, M_CYAN, t_hide=P2H)
label("big", "ir_rx", "VS1838B  (IR eye, learns remotes)", P2S + 16, M_CYAN, t_hide=P2H)
label("big", "sd", "microSD  (OS + learned devices)", P2S + 20, M_CYAN, t_hide=P2H)
label("big", "lipo", "LiPo BATTERY", P2S + 24, M_CYAN, t_hide=P2H)
# compact node (right column)
label("small", "c_lid", "LID", T_C_MACRO + 60, t_hide=T_SQUASH - 6)
label("small", "c_ant", "ANTENNA", T_C_MACRO + 66, t_hide=T_SQUASH - 6)
label("small", "c_base", "HELTEC LoRa 32 V3  =  THE WHOLE NODE", T_C_MACRO + 72, M_WARM, 0.8, t_hide=T_SQUASH - 6)
label("small", "c_oled", "OLED", T_C_MACRO + 80, M_CYAN, t_hide=T_SQUASH - 6)
label("small", "c_socket", "HEADER SOCKET", T_C_MACRO + 86, t_hide=T_SQUASH - 6)

COL = {"big": dict(x=-9.5, side=-1, gap=1.8), "small": dict(x=22.8, side=+1, gap=1.7)}
for col, cfg in COL.items():
    allspecs = [sp for sp in SPECS if sp["col"] == col]
    for sp in allspecs:
        g = GROUPS[sp["g"]]
        sp["anchor"] = g.center + state_after[sp["g"]]
    phases = {}
    for sp in allspecs:
        phases.setdefault(sp["hide"], []).append(sp)
    plan = []
    for hide, specs in phases.items():     # each phase spreads on its own so labels never overlap
        specs.sort(key=lambda sp: sp["anchor"].z)
        zs = []
        for sp in specs:
            z = sp["anchor"].z
            if zs and z < zs[-1] + cfg["gap"]:
                z = zs[-1] + cfg["gap"]
            zs.append(z)
        shift = (sum(sp["anchor"].z for sp in specs) - sum(zs)) / len(zs)
        plan += [(sp, z + shift) for sp, z in zip(specs, zs)]
    for sp, z in plan:
        anchor = sp["anchor"]
        lp = Vector((cfg["x"], 0.0, z))
        txt = make_text(sp["text"], sp["size"], lp, "RIGHT" if cfg["side"] < 0 else "LEFT", sp["mat"])
        # leader runs from the anchor to just inside the text edge
        edge = Vector((cfg["x"] - cfg["side"] * -0.25, 0.0, z))
        dot, line = make_dot(anchor), make_line(anchor, edge)
        for o in (txt, dot, line):
            key_scale(o, sp["t"], sp["hide"])

# ------------------------------------------------------------------ camera captions (child of camera)
def caption(text, t0, t1, big=False):
    o = make_text(text, 0.62 if big else 0.4, (0, -2.45 if not big else -0.2, -10.0), "CENTER",
                  M_WARM if big else M_LABEL, parent=cam)
    key_scale(o, t0, t1, 10)
    return o


caption("DUMB DEVICES, SMART WORMHOLE", 10, 58, big=True)
caption("1  -  OPEN IT UP", 70, 150)
caption("2  -  EVERY PART, ONE AT A TIME", 170, 255)
caption("3  -  THEN THE BOARDS COME APART TOO", 268, 396)
caption("4  -  THE EDGE NODE IS JUST LoRa", 408, 596)
caption("5  -  AND IT ALL SNAPS BACK TOGETHER", 600, 690)
caption("NODE 1: Pi + LoRa + 433 + IR      NODE 2: just LoRa", 700, 818)

# ------------------------------------------------------------------ the LoRa link at the end
tipA = OBJ["AntennaTip"].matrix_world.translation.copy()
tipB = OBJ["AntennaTip.002"].matrix_world.translation.copy()
M_RING = emissive("LoRaRing", (0.2, 0.9, 1.0), 8.0)
M_PKT = emissive("LoRaPkt", (1.0, 0.8, 0.3), 12.0)


def ring(at, t0, n=3, gap=14, life=34, maxs=3.2):
    for i in range(n):
        o = torus_obj("Ring", 1.0, 0.03, M_RING)
        o.location = at
        o.rotation_euler = (math.radians(90), 0, 0)
        f = t0 + i * gap
        o.scale = (0.01, 0.01, 0.01)
        o.keyframe_insert("scale", frame=1)
        o.keyframe_insert("scale", frame=f)
        o.scale = (maxs, maxs, maxs)
        o.keyframe_insert("scale", frame=f + life)
        o.scale = (0, 0, 0)
        o.keyframe_insert("scale", frame=f + life + 1)


def packet(a, b, t0, dur=26):
    o = sphere_obj("Packet", 0.26, M_PKT, 16)
    o.scale = (0, 0, 0)
    o.keyframe_insert("scale", frame=1)
    o.keyframe_insert("scale", frame=t0 - 1)
    o.scale = (1, 1, 1)
    o.keyframe_insert("scale", frame=t0)
    o.location = a
    o.keyframe_insert("location", frame=t0)
    o.location = (a + b) / 2 + Vector((0, 0, 3.5))   # arc over the middle
    o.keyframe_insert("location", frame=t0 + dur // 2)
    o.location = b
    o.keyframe_insert("location", frame=t0 + dur)
    o.scale = (0, 0, 0)
    o.keyframe_insert("scale", frame=t0 + dur + 1)


for k, t in enumerate((690, 745)):
    ring(tipA, t)
    packet(tipA, tipB, t + 8)
    ring(tipB, t + 36)
    packet(tipB, tipA, t + 40)

# ------------------------------------------------------------------ camera path
SHOTS = [
    # frame, camera location, target
    (1,   (6, -36, 16),    (7.5, 0, 2.5)),
    (56,  (5, -33, 14),    (7.5, 0, 2.6)),
    (90,  (-4, -20, 12),   (0.3, 0, 3.0)),
    (150, (-7, -37, 13),   (-7.0, 0, 8.0)),
    (236, (1, -38, 15),    (-6.0, 0, 8.0)),
    (300, (-6, -38, 13),   (-6.0, 0, 8.5)),
    (370, (-8, -38, 13),   (-7.0, 0, 8.5)),
    (420, (7.5, -48, 15),  (7.5, 0, 8.0)),
    (500, (25, -32, 11),   (25.0, 0, 4.5)),
    (568, (7.5, -50, 15),  (7.5, 0, 8.0)),
    (650, (7.5, -44, 14),  (7.5, 0, 4.0)),
    (700, (6, -34, 14),    (7.5, 0, 2.8)),
    (820, (8, -31, 12),    (7.5, 0, 2.8)),
]
for f, c, t in SHOTS:
    cam.location = c
    cam.keyframe_insert("location", frame=f)
    tgt.location = t
    tgt.keyframe_insert("location", frame=f)

# ------------------------------------------------------------------ render settings
S.render.resolution_x, S.render.resolution_y = 1280, 720
S.render.resolution_percentage = 100
S.eevee.taa_render_samples = 24
S.render.image_settings.file_format = "PNG"
S.render.filepath = os.path.join(HERE, "frames", "f_")

bpy.ops.wm.save_as_mainfile(filepath=os.path.join(HERE, "wormhole_video.blend"))

if "--stills" in ARGS:
    frames = [int(x) for x in ARGS[ARGS.index("--stills") + 1].split(",")]
    S.render.resolution_percentage = 50
    os.makedirs(os.path.join(HERE, "stills"), exist_ok=True)
    for f in frames:
        S.frame_set(f)
        S.render.filepath = os.path.join(HERE, "stills", "s_%04d.png" % f)
        bpy.ops.render.render(write_still=True)
if "--render" in ARGS:
    os.makedirs(os.path.join(HERE, "frames"), exist_ok=True)
    S.render.use_overwrite = False
    bpy.ops.render.render(animation=True)
