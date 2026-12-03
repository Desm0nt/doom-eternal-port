#!/usr/bin/env python3
"""DOOM Eternal Mobile: from your own DOOM Eternal (Switch) dumps to the folder the app reads, in one command.

  setup                     (no file arguments, e.g. a double-click on setup.bat)
      Looks for the base game, the update v983040 and prod.keys in put-game-files-here/ (next to the setup scripts) and in
      the current directory, under any file names, and prepares everything.
  setup FILE_OR_FOLDER... [--work DIR] [--push [SERIAL]] [--dry-run] [--yes] [--keep-nsp] [--skip-shaders] [--jobs N]
        [--steps exefs,patch,romfs,shaders]
      The same with explicit files (or folders to search), in any order. Packages: NSP, NSZ, XCI, XCZ, also split dumps
      (a folder of 00, 01, ... parts, or name.xc0 / name.ns0 with .xc1 ... next to it); one package may hold both the base
      game and the update. Base and update are told apart by the title id in their content meta (CNMT), not by the name.
      DLC packages may be there too: they only hold licences (the DLC content is in the update) and are not needed.
      Steps: ExeFS of the update (build id checked) -> offline patch (dm/tools/patch_nso.py, DM_TARGET=android) -> RomFS
      (base + update merged, IVFC hashes verified while reading, every file's SHA-256 then compared with
      tools/eternal_expected.json) -> shader translation (the game's own NVN shaders from the RomFS -> Vulkan SPIR-V
      bundles) -> the phone folder <work>/DOOM Eternal Mobile/{romfs, dm/out, dm/shaders} and last dm/setup-stamp.json.
      Every step is skipped when its output is already complete; delete an output to redo its step. --dry-run identifies
      the inputs, checks the tools and the free space and prints the plan. --yes answers yes to every question.
  setup check [FILE_OR_FOLDER...] [--work DIR]
      Report the tools, the game files found, what has been prepared and the next step. Changes nothing.
  setup push [SERIAL] [--work DIR]
      Copy <work>/DOOM Eternal Mobile to /sdcard/Download/DOOM Eternal Mobile on the phone over adb (only missing /
      size-mismatched files, so an interrupted push resumes) and grant org.doometernal.port "All files access".

Supported: DOOM Eternal for Nintendo Switch, base 0100B1A00D8CE000 + update 0100B1A00D8CE800 v983040 (main build id
3aaa4d3e5a1a0f88...). Packages and keys are only read, never copied, uploaded or written anywhere; the keys stay in memory.
Compressed packages (NSZ / XCZ) get their program expanded to plain NSPs in <work>/nsp (needed for the RomFS); those are
deleted afterwards unless --keep-nsp. Default work directory: $DM_ETERNAL_WORK or <repository>/work.
The shader step needs the .NET 10 SDK (taken from DOTNET, tools/.runtime/dotnet, ~/.dotnet or PATH; when missing, setup
offers a private copy in tools/.runtime/dotnet) and the Kraken decoder (tools/ooz_dll/ooz.dll on Windows; on Linux / macOS
x86-64 setup builds tools/.runtime/libooz.so from tools/ooz with the system C++ compiler). Temporary files and NuGet packages
go into the work folder / tools/.runtime, nothing system-wide.
No texture (ASTC) step: on GPUs without BC the app converts BC textures to ASTC 4x4 on the GPU while loading them
(docs: port-kb TEX-18 / TEX-25), so nothing has to be prepared on the PC.
"""
import argparse, hashlib, json, os, re, shutil, struct, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
RUNTIME = TOOLS / '.runtime'
DROP = ROOT / 'put-game-files-here'
sys.path.insert(0, str(TOOLS))
# the game tree (dm/: patcher, shader translator, Ryujinx): DM_ETERNAL_DM, else <repository>/dm, else <repository>/src/dm
DM = Path(os.environ['DM_ETERNAL_DM']) if os.environ.get('DM_ETERNAL_DM') else next((p for p in (ROOT / 'dm', ROOT / 'src' / 'dm') if p.is_dir()), ROOT / 'dm')

BASE_TID, UPDATE_TID, UPDATE_VERSION = 0x0100B1A00D8CE000, 0x0100B1A00D8CE800, 983040
BUILD_ID = '3aaa4d3e5a1a0f88aebdb473568ed36d'
APP_ID, FOLDER = 'org.doometernal.port', 'DOOM Eternal Mobile'
PHONE_DIR = f'/sdcard/Download/{FOLDER}'
APK_URL = 'the Releases page of this repository (DOOM-Eternal-Mobile-v<version>-arm64.apk)'
MODULE_FILES = [f'{m}.{e}' for m in ('main', 'sdk') for e in ('patched.bin', 'fixups.tsv', 'gates.tsv')]
PY_PACKAGES = (('cryptography', 'decrypting your packages'), ('zstandard', 'NSZ / XCZ input'), ('lz4', 'NSO modules'),
               ('capstone', 'the offline patcher'))
PKG_RE = re.compile(r'\.(nsp|nsz|xci|xcz|xc0|ns0)$', re.I)
META_TYPES = {0x80: 'base game', 0x81: 'update', 0x82: 'DLC', 0x83: 'delta update'}
GB = 2**30
ROMFS_BYTES = 34 * GB           # the merged RomFS is 33.2 GiB (642 files)
SMALL_BYTES = 3 * GB            # ExeFS, patched modules, shader records and metadata, translator build, NuGet packages, the pack
WIN = os.name == 'nt'
RUN_SETUP = 'run setup (double-click setup.bat on Windows, ./setup.sh on Linux / macOS)'
EXPECTED = TOOLS / 'eternal_expected.json'

# The shader pack recipe (the pack the port is tested with): exact arithmetic (XLATE_REDUCED=0: NoContraction on FP add / mul as
# Maxwell does), texture / sampler pool mirrors of 65536 (eternal_shaders_xgs.py pins it), the 3758 live retail keys, the geometry
# interface compaction, and a bounded retry loop in the particle shaders that hung the GPU (hangfix: spv_loop_guard.py, mode
# 'retry' = only innermost atomic retry loops, own counter per loop, exit after 1 << 20 back edges).
LOOP_GUARD_KEYS = ('1270ae08c5aeffb7', '4222767e374d7344', '5122d0cc85c6e610', '6ea607a51808da91', '758d0b16f7c909cc',
                   '97dda6a6925375a5', 'a1a71405ffef8398', 'b5534bdbcd262596', 'f16d2ea23af6292a')
SHADER_ENV = {'XLATE_REDUCED': '0', 'XLATE_LOOP_GUARD': ','.join(LOOP_GUARD_KEYS), 'XLATE_LOOP_GUARD_MODE': 'retry',
              'XLATE_LOOP_GUARD_CAP': str(1 << 20)}
SHADER_SOURCES = [TOOLS / n for n in ('eternal_resources.py', 'eternal_shaders.py', 'eternal_shader_jobs.py',
                                      'eternal_shaders_xgs.py', 'build_dmsh_xlate_eternal.py')]
SHADER_DM_SOURCES = ['gfx/tools/dmsh_vk_eternal.py', 'gfx/tools/dmsh_vk.py', 'gfx/tools/pack_game_shaders.py', 'gfx/tools/spv_loop_guard.py',
                     'gfx/tools/dmsh_xlate_eternal/Program.cs', 'gfx/tools/dmsh_xlate_eternal/dmsh_xlate.csproj']
