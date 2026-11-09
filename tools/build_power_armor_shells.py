"""Build src/PowerArmorShells.h: the hull of each power armor collision body.

The power armor skeleton's own ragdoll capsules are about half as thick as
the suit (a T-60 forearm shell reaches some 10 game units from the bone, its
capsule 5.4), so SCISSORS gives a power armor wearer's limb bodies hulls of
the suit itself. Every skinned vertex of the frame and of each armor piece
goes to the collision body that owns its dominant joint and is expressed in
that body's bind frame, which is the frame its native body moves in. Each
body gets two hulls: the bare frame, and the frame with the piece that covers
it (torso piece: pelvis and chest; arm pieces: upper arm, forearm and hand;
leg pieces: thigh, calf and foot; helmet: head). The head has no frame hull:
without a helmet the wearer's own head is the native one. A hull is the
support points of the body's vertices along 98 directions, in Havok units
(glTF metres: 64 game units = 0.9144 m).

Inputs are glTF exports (nif_mcp nif_export_gltf) of the vanilla meshes in
Fallout4 - Meshes.ba2: Actors/PowerArmor/CharacterAssets/skeleton.nif and
Frame.nif, and the six pieces of one suit from CharacterAssets/Mods.

usage: build_power_armor_shells.py <skeleton.glb> <Frame.glb> <helmet.glb>
       <torso.glb> <left arm.glb> <right arm.glb> <left leg.glb>
       <right leg.glb> <output .h>
"""
import json
import math
import struct
import sys

REGIONS = ("Helmet", "Torso", "LeftArm", "RightArm", "LeftLeg", "RightLeg")
BODIES = {
    "HEAD": "Helmet", "COM": "Torso", "Chest": "Torso",
    "LArm_UpperArm": "LeftArm", "LArm_ForeArm1": "LeftArm", "LArm_Hand": "LeftArm",
    "RArm_UpperArm": "RightArm", "RArm_ForeArm1": "RightArm", "RArm_Hand": "RightArm",
    "LLeg_Thigh": "LeftLeg", "LLeg_Calf": "LeftLeg", "LLeg_Foot": "LeftLeg",
    "RLeg_Thigh": "RightLeg", "RLeg_Calf": "RightLeg", "RLeg_Foot": "RightLeg",
}
# Joint to the collision body that carries it.
OWNER = {
    "COM": "COM", "Pelvis": "COM", "Pelvis_Armor": "COM",
    "Chest": "Chest", "Tank_Armor": "Chest", "Back_Armor": "Chest", "SPINE1": "Chest", "SPINE2": "Chest",
    "HEAD": "HEAD", "Helmet_Armor": "HEAD",
}
for side in "LR":
    for joint in ("UpperArm", "UpperArm_Armor", "UpperTwist1", "UpperTwist2", "Collarbone"):
        OWNER[f"{side}Arm_{joint}"] = f"{side}Arm_UpperArm"
    OWNER[f"{side}_Pauldron"] = f"{side}Arm_UpperArm"
    for joint in ("ForeArm1", "ForeArm2", "ForeArm3", "ForeArm_Armor"):
        OWNER[f"{side}Arm_{joint}"] = f"{side}Arm_ForeArm1"
    OWNER[f"{side}Arm_Hand"] = f"{side}Arm_Hand"
    for finger in range(1, 6):
        for joint in range(1, 4):
            OWNER[f"{side}Arm_Finger{finger}{joint}"] = f"{side}Arm_Hand"
    for joint in ("Thigh", "Thigh_Armor"):
        OWNER[f"{side}Leg_{joint}"] = f"{side}Leg_Thigh"
    for joint in ("Calf", "Calf_Armor1", "Calf_Armor2"):
        OWNER[f"{side}Leg_{joint}"] = f"{side}Leg_Calf"
    for joint in ("Foot", "Toe1"):
        OWNER[f"{side}Leg_{joint}"] = f"{side}Leg_Foot"

COMPONENT = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
WIDTH = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def load(path):
    data = open(path, "rb").read()
    length = struct.unpack_from("<I", data, 12)[0]
    return json.loads(data[20:20 + length]), data[20 + length + 8:]


def accessor(doc, binary, index):
    acc = doc["accessors"][index]
    view = doc["bufferViews"][acc["bufferView"]]
    fmt, size = COMPONENT[acc["componentType"]]
    width = WIDTH[acc["type"]]
    stride = view.get("byteStride", size * width)
    base = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    return [struct.unpack_from("<%d%s" % (width, fmt), binary, base + i * stride) for i in range(acc["count"])]


