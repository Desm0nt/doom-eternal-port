"""DOOM Eternal (id Tech 7, Switch) .resources reader: "IDCL" v12 containers.

Layout (all little endian; verified on all 96 .resources files of the Switch RomFS, update v983040):
  header 0x7c bytes
    +0x00 'IDCL'  +0x04 u32 version (12)  +0x08 u32 flags (0)  +0x0c u32 numSegments (1)
    +0x10 u64 segmentSize (0xffffffffff)  +0x18 u64 metadataHash (0)
    +0x20 u32 numResources  +0x24 numDependencies  +0x28 numDepIndices  +0x2c numStringIndices
    +0x30 u32 numSpecialHashes  +0x34 numMetaEntries  +0x38 stringTableSize  +0x3c metaEntriesSize
    +0x40 u64 stringTableOffset  +0x48 metaEntriesOffset  +0x50 resourceEntriesOffset (0x7c)
    +0x58 u64 resourceDepsOffset  +0x60 resourceSpecialHashOffset (dep indices start here)  +0x68 dataOffset
    +0x70 u32 metadata end (string indices end)
  entries @resourceEntriesOffset, numResources x 0x90:
    +0x00 i64 type (index into this entry's strings)  +0x08 i64 name  +0x10 i64 desc (-1)
    +0x18 u64 depIndices  +0x20 u64 strings (first index into the string-index array)
    +0x28 u64 specialHashes  +0x30 u64 metaEntries
    +0x38 u64 dataOffset (absolute in file)  +0x40 u64 dataSize  +0x48 u64 uncompressedSize
    +0x50 u64 dataCheckSum  +0x58 u64 generationTimeStamp  +0x60 u64 defaultHash
    +0x68 u32 version  +0x6c u32 flags  +0x70 u8 compMode  +0x71 u8 reserved  +0x72 u16 variation
    +0x74 u32 reserved  +0x78 u64 reservedForVariations
    +0x80 u16 numStrings, numSources, numDependencies, numSpecialHashes, numMetaEntries, pad[6]
  string table @stringTableOffset: u64 count, u64 offsets[count], NUL-terminated strings (offsets from blob start)
  dependencies @resourceDepsOffset: numDependencies x 0x20; dep indices: u32 x numDepIndices @resourceSpecialHashOffset;
  string indices: u64 x numStringIndices right after the dep indices.  type = str[sidx[strings + type]].
Compression (compMode): 0 = stored, 2 = Oodle Kraken (raw stream, 0x8C 0x06 ...), 4 = 12-byte header + Kraken
(54 big map blobs).  Kraken is decoded with ooz (https://github.com/powzix/ooz, open source) built as
tools/ooz_dll/ooz.dll (tools/ooz_dll/build.sh).  The game itself statically links Oodle (oo2core) in main.

Usage:
  eternal_resources.py list <file.resources> [--type T] [--name GLOB]      -> TSV on stdout
  eternal_resources.py types <file.resources|romfs dir>                       -> counts per type
  eternal_resources.py extract <file.resources> <outdir> [--type T] [--name GLOB]
"""
import ctypes, fnmatch, os, struct, sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
_ooz = None


def ooz_library():
    """The Kraken decoder library: DM_OOZ_LIB, else tools/ooz_dll/ooz.dll (Windows) or tools/.runtime/libooz.so / .dylib (built by setup
    from tools/ooz with the system C++ compiler)."""
    if os.environ.get('DM_OOZ_LIB'): return Path(os.environ['DM_OOZ_LIB'])
    if os.name == 'nt': return HERE / 'ooz_dll' / 'ooz.dll'
    return HERE / '.runtime' / ('libooz.dylib' if sys.platform == 'darwin' else 'libooz.so')


def kraken(src, usize):
    global _ooz
    if _ooz is None:
        _ooz = ctypes.CDLL(str(ooz_library()))
        _ooz.ooz_decompress.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]
    dst = ctypes.create_string_buffer(usize + 64)
    n = _ooz.ooz_decompress(src, len(src), dst, usize)
    if n != usize:
        raise ValueError(f'kraken decode failed ({n} != {usize})')
    return dst.raw[:usize]