LIVE_KEYS_MIN = 3700            # 3758 live retail keys; fewer bundles = an incomplete pack

STAGES = [('Finding and checking your game files', 'a few seconds'),
          ('Checking the tools and the free space', 'seconds; the first time also the .NET download'),
          ('Extracting the game program (ExeFS)', '1-3 min'),
          ('Patching the program for Android', '2-6 min'),
          ('Extracting the game data (RomFS, 33 GB)', '30-90 min, longest with NSZ / XCZ'),
          ('Translating the shaders', '15-40 min; the first run also downloads build packages from NuGet')]


class Fail(Exception):
    pass


GAME_FILES, GAME_FILES_COMPONENTS = 1, {'patches': 1, 'shaders': 1, 'romfs': 1}


def setup_version():
    for p in (DM / 'android' / 'eternal' / 'VERSION', ROOT / 'VERSION'):
        try: return p.read_text(encoding='utf-8').strip()
        except OSError: continue
    return 'unknown'


def say(msg): print(f'== {msg}', flush=True)


def stage(n):
    name, est = STAGES[n - 1]
    print(f'\n[{n}/{len(STAGES)}] {name}' + (f'  (usually {est})' if est else ''), flush=True)
    return time.monotonic()


def took(t0):
    s = int(time.monotonic() - t0)
    return f'{s // 60} min {s % 60:02d} s' if s >= 60 else f'{s} s'


def gb(n): return f'{n / GB:.1f} GB'


def ask(question, yes, person_only=False):
    """Yes / no question, default yes. --yes (or DM_SETUP_YES=1) answers it, except with person_only (only a person at the terminal
    may answer); without a terminal the answer is no."""
    if not person_only and (yes or os.environ.get('DM_SETUP_YES') == '1'):
        print(f'{question} [Y/n] y (--yes)'); return True
    if not (sys.stdin and sys.stdin.isatty()):
        print(f'{question} [Y/n] -> no (no terminal to ask; run with --yes to accept)'); return False
    try:
        if person_only:   # default no: an empty answer (Enter, or NUL on Windows, which isatty() reports as a terminal) never copies
            return input(f'{question} [y/N] ').strip().lower() in ('y', 'yes', 'д', 'да')
        return input(f'{question} [Y/n] ').strip().lower() in ('', 'y', 'yes', 'д', 'да')
    except EOFError:
        return False


class Progress:
    """One updating console line, at most a few times per second."""
    def __init__(self): self.t = 0.0

    def __call__(self, text, final=False):
        now = time.monotonic()
        if final or now - self.t > 0.5:
            self.t = now
            print(f'\r  {text}    ', end='\n' if final else '', flush=True)


def expected():
    try: return json.loads(EXPECTED.read_text(encoding='utf-8'))
    except (OSError, ValueError): raise Fail(f'{EXPECTED} is missing or damaged (part of this repository: download it again)')


def sha_file(p, bar=None, done=None):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        while True:
            b = f.read(1 << 24)
            if not b: break
            h.update(b)
            if bar and done is not None: done[0] += len(b); bar(f'checked {gb(done[0])}')
    return h.hexdigest()


def tree_digest(files):
    # line endings do not count: the same sources checked out by git with CRLF (Windows, core.autocrlf) or LF must give the same recipe,
    # else a finished shader pack looks unfinished in another checkout of the same commit
    h = hashlib.sha256()
    for p in files:
        h.update(str(p.name).encode() + b'\0')
        try: h.update(Path(p).read_bytes().replace(b'\r\n', b'\n'))
        except OSError: h.update(b'missing')
    return h.hexdigest()[:16]


def shader_recipe():
    """What the shader pack depends on: this setup's recipe, the release tools and the game tree's translator sources."""
    files = SHADER_SOURCES + sorted((TOOLS / 'dmsh_xlate_eternal_patches').glob('*')) + [DM / r for r in SHADER_DM_SOURCES]
    return tree_digest(files) + '-' + hashlib.sha256(json.dumps(SHADER_ENV, sort_keys=True).encode()).hexdigest()[:8]


class Layout:
    def __init__(self, work):
        self.work = Path(work).resolve()
        self.phone = self.work / FOLDER
        self.romfs, self.out, self.shaders = self.phone / 'romfs', self.phone / 'dm' / 'out', self.phone / 'dm' / 'shaders'
        self.exefs, self.nsp = self.work / 'exefs-update', self.work / 'nsp'
        self.nx, self.jobs, self.meta = self.work / 'shaders-nx', self.work / 'shaders-jobs', self.work / 'shaders-meta'
        self.xlate = self.work / 'build' / 'dmsh_xlate_eternal'
        self.pack_tmp = self.work / 'shaders-pack'
        self.romfs_manifest = self.work / 'romfs-manifest.json'
        self.romfs_check = self.work / 'romfs-check.json'
        self.stamp = self.phone / 'dm' / 'setup-stamp.json'
        self.tmp = self.work / 'tmp'

    def exefs_ok(self):
        if build_id(self.exefs / 'main') != BUILD_ID: return False
        ex = expected()['exefs']
        return all((self.exefs / n).is_file() and (self.exefs / n).stat().st_size == ex[n][0] for n in ('main', 'sdk'))

    def out_ok(self):
        # complete AND made by the patcher in this checkout (build_src.sha256, written by patch_nso.py, lists the patcher sources' hashes)
        if not all((self.out / f).is_file() for f in MODULE_FILES): return False
        try: rec = dict(reversed(l.split()) for l in (self.out / 'build_src.sha256').read_text().splitlines() if l.strip())
        except (OSError, ValueError): return False
        for name in ('patch_nso.py', 'nso_code.py'):
            src = DM / 'tools' / name
            if not src.is_file(): continue
            # patch_nso.py hashes its raw bytes: accept the same source with the other line endings (a CRLF / LF checkout of one commit)
            raw = src.read_bytes(); lf = raw.replace(b'\r\n', b'\n')
            if rec.get(name) not in {hashlib.sha256(b).hexdigest() for b in (raw, lf, lf.replace(b'\n', b'\r\n'))}: return False
        return True

    def romfs_ok(self):
        # extracted (manifest written last) and every file checked against tools/eternal_expected.json (romfs-check.json)
        try: chk = json.loads(self.romfs_check.read_text())
        except (OSError, ValueError): return False
        return self.romfs_manifest.is_file() and self.romfs.is_dir() and chk.get('ok') is True

    def shader_count(self):
        return len(list(self.shaders.glob('*.xgs'))) if self.shaders.is_dir() else 0

    def shaders_ok(self):
        try: st = json.loads((self.shaders / '_setup.json').read_text())
        except (OSError, ValueError): return False
        return st.get('recipe') == shader_recipe() and self.shader_count() >= LIVE_KEYS_MIN

    def complete(self):
        return self.out_ok() and self.romfs_ok() and self.shaders_ok()


