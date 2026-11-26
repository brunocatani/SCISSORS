"""Build the SCISSORS patch for AnotherOne Brutal Death (Nexus 71356).

Brutal Death adds death lines to the vanilla Death topics in four groups,
named in each line's notes: LOUD, QUIET, SILENT and BURNT DEATH. The engine
picks one at random from every line whose conditions pass, so a head shot
screams as often as a gut shot. The patch overrides each LOUD, QUIET and
SILENT line (and the vanilla lines Brutal Death keeps, sorted by their own
notes) with one more condition pair in front of the mod's own:

    GetValue(SCISSORS_DeathVoice) == 0  OR
    GetValue(SCISSORS_DeathVoice) == <the line's group>

Conditions bind OR before AND, so the mod's own conditions still apply.
SCISSORS sets the value on an NPC from the blow that killed him
(src/DeathVoices.cpp), so a death SCISSORS did not read (fire, falls,
console) keeps the mod's random choice. BURNT DEATH lines stay as the mod
made them: its fire perk picks them.

The patch is flagged ESL (light), as Brutal Death is: its one new record,
the actor value, has a local ID in the light range (0x800), so it takes no
full plugin slot.

usage: build_brutal_death_patch.py <BrutalDeath.esp> <output .esp>
"""
import struct
import sys
import zlib

PATCH_NAME = "SCISSORS_BrutalDeath.esp"
SILENT, QUIET, LOUD = 1, 2, 3
GROUPS = {
    "SILENT DEATH": SILENT,
    "QUIET DEATH": QUIET,
    "A quick impact and death rattle, short and violent.": QUIET,
    "dying gasp": QUIET,
    "LOUD DEATH": LOUD,
    "dying scream": LOUD,
}
GET_VALUE = 14  # condition function GetValue
AVIF_LOCAL = 0x800
ESL = 0x200  # TES4 record flag: light plugin
AVIF_EDITOR_ID = "SCISSORS_DeathVoice"


class Record:
    def __init__(self, tag, flags, formid, vc, version, subs):
        self.tag, self.flags, self.formid, self.vc, self.version, self.subs = tag, flags, formid, vc, version, subs

    def get(self, tag):
        return next((raw for t, raw in self.subs if t == tag), None)

    def pack(self):
        body = bytearray()
        for tag, raw in self.subs:
            if len(raw) > 0xFFFF:
                body += b"XXXX" + struct.pack("<HI", 4, len(raw)) + tag.encode() + struct.pack("<H", 0)
            else:
                body += tag.encode() + struct.pack("<H", len(raw))
            body += raw
        return self.tag.encode() + struct.pack("<IIIII", len(body), self.flags & ~0x40000, self.formid, self.vc, self.version) + bytes(body)


class Group:
    def __init__(self, label, kind, stamp, children):
        self.label, self.kind, self.stamp, self.children = label, kind, stamp, children

    def pack(self):
        inner = b"".join(child.pack() for child in self.children)
        return b"GRUP" + struct.pack("<IIiQ", 24 + len(inner), self.label, self.kind, self.stamp) + inner

    def count(self):
        return 1 + sum(child.count() if isinstance(child, Group) else 1 for child in self.children)


def subrecords(body):
    out, pos, big = [], 0, None
    while pos + 6 <= len(body):
        tag = body[pos:pos + 4].decode("latin1")
        size = struct.unpack_from("<H", body, pos + 4)[0]
        pos += 6
        if tag == "XXXX":
            big = struct.unpack_from("<I", body, pos)[0]
            pos += size
            continue
        if big is not None:
            size, big = big, None
        out.append((tag, body[pos:pos + size]))
        pos += size
    return out


def read(path):
    data = open(path, "rb").read()

    def record_at(pos):
        tag = data[pos:pos + 4].decode("latin1")
        size, flags, formid, vc, version = struct.unpack_from("<IIIII", data, pos + 4)
        body = data[pos + 24:pos + 24 + size]
        if flags & 0x40000:
            body = zlib.decompress(body[4:])
        return Record(tag, flags, formid, vc, version, subrecords(body)), pos + 24 + size

    def walk(start, end):
        children, pos = [], start
        while pos < end:
            if data[pos:pos + 4] == b"GRUP":
                size, label, kind, stamp = struct.unpack_from("<IIiQ", data, pos + 4)
                children.append(Group(label, kind, stamp, walk(pos + 24, pos + size)))
                pos += size
            else:
                record, pos = record_at(pos)
                children.append(record)
        return children

    header, pos = record_at(0)
    return header, walk(pos, len(data))


