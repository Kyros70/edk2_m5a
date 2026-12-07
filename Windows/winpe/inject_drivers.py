import struct
import sys

import hivex


def sz(s):
    return (s + "\0").encode("utf-16le")


def child(h, parent, name):
    c = h.node_get_child(parent, name)
    if not c:
        c = h.node_add_child(parent, name)
    return c


def put(h, node, key, t, val):
    h.node_set_value(node, {"key": key, "t": t, "value": val})


def add_driver(h, cs, name, hwid, guid, cls, start):
    svc = child(h, child(h, cs, "Services"), name)
    put(h, svc, "Type", 4, struct.pack("<I", 1))
    put(h, svc, "Start", 4, struct.pack("<I", start))
    put(h, svc, "ErrorControl", 4, struct.pack("<I", 1))
    put(h, svc, "DisplayName", 1, sz(name))
    put(h, svc, "ImagePath", 2, sz("\\SystemRoot\\System32\\drivers\\" + name + ".sys"))
    cdd = child(h, child(h, cs, "Control"), "CriticalDeviceDatabase")
    dev = child(h, cdd, hwid.replace("\\", "#").lower())
    put(h, dev, "Service", 1, sz(name))
    put(h, dev, "ClassGUID", 1, sz(guid))
    put(h, dev, "Class", 1, sz(cls))
    print("registered", name, "for", hwid, "start", start)


h = hivex.Hivex(sys.argv[1], write=True)
cs = h.node_get_child(h.root(), "ControlSet001")
if not cs:
    sys.exit("ControlSet001 not found")
for spec in sys.argv[2:]:
    name, hwid, guid, cls, start = spec.split(",")
    add_driver(h, cs, name, hwid, guid, cls, int(start))
h.commit(None)