def write_stamp(L):
    """<phone>/dm/setup-stamp.json: what this setup made (the DOOM 2016 format; written last and only for a complete folder)."""
    import datetime
    try: patcher = (L.out / 'build_src.sha256').read_text().split()[0]
    except (OSError, IndexError): patcher = ''
    data = {'format': 'dm-setup-stamp', 'schema': 1, 'game': 'eternal', 'game_files': GAME_FILES, 'components': GAME_FILES_COMPONENTS,
            'setup': setup_version(), 'build_id': BUILD_ID, 'patcher_sha256': patcher, 'shader_recipe': shader_recipe(),
            'made': datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')}
    tmp = L.stamp.with_name(L.stamp.name + '.part')
    tmp.write_text(json.dumps(data, indent=1) + '\n', encoding='utf-8')
    tmp.replace(L.stamp)
    print(f'  game-files stamp: {L.stamp}')


def build_id(nso):
    try:
        with open(nso, 'rb') as f:
            h = f.read(0x60)
    except OSError:
        return None
    return h[0x40:0x50].hex() if h[:4] == b'NSO0' else None


def free_bytes(path):
    p = Path(path)
    while not p.exists() and p != p.parent: p = p.parent
    return shutil.disk_usage(p).free


def folder_bytes(path):
    return sum(p.stat().st_size for p in Path(path).rglob('*') if p.is_file()) if Path(path).is_dir() else 0


# ---------------------------------------------------------------- finding the inputs
def looks_like_keys(p):
    """A small text file with header_key = ... (prod.keys, also prod.keys.txt / keys.txt)."""
    try:
        if not p.is_file() or p.stat().st_size > 1 << 20 or PKG_RE.search(p.name): return False
        return re.search(r'^\s*header_key\s*=\s*[0-9a-fA-F]{64}\s*$', p.read_text(errors='replace'), re.M | re.I) is not None
    except OSError:
        return False


def is_package_path(p):
    from content_reader import split_parts
    if p.is_dir(): return bool(split_parts(p))
    return bool(PKG_RE.search(p.name))


def search(folders, depth=0):
    """Packages and key files inside the folders; `depth` levels of subfolders are searched too."""
    pkgs, keys = [], []
    for d in folders:
        try:
            items = sorted(d.iterdir(), key=lambda q: q.name.lower()) if d.is_dir() else []
        except OSError:
            continue
        for p in items:
            try:
                if is_package_path(p): pkgs.append(p)
                elif p.is_file() and looks_like_keys(p): keys.append(p)
                elif p.is_dir() and depth > 0:
                    p2, k2 = search([p], depth - 1); pkgs += p2; keys += k2
            except OSError:
                continue
    return pkgs, keys


def unique(paths):
    seen, out = set(), []
    for p in paths:
        r = str(Path(p).resolve()).lower() if WIN else str(Path(p).resolve())
        if r not in seen: seen.add(r); out.append(Path(p))
    return out


def gather(args):
    """(packages, key files, where we looked) from explicit paths, or from put-game-files-here/ and the current directory."""
    if args:
        pkgs, keys, folders = [], [], []
        for a in map(Path, args):
            if not a.exists(): raise Fail(f'not found: {a}')
            if a.is_dir() and not is_package_path(a): folders.append(a)
            elif a.is_file() and looks_like_keys(a): keys.append(a)
            elif a.is_file() and a.name.lower() in ('title.keys', 'dev.keys'):
                raise Fail(f'{a}: this is {a.name}; setup needs prod.keys (the console keys, with header_key in it)')
            else: pkgs.append(a)
        p2, k2 = search(folders)
        return unique(pkgs + p2), unique(keys + k2), folders or [Path.cwd()]
    folders = unique([DROP, Path.cwd()])
    p1, k1 = search([DROP], depth=2)
    p2, k2 = search([Path.cwd()])
    return unique(p1 + p2), unique(k1 + k2), folders


class Title:
    """One content meta (CNMT) found in a package."""
    def __init__(self, pkg, tid, version, mtype, contents):
        self.pkg, self.tid, self.version, self.mtype = pkg, tid, version, mtype
        self.contents = contents
        prog = [c for c in contents if c[1] == 1]
        self.program = None
        self.program_size = prog[0][2] if prog else 0
        self.program_id = prog[0][0] if prog else '?'
        if prog:
            for ext in ('.nca', '.ncz'):
                if prog[0][0] + ext in pkg.names: self.program = prog[0][0] + ext

    @property
    def compressed(self): return bool(self.program) and self.program.endswith('.ncz')

    def describe(self):
        game = 'DOOM Eternal ' if self.tid >> 16 == BASE_TID >> 16 else ''
        return f"{game}{META_TYPES.get(self.mtype, f'type {self.mtype:#x}')} {self.tid:016X} v{self.version}"


class Scanned:
    def __init__(self, path, kind, names, titles):
        self.path, self.kind, self.names, self.titles = path, kind, names, titles


def cnmt_titles(pkg_scanned, data, o):
    tid, ver = struct.unpack_from('<QI', data, o)
    mtype = data[o + 12]
    ext, count = struct.unpack_from('<HH', data, o + 14)
    contents = []
    for i in range(count):
        r = o + 0x20 + ext + i * 0x38
        contents.append((data[r + 0x20:r + 0x30].hex(), data[r + 0x36], int.from_bytes(data[r + 0x30:r + 0x35], 'little')))
    return Title(pkg_scanned, tid, ver, mtype, contents)


def scan(path, keys):
    """Container kind and every content meta in a package. Errors become Fail with a plain explanation."""
    from content_reader import Package, Nca
    try:
        p = Package(path, keys)
    except (ValueError, AssertionError, OSError, struct.error) as e:
        why = '' if str(e).startswith('not an NSP') else f' ({e or "unknown layout"})'
        raise Fail(f'{path.name}: not an NSP / NSZ / XCI / XCZ package, or a damaged one{why}')
    try:
        names = {n for n, _, _ in p.entries}
        packed = any(n.endswith('.ncz') for n in names)
        kind = ('XCZ' if packed else 'XCI') if p.kind == 'xci' else ('NSZ' if packed else 'NSP')
        sc = Scanned(path, kind, names, [])
        for name, o, n in p.entries:
            if not name.endswith('.nca'): continue
            nca = Nca(p, name, o, n)
            if nca.type != 1: continue
            data, ents = nca.sections[0].pfs()
            for cname, co, _ in ents:
                if cname.endswith('.cnmt'): sc.titles.append(cnmt_titles(sc, data, co))
        return sc
    except KeyError as e:
        k = e.args[0] if e.args else '?'
        raise Fail(f'{path.name}: your prod.keys has no {k}. Dump the keys again from your own console with an up-to-date '
                   'Lockpick_RCM (keys from an older firmware lack the newer key generations).')
    except ValueError as e:
        raise Fail(f'{path.name}: {e}')
    except AssertionError:
        raise Fail(f'{path.name}: the content does not decrypt with this prod.keys (wrong or damaged keys, or a damaged dump)')
    finally:
        p.close()


def resolve(pkgs, key_files, show=True):
    """Identify every package; returns (base Title, update Title, keys path). Fails with what was found otherwise."""
    if not key_files:
        raise Fail('prod.keys not found. Put the prod.keys of your own console next to the game files '
                   '(dump it with Lockpick_RCM on your Switch).')
    if not pkgs:
        raise Fail('no game packages found (NSP / NSZ / XCI / XCZ).')
    scanned, keys, last = [], None, None
    for kf in sorted(key_files, key=lambda k: k.name.lower() != 'prod.keys'):
        try:
            scanned = [scan(p, kf) for p in pkgs]; keys = kf; break
        except Fail as e:
            last = e
    if keys is None: raise last
    titles = [t for s in scanned for t in s.titles]
    if show:
        print(f'  keys: {keys.name}')
        for s in scanned:
            print(f'  {s.path.name}: {s.kind}, ' + (', '.join(t.describe() for t in s.titles) or 'no content meta'))
        if any(t.mtype == 0x82 for t in titles):
            print('  (DLC packages: not needed - their content is part of the update; they are ignored)')
    found = '; '.join(f'{s.path.name}: ' + (', '.join(t.describe() for t in s.titles) or 'nothing') for s in scanned)
    titles.sort(key=lambda t: t.program is None)
    base = next((t for t in titles if t.tid == BASE_TID and t.mtype == 0x80), None)
    upd = next((t for t in titles if t.tid == UPDATE_TID and t.mtype == 0x81 and t.version == UPDATE_VERSION), None)
    if base is None:
        raise Fail(f'the DOOM Eternal base game ({BASE_TID:016X}) is not among the files. Found: {found}')
    if upd is None:
        other = [t for t in titles if t.tid == UPDATE_TID and t.mtype == 0x81]
        if other:
            v = other[0].version
            raise Fail(f'your DOOM Eternal update is v{v} (release {v >> 16}); only v{UPDATE_VERSION} (release {UPDATE_VERSION >> 16}, '
                       f'game version 1.15) is supported: the patches are made for that exact build. Dump update v{UPDATE_VERSION}.')
        raise Fail(f'the DOOM Eternal update {UPDATE_TID:016X} v{UPDATE_VERSION} is not among the files. Found: {found}')
    for t, what in ((base, 'base game'), (upd, 'update')):
        if not t.program:
            raise Fail(f'{t.pkg.path.name}: the {what} program content ({t.program_id}) is missing from the package (incomplete dump?)')
        check_program(t, keys)
    return base, upd, keys


def check_program(t, keys):
    """Open the program NCA now (title key from the ticket, key generation; for a plain NCA also its ExeFS hash table), so that a
    missing ticket or key, or a wrong title key, stops setup at stage 1 instead of in the middle of the work."""
    from content_reader import Package, Nca
    p = Package(t.pkg.path, keys)
    try:
        name, o, n = next(e for e in p.entries if e[0] == t.program)
        if name.endswith('.ncz'):
            from extract_exefs_nsz import xts_header
            p.f.seek(o)
            n = struct.unpack_from('<Q', xts_header(p.keys['header_key'], p.f.read(0xc00)), 0x208)[0]
        nca = Nca(p, name, o, n)
        if name.endswith('.nca'):
            for s in nca.sections:
                if s.h[3] == 2:
                    ho, hs = struct.unpack_from('<QQ', s.h, 0x30)
                    assert hashlib.sha256(s.read(ho, hs)).digest() == s.h[8:40]
                    break
    except KeyError as e:
        k = e.args[0] if e.args else '?'
        raise Fail(f'{t.pkg.path.name}: your prod.keys has no {k} (needed for the {t.describe()} program). Dump the keys again from '
                   'your own console with an up-to-date Lockpick_RCM (keys from an older firmware lack the newer key generations).')
    except ValueError as e:
        raise Fail(f'{t.pkg.path.name}: {e}')
    except (AssertionError, struct.error):
        raise Fail(f'{t.pkg.path.name}: the {t.describe()} program does not decrypt with this prod.keys and the ticket in the package '
                   '(wrong keys, a wrong or missing ticket, or a damaged dump)')
    finally:
        p.close()


# ---------------------------------------------------------------- steps
def step_exefs(L, upd, keys):
    if L.exefs_ok(): print('  already done'); return
    L.exefs.mkdir(parents=True, exist_ok=True)
    if upd.compressed:
        import extract_exefs_nsz
        extract_exefs_nsz.extract(upd.pkg.path, L.exefs, keys, entry=upd.program)
    else:
        from content_reader import Package
        p = Package(upd.pkg.path, keys)
        try:
            nca = next(n for n in p.ncas() if n.name == upd.program)
            for s in nca.sections:
                if s.h[3] != 2: continue
                data, members = s.pfs()
                if 'main' not in [m[0] for m in members]: continue
                for name, o, n in members: (L.exefs / name).write_bytes(data[o:o + n])
        finally:
            p.close()
    bid = build_id(L.exefs / 'main')
    if bid != BUILD_ID:
        raise Fail(f'main build id {bid} is not the supported {BUILD_ID} (DOOM Eternal update v{UPDATE_VERSION})')
    ex = expected()['exefs']
    for n in ('main', 'sdk'):
        got = sha_file(L.exefs / n)
        if got != ex[n][1]: raise Fail(f'ExeFS {n}: SHA-256 {got[:16]}... is not the expected {ex[n][1][:16]}... (a modified or damaged update)')
    print('  main / sdk: build id and SHA-256 as expected')


def step_patch(L):
    if L.out_ok(): print('  already done'); return
    L.out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, DM_TARGET='android', PYTHONUTF8='1')
    for m in ('main', 'sdk'):
        print(f'  patching {m} (dm/tools/patch_nso.py, DM_TARGET=android)', flush=True)
        run([sys.executable, DM / 'tools' / 'patch_nso.py', L.exefs / m, L.out, m], env=env)
    if not L.out_ok(): raise Fail('patch_nso.py finished without its outputs')


