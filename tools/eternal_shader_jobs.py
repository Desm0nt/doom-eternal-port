"""DOOM Eternal (Switch) shader jobs for the offline translator (dmsh_xlate_doom / src/dm/gfx/tools/dmsh_vk_eternal.py).

Eternal counterpart of doom-port/tools/doom_shader_jobs.py. Input: the export of tools/eternal_shaders.py (work/shaders-nx):
    rec/<key>.rec   bytes(0x38) + code area + control section (dmsh_vk.job_for layout), key = sha256(control[:0x880])[:16]
    shaders.tsv     key, stage, program, variation, container, entry, version, code, control, glslc_off, live
Output (<out>, default work/shaders-jobs):
    jobs.tsv            key, stage, code_bytes, ctrl_bytes, c1_bytes, sources, live   (sources = "<container>:<entry>:<program>#<variation>",
                        one per renderProg that uses the key; dmsh_vk_eternal.partners links the stages of each source)
    shader_facts.tsv    translation facts per key. Eternal ships no GLSL, so only what the control section proves:
                        compute local size (control +0x748, 3 x u32) and shared memory bytes (+0x754), the same fields DOOM 2016's
                        exporter cross-checked against its GLSL. Texture types, image formats, attribute and fragment-output types
                        are left to the translator (texture types come from the instructions; the rest uses its defaults and is
                        listed in the build notes).
    glsl_bindings.json  {} (no GLSL; dmsh_vk_eternal skips the binding check)
    live.txt            the live retail keys (variation 311, newest container per program), one per line
    report.txt
The records are not copied: dmsh_vk_eternal reads them from REC (default work/shaders-nx/rec).
Usage: eternal_shader_jobs.py [shaders-nx dir] [out dir]
"""
import collections, csv, json, struct, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CTRL = bytes.fromhex('34127698')


def main():
    src = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'work' / 'shaders-nx'
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / 'work' / 'shaders-jobs'
    out.mkdir(parents=True, exist_ok=True)
    keys = {}
    for r in csv.DictReader(open(src / 'shaders.tsv', newline=''), delimiter='\t'):
        k = r['key']; s = f"{r['container']}:{r['entry']}:{r['program']}#{r['variation']}"
        if ',' in s: sys.exit(f'[red] comma in source name {s}')
        v = keys.setdefault(k, {'stage': r['stage'], 'sources': set(), 'live': False})
        if v['stage'] != r['stage']: sys.exit(f'[red] {k}: stage {v["stage"]} / {r["stage"]}')
        v['sources'].add(s); v['live'] |= r['live'] == '1' and r['variation'] == '311'
    facts, rep = {}, collections.Counter()
    with open(out / 'jobs.tsv', 'w', newline='\n') as fp:
        fp.write('key\tstage\tcode_bytes\tctrl_bytes\tc1_bytes\tsources\tlive\n')
        for k in sorted(keys):
            v = keys[k]; rec = (src / 'rec' / f'{k}.rec').read_bytes()
            ci = rec.find(CTRL); ctrl = rec[ci:]
            c1o, c1t = struct.unpack_from('<2I', ctrl, 0x700)
            if not (0 <= c1o <= c1t == ci - 0x38): sys.exit(f'[red] {k}: c1 {c1o:#x}..{c1t:#x}, code area {ci - 0x38:#x}')
            if v['stage'] == 'cs':
                lc = list(struct.unpack_from('<3I', ctrl, 0x748)); sh, = struct.unpack_from('<I', ctrl, 0x754)
                if not all(1 <= x <= 1024 for x in lc) or lc[0] * lc[1] * lc[2] > 1024 or sh > 49152: sys.exit(f'[red] {k}: local {lc} shared {sh}')
                facts[k] = {'local': lc, 'shared': sh}
            rep[f"stage {v['stage']}"] += 1; rep['live' if v['live'] else 'not live'] += 1
            fp.write(f"{k}\t{v['stage']}\t{ci - 0x38}\t{len(ctrl)}\t{c1t - c1o}\t{','.join(sorted(v['sources']))}\t{int(v['live'])}\n")
    with open(out / 'shader_facts.tsv', 'w', newline='\n') as fp:
        fp.write('# DOOM Eternal translation-query facts from the control sections (tools/eternal_shader_jobs.py): key <TAB> facts JSON\n')
        for k in sorted(facts): fp.write(k + '\t' + json.dumps(facts[k], sort_keys=True, separators=(',', ':')) + '\n')
    (out / 'glsl_bindings.json').write_text('{}\n')
    (out / 'live.txt').write_text(''.join(k + '\n' for k in sorted(keys) if keys[k]['live']))
    lines = [f'{len(keys)} keys'] + [f'  {n:5d} {s}' for s, n in sorted(rep.items())]
    (out / 'report.txt').write_text('\n'.join(lines) + '\n'); print('\n'.join(lines))


if __name__ == '__main__':
    main()
