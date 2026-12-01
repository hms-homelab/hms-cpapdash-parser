#!/usr/bin/env python3
"""Golden files for PrismaCardWriter (SDD-015), written independently of it.

The C++ writer and this script each build the same synthetic Bluetooth-only
prisma night from the same rule (below) and the layout SDD-015 section 3
documents; tests/test_prisma_writer.cpp compares the writer's tree to these
files byte for byte. Two implementations agreeing is the point: a slip in
either shows as a diff.

Everything is synthetic: the serial 12345678 is not a machine, the JSON
strings are made up, the night is in January 2030.

    python3 make_writer_golden.py      # writes ../writer/
"""

import calendar
import os

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "writer")

SERIAL = "12345678"
FOLDER = SERIAL.rjust(10, "0")

CONFIGURATION = (
    '{"version":"1.10.7","acfl":0,"devid":"0x92","date":"1894660000","hash":"key-1894660000",'
    '"dev": {"setversion":"1.10.7","fwversion":"9.99.0000","fwname":"synthetic","fwhash":"0000000",'
    '"sn":"0xbc614e","hwsn":"0x1","devid":"0x92","extwdev":"0x3","hwversion":"1"},'
    '"cfg": {"1":146,"5":0,"6":2,"7":400,"8":2000,"9":400,"10":2000,"11":400,"12":400,"13":0,'
    '"14":0,"15":1,"16":3,"17":1,"18":0,"19":0,"21":15,"38":1300},"crc": "0x00000000"}'
)
STATISTICS = (
    '{"version":"1.2.4","date":"1894622400","hash":"1894680000","dev": {"sn":"0xbc614e"},'
    '"use": {"1":6,"2":0,"3":6,"4":7,"31":1894680000},"days": [{"day": {"5":1894662605,"6":6,'
    '"17":0,"18":0}}],"crc": "0x00000000"}'
)
BUNDLE = ('{"configuration": "<synthetic>", "statistics": "<synthetic>", '
          '"signature": "c3ludGhldGlj", "certificate": "synthetic"}')

RUN1_START = calendar.timegm((2030, 1, 14, 23, 10, 5))   # machine wall clock as epoch
RUN2_START = calendar.timegm((2030, 1, 15, 2, 40, 0))


def values(i):
    """The synthetic live line at second i of its run: P (hPa x 100), BF, LFM."""
    return 400 + 10 * (i % 7), 12 + i % 5, i % 9


def field(v, w):
    return str(v)[:w].ljust(w).encode("ascii")


def right(v, w):
    return str(v)[:w].rjust(w).encode("ascii")


# (label, transducer, unit, pmin, pmax, dmin, dmax, spr, width), SDD-015 3.2 / W3
CHANNELS = [
    ("Pressure", "Transducer Pressure", "hPa", "0.0", "25.5", 0, 255, 2, 1),
    ("LeakFlowBreath", "Transducer LeakFlowBreathMean", "l/min", "0.0", "255.0", 0, 255, 1, 1),
    ("BreathFrequency", "Transducer BreathFrequency", "bpm", "-128.000", "127.0000", -128, 127, 1, 1),
]


def wmedf(start, rows):
    import time
    g = time.gmtime(start)
    ns = len(CHANNELS)
    h = b""
    h += field("1", 8) + field("Patient Name", 80)
    h += field("Recording start at      %02d.%02d.%04d %02d:%02d:%02d" %
               (g.tm_mday, g.tm_mon, g.tm_year, g.tm_hour, g.tm_min, g.tm_sec), 80)
    h += field("%02d.%02d.%02d" % (g.tm_mday, g.tm_mon, g.tm_year % 100), 8)
    h += field("%02d.%02d.%02d" % (g.tm_hour, g.tm_min, g.tm_sec), 8)
    h += field(256 + 256 * ns, 8) + right("#s", 44) + field(len(rows), 8) + field("1", 8)
    h += field(ns, 4)
    for idx, w in ((0, 16), (1, 80), (2, 8), (3, 8), (4, 8), (5, 8), (6, 8)):
        h += b"".join(field(c[idx], w) for c in CHANNELS)
    h += b"".join(field("None", 80) for _ in CHANNELS)
    h += b"".join(field(c[7], 8) for c in CHANNELS)
    h += b"".join(right("#%d" % c[8], 32) for c in CHANNELS)
    assert len(h) == 256 + 256 * ns
    body = bytearray()
    for p, bf, lfm in rows:
        d = round(p / 10)
        body += bytes([d, d, lfm & 0xFF, bf & 0xFF])
    return h + bytes(body)


def event(start, end_tenths):
    cfg = dict(kv.split(":") for kv in
               CONFIGURATION.split('"cfg": {')[1].split("}")[0].replace('"', "").split(","))
    lines = ['<?xml version="1.0" encoding="utf-8"?>',
             "<!-- started %d -->" % (start - 12 * 3600),
             "<!-- written from Bluetooth: no flow, no timed events -->",
             "<desc>"]
    for pid in (6, 9, 10, 11, 12, 13, 16, 17, 18, 19, 13, 14, 15, 21, 38):
        if str(pid) in cfg:
            lines.append('<DeviceEvent  DeviceEventID="0" Time="0" ParameterID="%d" NewValue="%s"/>'
                         % (pid, cfg[str(pid)]))
    lines.append('<RespEvent RespEventID = "1230" EndTime = "1" Duration = "10" Pressure = "0" Strength = "0"/>')
    lines.append('<RespEvent RespEventID = "1231" EndTime = "%d" Duration = "10" Pressure = "0" Strength = "1"/>'
                 % end_tenths)
    return ("\n".join(lines) + "\n</desc>").encode("ascii")


def held(seconds):
    """Rows for consecutive seconds, a missing second taking the one before (W9, W11)."""
    first, last = seconds[0], seconds[-1]
    have = set(seconds)
    rows, cur = [], None
    for s in range(first, last + 1):
        if s in have:
            cur = values(s)
        rows.append(cur)
    return rows


def main():
    files = {}
    base = "%s/20300114/9000/" % FOLDER
    # Run 1: 300 whole seconds; the stop heard 0.4 s into the next second.
    rows = held(list(range(0, 300)))
    files[base + "signal_900.wmedf"] = wmedf(RUN1_START, rows)
    files[base + "event_900.xml"] = event(RUN1_START, 3004)
    # Run 2: the cloud's even seconds only, 0..238, then a 16 s gap (> 10: a new
    # file), then 254..312; the stop never heard.
    a = list(range(0, 239, 2))
    b = list(range(254, 313, 2))
    rows = held(a)
    files[base + "signal_901.wmedf"] = wmedf(RUN2_START, rows)
    files[base + "event_901.xml"] = event(RUN2_START, len(rows) * 10)
    rows = held(b)
    files[base + "signal_902.wmedf"] = wmedf(RUN2_START + 254, rows)
    files[base + "event_902.xml"] = event(RUN2_START + 254, len(rows) * 10)
    files["config.pscfg"] = CONFIGURATION.encode()
    files["statistic.psstat"] = STATISTICS.encode()
    files["Upload_%s.pscloud" % SERIAL] = BUNDLE.encode()
    for rel, data in files.items():
        p = os.path.join(OUT, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as fh:
            fh.write(data)
        print("  %s  %d bytes" % (rel, len(data)))


if __name__ == "__main__":
    main()