def check_romfs(L):
    """Every extracted file against tools/eternal_expected.json (path, size, SHA-256): the manifest of the extraction has the
    hashes of what was written; anything missing, extra or different stops setup."""
    exp = expected()['romfs']
    man = json.loads(L.romfs_manifest.read_text())
    have = {e['path']: (e['size'], e['sha256']) for e in man}
    want = {p: (s, h) for p, s, h in exp['list']}
    missing = sorted(set(want) - set(have)); extra = sorted(set(have) - set(want))
    diff = sorted(p for p in set(want) & set(have) if want[p] != have[p])
    on_disk = sorted(p for p, (s, _) in have.items() if not (L.romfs / p.lstrip('/')).is_file() or (L.romfs / p.lstrip('/')).stat().st_size != s)
    ok = not (missing or extra or diff or on_disk)
    L.romfs_check.write_text(json.dumps({'ok': ok, 'files': len(have), 'bytes': sum(s for s, _ in have.values()), 'missing': missing,
                                         'extra': extra, 'different': diff, 'size_on_disk_wrong': on_disk}, indent=1))
    if not ok:
        raise Fail(f'the extracted RomFS differs from the supported version: {len(missing)} missing, {len(extra)} extra, {len(diff)} '
                   f'different, {len(on_disk)} wrong size on disk (list: {L.romfs_check}). Your dumps are another version or damaged.')
    print(f"  all {len(have)} files ({gb(sum(s for s, _ in have.values()))}) match tools/eternal_expected.json (SHA-256)")


