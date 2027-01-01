#!/usr/bin/env python3
"""A copy of runtime/src as Newer's build compiles it, for the translator's scan of native hooks.

The translator finds the natively hooked functions by reading REGISTER_NATIVE_FUNCTION(_AS) lines in
runtime/src as text, whatever #if they are under. Hooks inside `#ifndef NSMBW_NEWER_CODE` (the disc's own
game only: its world map's other players, ...) are not compiled into Newer, so read as hooks they were left
out of Newer's dispatch table and the game stopped at its start ("Generated indirect dispatch profile 'base'
omits translated winner 0x808eb720"). This writes the sources with those blocks blanked; give the copy to
emit-build-shards as --native-source-dir when building Newer.

    newer_native_sources.py <runtime/src> <out dir>
"""
import os
import re
import shutil
import sys

TESTS = [
    (re.compile(r'^\s*#\s*ifdef\s+NSMBW_NEWER_CODE\b'), True),
    (re.compile(r'^\s*#\s*if\s+defined\s*\(?\s*NSMBW_NEWER_CODE\s*\)?\s*(//.*)?$'), True),
    (re.compile(r'^\s*#\s*ifndef\s+NSMBW_NEWER_CODE\b'), False),
    (re.compile(r'^\s*#\s*if\s+!\s*defined\s*\(?\s*NSMBW_NEWER_CODE\s*\)?\s*(//.*)?$'), False),
]
IF = re.compile(r'^\s*#\s*if')
ELSE = re.compile(r'^\s*#\s*else\b')
ELIF = re.compile(r'^\s*#\s*elif')
ENDIF = re.compile(r'^\s*#\s*endif\b')


def filtered(text):
    out, stack, blanked = [], [], 0   # stack: None (another condition) or True/False (this branch is compiled)
    for line in text.split('\n'):
        live = all(s is not False for s in stack)
        if IF.match(line):
            kind = None
            for rx, when_newer in TESTS:
                if rx.match(line):
                    kind = when_newer
                    break
            stack.append(kind)
        elif ELIF.match(line):
            if stack and stack[-1] is not None:
                stack[-1] = None   # (none in the sources; left as written)
        elif ELSE.match(line):
            if stack and stack[-1] is not None:
                stack[-1] = not stack[-1]
        elif ENDIF.match(line):
            if stack:
                stack.pop()
        elif not live:
            if 'REGISTER_NATIVE_FUNCTION' in line:
                blanked += 1
            out.append('')
            continue
        out.append(line)
    return '\n'.join(out), blanked


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    shutil.rmtree(out, ignore_errors=True)
    total = 0
    for root, _, files in os.walk(src):
        for name in files:
            if not name.endswith(('.cpp', '.h', '.hpp', '.c', '.inc')):
                continue
            path = os.path.join(root, name)
            with open(path, encoding='utf-8', errors='surrogateescape', newline='') as f:
                text = f.read()
            if 'NSMBW_NEWER_CODE' in text:
                text, blanked = filtered(text)
                total += blanked
            dest = os.path.join(out, os.path.relpath(path, src))
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            with open(dest, 'w', encoding='utf-8', errors='surrogateescape', newline='') as f:
                f.write(text)
    print(f'newer_native_sources: {total} hook(s) of the disc\'s own game left out, in {out}')


if __name__ == '__main__':
    main()