def condition(value, avif, joined_by_or):
    # CTDA: operator and flags, 3 pad bytes, comparison value, function, pad,
    # parameter 1, parameter 2, run on (0 subject), reference, parameter 3.
    return struct.pack("<B3xfHHIIIIi", 0x01 if joined_by_or else 0x00, float(value), GET_VALUE, 0, avif, 0, 0, 0, -1)


def patched(info, avif):
    note = (info.get("NAM2") or b"").rstrip(b"\0").decode("latin1")
    group = GROUPS.get(note)
    if group is None:
        return None
    first = next((i for i, (tag, _) in enumerate(info.subs) if tag == "CTDA"), None)
    if first is None:
        first = next((i for i, (tag, _) in enumerate(info.subs) if tag in ("NAM0", "INAM")), len(info.subs))
    gate = [("CTDA", condition(0, avif, True)), ("CTDA", condition(group, avif, False))]
    return Record(info.tag, info.flags, info.formid, info.vc, info.version, info.subs[:first] + gate + info.subs[first:]), group


def filtered(nodes, avif, tally):
    """Copy of the tree with only patched lines, the topics and quests above them."""
    out = []
    pending = None  # a DIAL or QUST waiting for its children group
    for node in nodes:
        if isinstance(node, Group):
            children = filtered(node.children, avif, tally)
            if children:
                if pending is not None:
                    out.append(pending)
                out.append(Group(node.label, node.kind, node.stamp, children))
            pending = None
        elif node.tag in ("QUST", "DIAL"):
            pending = node
        elif node.tag == "INFO":
            result = patched(node, avif)
            if result:
                out.append(result[0])
                tally[result[1]] = tally.get(result[1], 0) + 1
    return out


def main():
    source, output = sys.argv[1], sys.argv[2]
    header, groups = read(source)
    masters = [raw.rstrip(b"\0").decode() for tag, raw in header.subs if tag == "MAST"] + ["BrutalDeath.esp"]
    avif = len(masters) << 24 | AVIF_LOCAL
    tally = {}
    quests = [group for group in groups if group.kind == 0 and group.label == struct.unpack("<I", b"QUST")[0]]
    top = [Group(g.label, g.kind, g.stamp, filtered(g.children, avif, tally)) for g in quests]
    sample = next(child for child in top[0].children if isinstance(child, Record))
    value = Record("AVIF", 0, avif, sample.vc, sample.version, [
        ("EDID", AVIF_EDITOR_ID.encode() + b"\0"),
        ("DESC", b"\0"),
        ("NAM0", struct.pack("<f", 0.0)),
        ("AVFL", struct.pack("<I", 0x400)),
        ("NAM1", struct.pack("<I", 8)),  # Variable, as the vanilla HoldupAV
    ])
    top.append(Group(struct.unpack("<I", b"AVIF")[0], 0, 0, [value]))
    count = sum(group.count() for group in top)
    version = struct.unpack_from("<f", header.get("HEDR"), 0)[0]
    tes4 = [("HEDR", struct.pack("<fII", version, count, AVIF_LOCAL + 1)),
            ("CNAM", b"SCISSORS\0"),
            ("SNAM", b"Brutal Death's death lines follow how SCISSORS read the killing blow. Requires AnotherOne Brutal Death.\0")]
    for name in masters:
        tes4 += [("MAST", name.encode() + b"\0"), ("DATA", struct.pack("<Q", 0))]
    plugin = Record("TES4", ESL, 0, header.vc, header.version, tes4).pack() + b"".join(group.pack() for group in top)
    with open(output, "wb") as handle:
        handle.write(plugin)
    names = {SILENT: "silent", QUIET: "quiet", LOUD: "loud"}
    print(output, len(plugin), "bytes;", ", ".join(f"{tally.get(k, 0)} {names[k]}" for k in names), "lines gated")


if __name__ == "__main__":
    main()