def step_romfs(L, base, upd, keys, keep_nsp):
    if L.romfs_ok(): print('  already done'); return
    if L.romfs_manifest.is_file() and L.romfs.is_dir():
        print('  extracted before; checking against the expected hashes', flush=True)
        try: check_romfs(L); return
        except Fail as e: print(f'  {e}\n  extracting again', flush=True)
    srcs = []
    for role, t in (('base', base), ('update', upd)):
        if t.compressed:
            dst = L.nsp / f'{role}.nsp'
            if not dst.is_file():
                print(f'  expanding the {role} program from {t.pkg.kind} ({gb(t.program_size)}) -> {dst}', flush=True)
                import ncz2nsp
                L.nsp.mkdir(parents=True, exist_ok=True)
                part = dst.with_name(dst.name + '.part')
                bar, done = Progress(), [0]
                def prog(n, total=t.program_size):
                    done[0] += n; bar(f'{gb(done[0])} of {gb(total)}')
                ncz2nsp.convert(t.pkg.path, part, only={t.program}, progress=prog)
                bar(f'{gb(done[0])} of {gb(t.program_size)}', final=True)
                part.replace(dst)
            srcs.append((dst, t.program[:-4] + '.nca'))
        else:
            srcs.append((t.pkg.path, t.program))
    import romfs_eternal
    if L.romfs.exists(): shutil.rmtree(L.romfs)
    L.romfs_manifest.unlink(missing_ok=True)
    tmp = L.work / 'romfs-manifest.partial'
    bar = Progress()
    print('  verifying the data (IVFC hashes), then writing the files', flush=True)
    romfs_eternal.extract(srcs[0][0], srcs[1][0], keys, L.romfs, tmp, base_nca=srcs[0][1], update_nca=srcs[1][1],
                          verify_progress=lambda d, t: bar(f'verified {gb(d)} of {gb(t)}'),
                          file_progress=lambda i, n, d, t: bar(f'file {i} of {n}, {gb(d)} of {gb(t)}', final=i == n))
    tmp.replace(L.romfs_manifest)
    check_romfs(L)
    if not keep_nsp and L.nsp.is_dir():
        import gc; gc.collect()
        shutil.rmtree(L.nsp, ignore_errors=True)
        print('  removed the temporary NSPs (--keep-nsp keeps them)' if not L.nsp.exists() else
              f'  could not remove the temporary NSPs in {L.nsp}; delete them by hand')


def spirv_tool(name):
    env = os.environ.get('SPIRV_VAL' if name == 'spirv-val' else 'SPIRV_OPT')
    if env and shutil.which(env): return env
    found = shutil.which(name)
    if found: return found
    for sdk in (os.environ.get('ANDROID_NDK_HOME'), os.environ.get('ANDROID_NDK_ROOT')):
        if sdk:
            for c in Path(sdk).glob(f'shader-tools/*/{name}*'): return str(c)
    home = os.environ.get('ANDROID_HOME') or os.environ.get('ANDROID_SDK_ROOT')
    if home:
        for c in sorted(Path(home).glob(f'ndk/*/shader-tools/*/{name}*'), reverse=True): return str(c)
    return None


# ---------------------------------------------------------------- Kraken decoder (the shader records are Oodle Kraken compressed)
def ooz_lib():
    from eternal_resources import ooz_library
    return ooz_library()


def ensure_ooz():
    lib = ooz_lib()
    if lib.is_file(): return lib
    if WIN: raise Fail(f'{lib} is missing (part of this repository: download it again)')
    import platform
    if platform.machine().lower() not in ('x86_64', 'amd64', 'i686', 'x86'):
        raise Fail(f'the Kraken decoder (tools/ooz) needs an x86-64 PC (SSE); this one is {platform.machine()}. Run setup on an x86-64 '
                   'Linux / Windows PC or under Rosetta 2 (macOS: arch -x86_64 ./setup.sh).')
    cxx = os.environ.get('CXX') or shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
    if not cxx: raise Fail('a C++ compiler is needed once to build the Kraken decoder: install g++ (Debian / Ubuntu: sudo apt install g++) '
                           'or the Xcode command line tools (macOS: xcode-select --install), then run setup again')
    src = TOOLS / 'ooz'
    if not (src / 'kraken.cpp').is_file(): raise Fail(f'{src} is missing (part of this repository: download it again)')
    lib.parent.mkdir(parents=True, exist_ok=True)
    cmd = [cxx, '-O2', '-shared', '-fPIC', '-msse4.1', '-w', '-fpermissive', '-I', str(TOOLS / 'ooz_dll' / 'posix'),
           str(TOOLS / 'ooz_dll' / 'ooz_posix.cpp'), str(src / 'bitknit.cpp'), str(src / 'lzna.cpp'), '-o', str(lib)]
    print(f'  building the Kraken decoder: {lib.name} ({cxx})', flush=True)
    if subprocess.run(cmd).returncode or not lib.is_file(): raise Fail('could not build the Kraken decoder (see the compiler output above)')
    return lib


# ---------------------------------------------------------------- .NET
DOTNET_DIR = RUNTIME / 'dotnet'
DOTNET_EXE = 'dotnet.exe' if WIN else 'dotnet'


def sdk_major(d):
    try:
        out = subprocess.run([str(d), '--list-sdks'], capture_output=True, text=True, timeout=60, env=dotnet_env(d)).stdout
    except (OSError, subprocess.SubprocessError):
        return 0
    return max([int(l.split('.')[0]) for l in out.splitlines() if l.split('.')[0].isdigit()] + [0])


def find_dotnet():
    """A dotnet with a .NET 10+ SDK (the translator targets net10.0): DOTNET, tools/.runtime/dotnet, ~/.dotnet, PATH."""
    for c in (os.environ.get('DOTNET'), DOTNET_DIR / DOTNET_EXE, Path.home() / '.dotnet' / DOTNET_EXE, shutil.which('dotnet')):
        if c and Path(c).is_file() and sdk_major(c) >= 10: return str(c)
    return None


def dotnet_env(d, base=None):
    env = dict(base or os.environ, DOTNET_CLI_TELEMETRY_OPTOUT='1', DOTNET_NOLOGO='1', DOTNET_SKIP_FIRST_TIME_EXPERIENCE='1')
    env.setdefault('NUGET_PACKAGES', str(RUNTIME / 'nuget'))      # the build packages stay in this folder, not in the user profile
    env.setdefault('DOTNET_CLI_HOME', str(RUNTIME / 'dotnet-home'))
    env.setdefault('NUGET_HTTP_CACHE_PATH', str(RUNTIME / 'nuget-http'))
    env.setdefault('NUGET_PLUGINS_CACHE_PATH', str(RUNTIME / 'nuget-plugins'))
    if d:
        env['DOTNET'] = str(d)
        env['DOTNET_ROOT'] = str(Path(d).resolve().parent)
        if not WIN and Path(d).resolve().parent == DOTNET_DIR.resolve() and 'DOTNET_SYSTEM_GLOBALIZATION_INVARIANT' not in env:
            env['DOTNET_SYSTEM_GLOBALIZATION_INVARIANT'] = '1'
    return env


def download(url, dst):
    import urllib.request
    dst.parent.mkdir(parents=True, exist_ok=True)
    try:
        with urllib.request.urlopen(url, timeout=120) as r, open(dst, 'wb') as f:
            shutil.copyfileobj(r, f)
        return
    except Exception as e:
        err = e
    if shutil.which('curl') and subprocess.run(['curl', '-fsSL', '-o', str(dst), url]).returncode == 0: return
    raise Fail(f'download failed: {url} ({err}); check the internet connection and run setup again')


