"""Syntax/type check of the MikuMikuEffect .fx files fsysview writes, without
Direct3D: the effect-framework parts (annotations, texture/sampler_state
blocks, techniques) are removed and Basic_VS / Basic_PS are compiled with
glslang's HLSL front end (glslangValidator -D --hlsl-dx9-compatible).

usage: python3 -I tools/fx_check.py file.fx [...]"""
import os, re, subprocess, sys, tempfile


def strip(src):
    src = re.sub(r'#define PASS_STATES.*', '', src)
    src = re.sub(r'technique\s+\w+\s*<[^>]*>\s*\{.*', '', src, flags=re.S)  # techniques are last
    src = re.sub(r'texture2D\s+\w+\s*<[^;]*;\s*>\s*;', '', src)
    src = re.sub(r'sampler2D\s+(\w+)\s*=\s*sampler_state\s*\{[^}]*\}\s*;', r'sampler2D \1;', src)
    src = re.sub(r'\s*<[^<>]*"[^>]*>\s*(?=[;=])', ' ', src)  # annotations
    # semantics glslang does not know as uniforms
    src = re.sub(r'(float[34](x4)?\s+\w+)\s*:\s*[A-Z]+\s*;', r'\1;', src)
    return src


bad = 0
for path in sys.argv[1:]:
    s = strip(open(path, encoding='utf-8').read())
    with tempfile.TemporaryDirectory() as d:
        f = os.path.join(d, 'x.hlsl')
        open(f, 'w').write(s)
        entries = [('Basic_VS', 'vert')] + [(e, 'frag') for e in sorted(set(re.findall(r'float4 (Basic_PS\w*)\(', s)))]
        assert len(entries) > 1, 'no pixel shader'
        for entry, stage in entries:
            r = subprocess.run(['glslangValidator', '-D', '--hlsl-dx9-compatible', '-V', '-S', stage, '-e', entry,
                                '-o', os.path.join(d, 'o.spv'), f], capture_output=True, text=True)
            if r.returncode or 'ERROR' in r.stdout:
                bad += 1
                print(f'FAIL {path} {entry}\n{r.stdout}{r.stderr}')
print(f'{len(sys.argv) - 1} files, {bad} failures')
sys.exit(1 if bad else 0)
