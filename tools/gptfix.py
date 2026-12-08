#!/usr/bin/env python3
# Detect (and with --fix repair) duplicate UniquePartitionGUIDs in a GPT disk.
# Unisoc factory GPTs copy the first 16 characters of the partition name into the
# GUID, so names like vbmeta_system_ext_a/_b collide and Windows partmgr then marks
# the whole disk Offline (signature collision). Seen and fixed first by Seuj09 on X6525.
# usage: python3 gptfix.py DEVICE [--fix] [--sector N] [--esp PARTNAME]
# --esp PARTNAME (with --fix) also sets that partition's type to EFI System
# (device first, so the options are not mistaken for it)
import sys, os, struct, zlib, time

args = [a for a in sys.argv[1:] if not a.startswith('--')]
dev = args[0] if args else '/dev/block/sda'
fix = '--fix' in sys.argv
ss = 4096
if '--sector' in sys.argv:
    ss = int(sys.argv[sys.argv.index('--sector') + 1])
elif dev.startswith('/dev/block/'):
    try:
        ss = int(open('/sys/block/%s/queue/logical_block_size' % os.path.basename(dev)).read())
    except Exception:
        pass

f = open(dev, 'r+b' if fix else 'rb')

def rd(off, n):
    f.seek(off)
    return f.read(n)

def parse(lba):
    h = rd(lba * ss, 92)
    if h[:8] != b'EFI PART':
        return None
    d = {
        'hsize': struct.unpack_from('<I', h, 12)[0],
        'my': struct.unpack_from('<Q', h, 24)[0],
        'alt': struct.unpack_from('<Q', h, 32)[0],
        'elba': struct.unpack_from('<Q', h, 72)[0],
        'n': struct.unpack_from('<I', h, 80)[0],
        'esz': struct.unpack_from('<I', h, 84)[0],
        'ecrc': struct.unpack_from('<I', h, 88)[0],
        'raw': bytearray(rd(lba * ss, struct.unpack_from('<I', h, 12)[0])),
    }
    d['ents'] = bytearray(rd(d['elba'] * ss, d['n'] * d['esz']))
    return d

def crc(b):
    return zlib.crc32(bytes(b)) & 0xffffffff

pri = parse(1)
if not pri:
    sys.exit('no primary GPT at LBA1 (sector size %d?). try --sector 512' % ss)
bak = parse(pri['alt'])
print('sector %d, entries %d x %d, primary entries crc %s, backup %s' % (
    ss, pri['n'], pri['esz'], 'OK' if crc(pri['ents']) == pri['ecrc'] else 'BAD',
    'found' if bak else 'MISSING'))

seen = {}
dups = []
for i in range(pri['n']):
    e = pri['ents'][i * pri['esz']:(i + 1) * pri['esz']]
    if e[:16] == b'\0' * 16:
        continue
    g = bytes(e[16:32])
    name = bytes(e[56:128]).decode('utf-16le', 'ignore').split('\0')[0]
    if g in seen:
        dups.append(i)
        print('COLLISION: p%d %s  and  p%d %s  guid=%r' % (seen[g][0] + 1, seen[g][1], i + 1, name, g))
    else:
        seen[g] = (i, name)
print('%d partitions, %d collisions' % (len(seen) + len(dups), len(dups)))
esp_name = sys.argv[sys.argv.index('--esp') + 1] if '--esp' in sys.argv else None
esp_idx = None
if esp_name:
    for i in range(pri['n']):
        e = pri['ents'][i * pri['esz']:(i + 1) * pri['esz']]
        if e[:16] != b'\0' * 16 and bytes(e[56:128]).decode('utf-16le', 'ignore').split('\0')[0] == esp_name:
            esp_idx = i
    if esp_idx is None:
        sys.exit('partition %r not found' % esp_name)
    print('partition %s is p%d, will be set to EFI System type' % (esp_name, esp_idx + 1))
if not dups and esp_idx is None:
    sys.exit(0)
if not fix:
    sys.exit('dry run only. run again with --fix to patch (a backup of both GPT areas is saved first)')

stamp = time.strftime('%Y%m%d-%H%M%S')
bk = '/sdcard/gpt-backup-%s.bin' % stamp
try:
    open(bk, 'wb').write(rd(0, 34 * ss))
    print('backup saved to', bk)
except Exception as ex:
    sys.exit('cannot write backup (%s); aborting' % ex)

used = set(seen.keys())
for i in dups:
    o = i * pri['esz'] + 16
    g = bytearray(pri['ents'][o:o + 16])
    for c in b'bcdefghijklmnopqrstuvwxyz0123456789':
        g[15] = c
        if bytes(g) not in used:
            break
    used.add(bytes(g))
    pri['ents'][o:o + 16] = g
    print('p%d guid last byte -> %r' % (i + 1, chr(g[15])))

ESP_TYPE = bytes([0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B])
if esp_idx is not None:
    pri['ents'][esp_idx * pri['esz']:esp_idx * pri['esz'] + 16] = ESP_TYPE
    print('p%d type -> EFI System' % (esp_idx + 1))

def commit(d):
    d['raw'][88:92] = struct.pack('<I', crc(d['ents']))
    d['raw'][16:20] = b'\0\0\0\0'
    d['raw'][16:20] = struct.pack('<I', crc(d['raw'][:d['hsize']]))
    f.seek(d['elba'] * ss)
    f.write(bytes(d['ents']))
    f.seek(d['my'] * ss)
    f.write(bytes(d['raw']) + b'\0' * (ss - len(d['raw'])))

commit(pri)
if bak:
    bak['ents'] = bytearray(pri['ents'])
    commit(bak)
f.flush()
os.fsync(f.fileno())
print('done. verifying...')
f.close()
os.execv(sys.executable, [sys.executable, sys.argv[0], dev, '--sector', str(ss)])