def install_dotnet(yes):
    print(f'  The shader step needs the .NET 10 SDK. Setup can install a private copy from Microsoft (dotnet-install script,\n'
          f'  ~300 MB download, ~800 MB on disk) into {DOTNET_DIR}. Nothing is installed system-wide, no admin rights needed.')
    if not ask('  Download and install the .NET 10 SDK there now?', yes):
        raise Fail('the .NET 10 SDK is needed to translate the shaders. Run setup again and answer Y, install it yourself '
                   'from https://dotnet.microsoft.com/download/dotnet/10.0 (SDK), or set DOTNET=<path to dotnet>.')
    script = RUNTIME / ('dotnet-install.ps1' if WIN else 'dotnet-install.sh')
    download('https://dot.net/v1/' + script.name, script)
    if WIN:
        cmd = ['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(script), '-Channel', '10.0',
               '-InstallDir', str(DOTNET_DIR), '-NoPath']
    else:
        cmd = ['bash', str(script), '--channel', '10.0', '--install-dir', str(DOTNET_DIR), '--no-path']
    print('  installing (a few minutes)...', flush=True)
    if subprocess.run(cmd).returncode != 0 or sdk_major(DOTNET_DIR / DOTNET_EXE) < 10:
        raise Fail(f'the .NET SDK install into {DOTNET_DIR} failed (see above). Run setup again, or install the .NET 10 SDK '
                   'from https://dotnet.microsoft.com/download/dotnet/10.0')
    return str(DOTNET_DIR / DOTNET_EXE)


def step_shaders(L, dn, jobs=None):
    """The game's NVN shaders (renderProgResource in the RomFS, Kraken compressed) -> records (tools/eternal_shaders.py) -> jobs
    (tools/eternal_shader_jobs.py) -> the patched translator (tools/build_dmsh_xlate_eternal.py, .NET) -> Vulkan bundles of the 3758
    live retail keys (tools/eternal_shaders_xgs.py -> dm/gfx/tools/dmsh_vk_eternal.py) in a side folder, moved to dm/shaders when complete."""
    if L.shaders_ok(): print(f'  already done ({L.shader_count()} shader bundles)'); return
    L.tmp.mkdir(parents=True, exist_ok=True)
    env = dotnet_env(dn, dict(os.environ, PYTHONUTF8='1', TMP=str(L.tmp), TEMP=str(L.tmp), TMPDIR=str(L.tmp)))
    env['DM_OOZ_LIB'] = str(ensure_ooz())
    env['DM_ETERNAL_DM'] = str(DM)
    for k in ('POOL_TEX', 'POOL_SAMP', 'XLATE_REDUCED', 'XLATE_DEBUG', 'DOOM_LINK', 'DOOM_C1_GUARD', 'DM_VK_INLINE_CS', 'XLATE_REDUCED_STAGES',
              'XLATE_REDUCED_SAFE', 'DMSH_GLSL', 'META', 'REC', 'XLATE'):
        env.pop(k, None)                                          # the recipe below, not the caller's environment
    env.update(SHADER_ENV)
    n = jobs or max(2, min(16, os.cpu_count() or 8))
    if not (L.nx / 'shaders.tsv').is_file():
        print('  reading the shaders from the RomFS (tools/eternal_shaders.py)', flush=True)
        run([sys.executable, TOOLS / 'eternal_shaders.py', L.romfs, L.nx], env=env)
    if not (L.jobs / 'live.txt').is_file():
        print('  listing the translation jobs (tools/eternal_shader_jobs.py)', flush=True)
        run([sys.executable, TOOLS / 'eternal_shader_jobs.py', L.nx, L.jobs], env=env)
    val = spirv_tool('spirv-val')
    if not val: print('  (SPIRV-Tools not found: the optional spirv-val check of each shader is skipped; same output)')
    print(f'  building the shader translator and translating {sum(1 for _ in open(L.jobs / "live.txt"))} shaders '
          f'(tools/eternal_shaders_xgs.py, {n} processes; the first build downloads packages from NuGet)', flush=True)
    r = subprocess.run([str(c) for c in [sys.executable, TOOLS / 'eternal_shaders_xgs.py', L.pack_tmp, '--keys', 'live', '--jobs', L.jobs,
                                         '--build', L.xlate, '--rec', L.nx / 'rec', '--meta', L.meta, '-j', n, '--spirv-val', val or '']], env=env)
    count = len(list(L.pack_tmp.glob('*.xgs')))
    if r.returncode or count < LIVE_KEYS_MIN:
        raise Fail(f'the shader translation failed (exit {r.returncode}, {count} bundles; see above and {L.pack_tmp / "_vk_build.txt"})')
    (L.pack_tmp / '_setup.json').write_text(json.dumps({'recipe': shader_recipe(), 'env': SHADER_ENV, 'bundles': count,
                                                        'spirv_val': bool(val)}, indent=1) + '\n')
    if L.shaders.exists(): shutil.rmtree(L.shaders)
    L.shaders.parent.mkdir(parents=True, exist_ok=True)
    shutil.move(str(L.pack_tmp), str(L.shaders))
    shutil.rmtree(L.tmp, ignore_errors=True)
    shutil.rmtree(L.meta, ignore_errors=True)                    # per-key SPIR-V and notes (~0.4 GB): only for debugging the translation
    print(f'  {L.shader_count()} shader bundles')


def run(cmd, env=None):
    cmd = [str(c) for c in cmd]
    r = subprocess.run(cmd, env=env)
    if r.returncode: raise Fail(f'failed ({r.returncode}): {" ".join(cmd)}')


# ---------------------------------------------------------------- phone
def adb_exe():
    c = os.environ.get('ADB') or shutil.which('adb')
    if c: return c
    home = os.environ.get('ANDROID_HOME') or os.environ.get('ANDROID_SDK_ROOT')
    if home:
        p = Path(home) / 'platform-tools' / ('adb.exe' if WIN else 'adb')
        if p.is_file(): return str(p)
    return None


def adb_devices(adb):
    try:
        out = subprocess.run([adb, 'devices'], capture_output=True, text=True, timeout=30).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    return [tuple(l.split('\t')[:2]) for l in out.splitlines()[1:] if '\t' in l]


def pick_device(adb, serial):
    if serial: return serial
    devs = adb_devices(adb)
    ready = [s for s, st in devs if st == 'device']
    if len(ready) == 1: return ready[0]
    if not devs: raise Fail('no phone found over adb: connect it with USB debugging enabled (or copy the folder by hand)')
    if not ready: raise Fail('the phone is not authorized: unlock it and accept the "Allow USB debugging" prompt, then retry')
    raise Fail('several phones are connected; name one: setup push <serial> (' + ', '.join(ready) + ')')