def multiply(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def local_matrix(node):
    if "matrix" in node:
        m = node["matrix"]
        return [[m[c * 4 + r] for c in range(4)] for r in range(4)]
    tx, ty, tz = node.get("translation", (0, 0, 0))
    x, y, z, w = node.get("rotation", (0, 0, 0, 1))
    s = node.get("scale", (1, 1, 1))
    r = [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
         [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
         [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]
    return [[r[i][0] * s[0], r[i][1] * s[1], r[i][2] * s[2], (tx, ty, tz)[i]] for i in range(3)] + [[0, 0, 0, 1]]


def bind_frames(doc):
    parent = {child: i for i, node in enumerate(doc["nodes"]) for child in node.get("children", [])}
    cache = {}

    def world(i):
        if i not in cache:
            cache[i] = multiply(world(parent[i]), local_matrix(doc["nodes"][i])) if i in parent else local_matrix(doc["nodes"][i])
        return cache[i]

    return {node.get("name"): world(i) for i, node in enumerate(doc["nodes"])}


def inverse_rigid(m):
    r = [[m[j][i] for j in range(3)] for i in range(3)]
    t = [-sum(r[i][k] * m[k][3] for k in range(3)) for i in range(3)]
    return [r[0] + [t[0]], r[1] + [t[1]], r[2] + [t[2]], [0, 0, 0, 1]]


def apply(m, p):
    return tuple(sum(m[i][k] * p[k] for k in range(3)) + m[i][3] for i in range(3))


def body_vertices(path, bind, region):
    """Vertices of one export, per collision body, in that body's bind frame.
    region limits the result to the bodies a piece covers; None keeps all."""
    doc, binary = load(path)
    names = [node.get("name") for node in doc["nodes"]]
    to_body = {body: inverse_rigid(bind[body]) for body in BODIES}
    result = {}
    for node in doc["nodes"]:
        if "mesh" not in node or "skin" not in node:
            continue
        skin = doc["skins"][node["skin"]]
        joints = [names[j] for j in skin["joints"]]
        inverse_binds = accessor(doc, binary, skin["inverseBindMatrices"])
        for primitive in doc["meshes"][node["mesh"]]["primitives"]:
            attributes = primitive["attributes"]
            positions = accessor(doc, binary, attributes["POSITION"])
            vertex_joints = accessor(doc, binary, attributes["JOINTS_0"])
            weights = accessor(doc, binary, attributes["WEIGHTS_0"])
            for position, indices, weight in zip(positions, vertex_joints, weights):
                k = max(range(4), key=lambda i: weight[i])
                joint = joints[indices[k]]
                body = OWNER.get(joint)
                if not body or joint not in bind or (region and BODIES[body] != region):
                    continue
                m = inverse_binds[indices[k]]
                joint_local = apply([[m[c * 4 + r] for c in range(4)] for r in range(4)], position)
                result.setdefault(body, []).append(apply(to_body[body], apply(bind[joint], joint_local)))
    return result


def directions():
    seen, result = set(), []
    for x in range(-2, 3):
        for y in range(-2, 3):
            for z in range(-2, 3):
                if not (x or y or z):
                    continue
                n = math.sqrt(x * x + y * y + z * z)
                key = (round(x / n, 6), round(y / n, 6), round(z / n, 6))
                if key not in seen:
                    seen.add(key)
                    result.append(key)
    return result


def hull(points):
    support = []
    for d in directions():
        best = max(points, key=lambda q: q[0] * d[0] + q[1] * d[1] + q[2] * d[2])
        rounded = tuple(round(v, 4) for v in best)
        if rounded not in support:
            support.append(rounded)
    return support


def main(arguments):
    if len(arguments) != 9:
        sys.exit(__doc__)
    skeleton, frame, *pieces, output = arguments
    bind = bind_frames(load(skeleton)[0])
    missing = [body for body in BODIES if body not in bind]
    if missing:
        sys.exit(f"skeleton lacks collision bones: {missing}")
    frame_vertices = body_vertices(frame, bind, None)
    frame_vertices.pop("HEAD", None)
    armored = {body: list(points) for body, points in frame_vertices.items()}
    for region, path in zip(REGIONS, pieces):
        for body, points in body_vertices(path, bind, region).items():
            armored.setdefault(body, []).extend(points)
    lines = [
        "#pragma once",
        "// Generated by tools/build_power_armor_shells.py from the vanilla power armor",
        "// frame and T-60 pieces; regenerate, never edit. Body-local Havok units.",
        "#include <array>",
        "#include <span>",
        "",
        "namespace scissors::power_armor::shells {",
        "    enum class Region : unsigned char {" + ",".join(REGIONS) + "};",
        "    struct Point {float x,y,z;};",
        "    struct Shell {const char* body;Region region;std::span<const Point> frame,armored;};",
    ]
    entries = []
    for body, region in BODIES.items():
        name = body.replace("_", "")
        for kind, source in (("Frame", frame_vertices), ("Armored", armored)):
            points = source.get(body, [])
            if not points:
                continue
            support = hull(points)
            if not 4 <= len(support) <= 252:
                sys.exit(f"{body} {kind}: {len(support)} hull points")
            lines.append(f"    inline constexpr std::array<Point,{len(support)}> k{name}{kind}{{{{" +
                         ",".join("{%.4ff,%.4ff,%.4ff}" % p for p in support) + "}};")
        frame_span = f"k{name}Frame" if body in frame_vertices else "std::span<const Point>{}"
        entries.append(f"        Shell{{\"{body}\",Region::{region},{frame_span},k{name}Armored}},")
    lines.append(f"    inline constexpr std::array<Shell,{len(entries)}> kShells{{{{")
    lines.extend(entries)
    lines.append("    }};")
    lines.append("}")
    with open(output, "w", newline="\n", encoding="ascii") as handle:
        handle.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main(sys.argv[1:])