class Entry:
    __slots__ = ('type', 'name', 'off', 'size', 'usize', 'comp', 'version', 'flags', 'variation', 'hash',
                 'checksum', 'index')

    def __repr__(self):
        return f'<{self.type} {self.name} var={self.variation} {self.size}->{self.usize} c{self.comp}>'


class Resources:
    def __init__(self, path):
        self.path = Path(path)
        self.f = self.path.open('rb')
        h = self.f.read(0x7c)
        if h[:4] != b'IDCL':
            raise ValueError(f'{path}: not IDCL')
        self.version = struct.unpack_from('<I', h, 4)[0]
        (nres, ndeps, ndepidx, nstridx, nsh, nmeta, strsz, metasz) = struct.unpack_from('<8I', h, 0x20)
        (stro, metao, reso, depo, sho, self.data_off) = struct.unpack_from('<6Q', h, 0x40)
        f = self.f
        f.seek(stro)
        cnt = struct.unpack('<Q', f.read(8))[0]
        offs = struct.unpack(f'<{cnt}Q', f.read(8 * cnt))
        blob = f.read(strsz - 8 - 8 * cnt)
        strs = [blob[o:blob.index(b'\0', o)].decode('utf8', 'replace') for o in offs]
        f.seek(sho + ndepidx * 4)
        sidx = struct.unpack(f'<{nstridx}Q', f.read(8 * nstridx))
        f.seek(reso)
        raw = f.read(0x90 * nres)
        self.entries = []
        for i in range(nres):
            o = i * 0x90
            t, n, _, _, s = struct.unpack_from('<qqqQQ', raw, o)
            e = Entry()
            e.index = i
            e.type, e.name = strs[sidx[s + t]], strs[sidx[s + n]]
            e.off, e.size, e.usize, e.checksum, _, e.hash = struct.unpack_from('<6Q', raw, o + 0x38)
            e.version, e.flags = struct.unpack_from('<II', raw, o + 0x68)
            e.comp = raw[o + 0x70]
            e.variation = struct.unpack_from('<H', raw, o + 0x72)[0]
            self.entries.append(e)

    def read(self, e):
        self.f.seek(e.off)
        src = self.f.read(e.size)
        if e.comp == 0:
            return src
        if e.comp == 2:
            return kraken(src, e.usize)
        if e.comp == 4:
            return kraken(src[12:], e.usize)
        raise ValueError(f'{e}: unknown compMode {e.comp}')

    def select(self, type_=None, name=None):
        return [e for e in self.entries
                if (type_ is None or e.type == type_) and (name is None or fnmatch.fnmatchcase(e.name, name))]


def resource_files(p):
    p = Path(p)
    return [p] if p.is_file() else sorted(p.rglob('*.resources'))


def _opts(argv):
    o = {}
    for k in ('--type', '--name'):
        if k in argv:
            i = argv.index(k)
            o[k[2:]] = argv[i + 1]
            del argv[i:i + 2]
    return o


def main(argv):
    o = _opts(argv)
    cmd = argv[0]
    if cmd == 'list':
        r = Resources(argv[1])
        print('index\ttype\tname\tvariation\tcomp\tsize\tusize\toffset\tversion\tflags\thash')
        for e in r.select(o.get('type'), o.get('name')):
            print(f'{e.index}\t{e.type}\t{e.name}\t{e.variation}\t{e.comp}\t{e.size}\t{e.usize}\t{e.off:#x}\t'
                  f'{e.version}\t{e.flags}\t{e.hash:016x}')
    elif cmd == 'types':
        c, s = Counter(), Counter()
        for fn in resource_files(argv[1]):
            for e in Resources(fn).entries:
                c[e.type] += 1
                s[e.type] += e.usize
        for t, n in c.most_common():
            print(f'{n:8d} {s[t]:14d} {t}')
    elif cmd == 'extract':
        r, out = Resources(argv[1]), Path(argv[2])
        n = 0
        for e in r.select(o.get('type'), o.get('name')):
            safe = e.name.replace(':', '_').replace('$', '@').replace('=', '_').replace('*', '_').replace('?', '_')
            p = out / e.type / f'{safe}.var{e.variation}.{e.index}'
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(r.read(e))
            n += 1
        print(n, 'entries extracted to', out)
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]) if len(sys.argv) > 1 else print(__doc__))