def push(L, serial):
    if not L.complete():
        raise Fail(f'{L.phone} is not complete yet; run the preparation first (setup check shows what is missing)')
    adb = adb_exe()
    if not adb: raise Fail('adb not found (Android platform-tools); copy the folder by hand instead, see README.md')
    serial = pick_device(adb, serial)
    adb = [adb, '-s', serial]
    if subprocess.run(adb + ['get-state'], capture_output=True, text=True).stdout.strip() != 'device':
        raise Fail(f'adb device {serial} not reachable')
    for local in (L.out, L.shaders, L.romfs):
        rel = local.relative_to(L.phone).as_posix()
        remote = f'{PHONE_DIR}/{rel}'
        listing = subprocess.run(adb + ['shell', f"cd '{remote}' 2>/dev/null && find . -type f -exec stat -c '%s %n' {{}} +"],
                                 capture_output=True, text=True).stdout
        have = {}
        for line in listing.splitlines():
            size, _, name = line.strip().partition(' ')
            if size.isdigit(): have[name[2:] if name.startswith('./') else name] = int(size)
        todo = [p for p in sorted(local.rglob('*')) if p.is_file() and have.get(p.relative_to(local).as_posix()) != p.stat().st_size]
        say(f'push {rel}: {len(todo)} of {sum(1 for p in local.rglob("*") if p.is_file())} files to copy')
        dirs = set()
        for p in todo:
            rp = f'{remote}/{p.relative_to(local).as_posix()}'
            d = rp.rsplit('/', 1)[0]
            if d not in dirs:
                subprocess.run(adb + ['shell', f"mkdir -p '{d}'"], check=True); dirs.add(d)
            print(f'  {p.relative_to(L.phone).as_posix()} ({p.stat().st_size / 2**20:.1f} MB)', flush=True)
            if subprocess.run(adb + ['push', str(p), rp], capture_output=True).returncode:
                raise Fail(f'adb push failed: {p} (run again to resume)')
    if L.stamp.is_file():
        subprocess.run(adb + ['shell', f"mkdir -p '{PHONE_DIR}/dm'"], check=True)
        if subprocess.run(adb + ['push', str(L.stamp), f'{PHONE_DIR}/dm/{L.stamp.name}'], capture_output=True).returncode:
            raise Fail(f'adb push failed: {L.stamp} (run again to resume)')
    if APP_ID in subprocess.run(adb + ['shell', 'pm', 'list', 'packages', APP_ID], capture_output=True, text=True).stdout:
        subprocess.run(adb + ['shell', 'appops', 'set', APP_ID, 'MANAGE_EXTERNAL_STORAGE', 'allow'])
        say(f'{APP_ID}: All files access granted')
    else:
        say(f'the app is not installed yet: install the APK ({APK_URL}), then allow "All files access" when it asks')


def next_steps(L, offer_push, yes):
    size = folder_bytes(L.phone)
    print(f'\n== Done. The game folder is ready: {L.phone} ({gb(size)})')
    # Copying to a phone is offered only to a person at the terminal: --yes / DM_SETUP_YES=1 never push by themselves (a developer's
    # phone on USB must not get files from an unattended run); --push or `setup push` does it on purpose.
    adb = adb_exe() if offer_push and sys.stdin and sys.stdin.isatty() else None
    if adb:
        ready = [s for s, st in adb_devices(adb) if st == 'device']
        if len(ready) == 1:
            model = subprocess.run([adb, '-s', ready[0], 'shell', 'getprop', 'ro.product.model'], capture_output=True, text=True).stdout.strip()
            if ask(f'A phone is connected over USB ({model or ready[0]}). Copy the folder to it now ({gb(size)}, can take 20-60 min)?', False, person_only=True):
                push(L, ready[0])
                print('\nNext: install the APK if you have not yet, start DOOM Eternal Mobile, allow "All files access". Have fun!')
                return
    print(f'''
What to do next:
  1. Copy the whole "{FOLDER}" folder into the phone's Download folder (internal storage), so that the phone has
       Download/{FOLDER}/romfs   and   Download/{FOLDER}/dm
     (USB cable + file manager is fine, or: setup push; the phone needs ~{gb(size + GB)} free).
  2. Install the app on the phone: {APK_URL}
  3. Start DOOM Eternal Mobile and allow "All files access" when it asks.''')


# ---------------------------------------------------------------- check
def missing_packages():
    import importlib.util as iu
    return [m for m, _ in PY_PACKAGES if iu.find_spec(m) is None]


def check(L, files):
    nxt = []
    def item(good, text, fix=None):
        print(f"  {'OK ' if good else '-- '} {text}")
        if not good and fix: nxt.append(fix)
    say('1. Python')
    item(sys.version_info >= (3, 10), f'Python {sys.version.split()[0]}: {sys.executable}', 'Python 3.10 or newer is needed (setup.bat / setup.sh offer one)')
    import importlib.util as iu
    for mod, why in PY_PACKAGES:
        item(iu.find_spec(mod) is not None, f'{mod} ({why})', f'run setup.bat / ./setup.sh (it installs the packages), or: "{sys.executable}" -m pip install cryptography zstandard lz4 "capstone<6"')
    say('2. Tools')
    item((DM / 'tools' / 'patch_nso.py').is_file(), f'game tree (patcher, shader translator): {DM}', 'the dm/ folder of this repository is missing: download the repository again')
    dn = find_dotnet()
    item(bool(dn) or L.shaders_ok(), f'.NET 10 SDK: {dn or "not found (setup offers to install a private copy into tools/.runtime/dotnet)"}')
    lib = ooz_lib()
    print(f"  {'OK ' if lib.is_file() else '.. '} Kraken decoder: {lib}" + ('' if lib.is_file() else ' (setup builds it from tools/ooz)'))
    print(f"  {'OK ' if spirv_tool('spirv-val') else '.. '} spirv-val: {spirv_tool('spirv-val') or 'not found (optional: only checks the translated shaders)'}")
    adb = adb_exe()
    print(f"  {'OK ' if adb else '.. '} adb: {adb or 'not found (optional: only for copying to the phone over USB debugging)'}")
    say('3. Game files')
    pkgs, keys, where = gather(files)
    if not files: print('  looked in: ' + ', '.join(str(w) for w in where))
    ok_files = L.complete()
    if missing_packages():
        print('  .. (the Python packages above are needed to identify the files)')
    elif not pkgs and not keys:
        item(ok_files, f'no game files found; put the base game, update v{UPDATE_VERSION} and prod.keys into {DROP}',
             f'put the game files and prod.keys into {DROP}, then run setup again')
    else:
        try:
            base, upd, kf = resolve(pkgs, keys)
            item(True, f'base game: {base.pkg.path.name}; update v{UPDATE_VERSION}: {upd.pkg.path.name}; keys: {kf.name}')
        except Fail as e:
            item(ok_files, str(e), 'fix the game files (see the message above), then run setup again')
    say(f'4. Work folder {L.work}')
    free = free_bytes(L.work)
    need = 0 if L.romfs_ok() else ROMFS_BYTES + SMALL_BYTES
    item(free >= need, f'{gb(free)} free ({gb(need)}+ needed for the remaining steps; up to ~70 GB with NSZ / XCZ input)',
         'free some disk space, or use --work <folder on another disk>')
    item(L.exefs_ok(), f'ExeFS of update v{UPDATE_VERSION} (build id {BUILD_ID[:16]}...)', RUN_SETUP)
    item(L.out_ok(), 'dm/out: patched main / sdk', RUN_SETUP)
    item(L.romfs_ok(), 'romfs: extracted and every file checked (SHA-256)', RUN_SETUP)
    item(L.shaders_ok(), f'dm/shaders: {L.shader_count()} Vulkan shader bundles', RUN_SETUP)
    if L.nsp.is_dir(): print(f'  ..  temporary NSPs in {L.nsp} (removed after the RomFS step)')
    if nxt:
        say(f'Next: {nxt[0]}')
        return 1
    say(f'Ready: copy {L.phone} to Download/{FOLDER} on the phone ({PHONE_DIR}), or: setup push')
    return 0


