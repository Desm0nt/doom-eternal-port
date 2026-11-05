# [ETERNAL fcache] Source check: every write to a State field inside execute() (xbg_game.cpp) is followed by FC_MARK in the same case, unless
# the field is out of the fcache digest (xbg_fcache_engine.h setup(): shader, vb, texture / sampler pool, copy strides, and everything from
# restart_eff on). A write without a mark leaves the digest stale (the runtime audit would log it and drop every plan).
# Run: python tests/fcache_marks_test.py
import re,sys,os
src=open(os.path.join(os.path.dirname(__file__),'..','xbg_game.cpp'),encoding='utf-8').read()
start=src.index('void execute_op(const uint32_t op,')   # [ETERNAL recxl] the switch body lives in execute_op now (execute() walks, execute_pre applies compiled deltas, each marked)
body=src[start:src.index('\n}\n',start) if '\n}\n' in src[start:] else len(src)]
body=body[:body.index('\r\n}\r\n')] if '\r\n}\r\n' in body else body
excluded={'shader','vb','texture_pool','sampler_pool','copy_stride','copy_image_stride','restart_eff','count_samples','samples_passed'}
writes=re.compile(r'state\.([a-z_]+)(?:\[[^\]]*\])*(?:\.[a-z_]+)?\s*(?:=[^=]|\+=|\|=)|memcpy\(&?state\.([a-z_]+)|xbg_vertex_attributes_replace\(state\.([a-z_]+)|(?:\?|\()state\.(ub|sb|tex|samp|img)\b')
bad=[];seen=0
for case in re.split(r'\n\s*case ',body)[1:]:
    fields={next(g for g in m.groups() if g) for m in writes.finditer(case)}-excluded
    if not fields:continue
    seen+=1
    if 'FC_MARK' not in case:bad.append((case.split(':',1)[0].strip(),sorted(fields)))
if seen<15:print('fcache_marks_test: parser found only %d writing cases'%seen);sys.exit(1)
for b in bad:print('unmarked State write in case %s: %s'%b)
print('fcache_marks_test: %d writing cases, %d unmarked'%(seen,len(bad)));sys.exit(1 if bad else 0)