# ---------------------------------------------------------------- prepare
def prepare(a, L):
    steps = set(a.steps.split(','))
    shaders_needed = 'shaders' in steps and not a.skip_shaders and not L.shaders_ok()
    miss = missing_packages()
    if sys.version_info < (3, 10) or miss:
        raise Fail(f'Python 3.10+ with {", ".join(miss) or "the packages"} is needed; start setup through setup.bat / '
                   f'./setup.sh (they install them), or: "{sys.executable}" -m pip install cryptography zstandard lz4 "capstone<6"')
    if not (DM / 'tools' / 'patch_nso.py').is_file():
        raise Fail(f'the game tree is missing ({DM}: dm/tools/patch_nso.py); download the whole repository again')

    t0 = stage(1)
    pkgs, keys, where = gather(a.files)
    if not pkgs and not keys and not a.files:
        raise Fail(f'no game files found. Put your DOOM Eternal base game, the update v{UPDATE_VERSION} (NSP / NSZ / XCI / XCZ, any '
                   f'file names) and your prod.keys into\n  {DROP}\nand run setup again (or drop the files onto setup.bat). '
                   f'Also searched: {Path.cwd()}')
    try:
        base, upd, kf = resolve(pkgs, keys)
    except Fail as e:
        if a.files: raise
        raise Fail(f'{e}\n  (searched: ' + ', '.join(str(w) for w in where) + ')')
    print(f'  base game: {base.pkg.path.name} ({base.pkg.kind}), v{base.version}')
    print(f'  update:    {upd.pkg.path.name} ({upd.pkg.kind}), v{upd.version} -- the supported version')
    print(f'  checked in {took(t0)}')

    t0 = stage(2)
    print(f'  Python {sys.version.split()[0]} with its packages: OK; game tree: {DM}')
    need = SMALL_BYTES
    if 'romfs' in steps and not L.romfs_ok():
        need += max(0, ROMFS_BYTES - folder_bytes(L.romfs))
        for role, t in (('base', base), ('update', upd)):
            if t.compressed and not (L.nsp / f'{role}.nsp').is_file(): need += t.program_size
    free = free_bytes(L.work)
    print(f'  output: {L.phone}')
    print(f'  disk space: {gb(free)} free, about {gb(need)} needed while preparing (~34 GB stays at the end)')
    if free < need:
        raise Fail(f'not enough free space on the disk of {L.work}: {gb(free)} free, ~{gb(need)} needed. Free some space, '
                   'or put the work folder on another disk: setup --work <folder> (keep the game files where they are).')
    dn = find_dotnet()
    if dn: print(f'  .NET 10 SDK: {dn}')
    elif shaders_needed and not a.dry_run: dn = install_dotnet(a.yes)
    elif shaders_needed: print('  .NET 10 SDK: not found; setup will offer to install it (tools/.runtime/dotnet)')
    else: print('  .NET 10 SDK: not needed (shaders done or skipped)')
    if shaders_needed and not a.dry_run: print(f'  Kraken decoder: {ensure_ooz()}')
    print(f"  SPIRV-Tools: {spirv_tool('spirv-val') or 'not found (optional)'}")
    plan = [('ExeFS', L.exefs_ok() or 'exefs' not in steps), ('patch', L.out_ok() or 'patch' not in steps),
            ('RomFS' + (' (compressed input is expanded first)' if base.compressed or upd.compressed else ''), L.romfs_ok() or 'romfs' not in steps),
            ('shaders', not shaders_needed)]
    print('  plan: ' + ', '.join(f"{n} {'(done/skipped)' if d else ''}".strip() for n, d in plan))
    if a.dry_run:
        say('dry run: inputs, tools and space checked; nothing was written'); return 0
    L.work.mkdir(parents=True, exist_ok=True)

    t0 = stage(3)
    if 'exefs' in steps: step_exefs(L, upd, kf); print(f'  done in {took(t0)}')
    else: print('  skipped (--steps)')
    t0 = stage(4)
    if 'patch' in steps: step_patch(L); print(f'  done in {took(t0)}')
    else: print('  skipped (--steps)')
    t0 = stage(5)
    if 'romfs' in steps: step_romfs(L, base, upd, kf, a.keep_nsp); print(f'  done in {took(t0)}')
    else: print('  skipped (--steps)')
    t0 = stage(6)
    if shaders_needed and not L.romfs_ok(): print('  skipped: needs the RomFS (step 5) first')
    elif shaders_needed:
        step_shaders(L, dn or find_dotnet() or install_dotnet(a.yes), a.jobs); print(f'  done in {took(t0)}')
    else: print('  already done' if L.shaders_ok() else '  skipped')
    if not L.complete():
        say(f'finished the requested steps; the folder is not complete yet: {L.phone}'); return 0
    write_stamp(L)
    if a.push:
        push(L, None if a.push == 'auto' else a.push); return 0
    next_steps(L, True, a.yes)
    return 0


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    default_work = os.environ.get('DM_ETERNAL_WORK') or ROOT / 'work'
    if argv and argv[0] in ('-h', '--help', 'help'):
        print(__doc__); return 0
    if argv and argv[0] in ('check', 'push'):
        ap = argparse.ArgumentParser(prog=f'setup {argv[0]}')
        if argv[0] == 'push': ap.add_argument('serial', nargs='?')
        else: ap.add_argument('files', nargs='*')
        ap.add_argument('--work', default=default_work)
        ap.add_argument('--yes', '-y', action='store_true')
        a = ap.parse_args(argv[1:])
        L = Layout(a.work)
        if argv[0] == 'check': return check(L, a.files)
        push(L, a.serial); return 0
    ap = argparse.ArgumentParser(prog='setup', description='Prepare DOOM Eternal Mobile game files from your own dumps.')
    ap.add_argument('files', nargs='*', help=f'base game, update v{UPDATE_VERSION} and prod.keys in any order (or folders to search); '
                                             'none: put-game-files-here/ and the current folder')
    ap.add_argument('--work', default=default_work)
    ap.add_argument('--push', metavar='SERIAL', nargs='?', const='auto')
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--yes', '-y', action='store_true')
    ap.add_argument('--keep-nsp', action='store_true')
    ap.add_argument('--skip-shaders', action='store_true')
    ap.add_argument('--jobs', type=int, help='translator processes of the shader step (default: CPU threads, at most 16)')
    ap.add_argument('--steps', default='exefs,patch,romfs,shaders', help='comma list of steps to run (default: all)')
    a = ap.parse_args(argv)
    L = Layout(a.work)
    print('DOOM Eternal Mobile setup: prepares the game folder for the phone from your own DOOM Eternal (Switch) dumps.')
    return prepare(a, L)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Fail as e:
        print(f'\nSTOP: {e}', file=sys.stderr); sys.exit(2)
    except KeyboardInterrupt:
        print('\ninterrupted; run setup again to continue where it stopped', file=sys.stderr); sys.exit(130)
    except Exception as e:
        import traceback; traceback.print_exc()
        why = f'{e.strerror}: {e.filename}' if isinstance(e, OSError) and e.strerror and e.filename else f'{type(e).__name__}: {e}'
        print(f'\nSTOP: unexpected error ({why}). Run setup again (finished steps are kept); if it happens again, open an issue '
              'with the text above.', file=sys.stderr); sys.exit(1)
