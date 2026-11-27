"""Which Java methods can libgk call, and which does m72host implement?

Reads the decompiled Java (jadx output), the native library's strings and the runtime's
register_java() calls, and lists the methods that the native code names but the runtime lacks.

usage: python jni_coverage.py <jadx sources dir> <libgk.so> <runtime src dir>
"""
import os
import re
import sys


def lib_strings(path, minlen=3):
    data = open(path, 'rb').read()
    return set(m.group().decode('ascii') for m in re.finditer(rb'[\x20-\x7e]{%d,}' % minlen, data))


def java_methods(src_dir, packages=('local/mediav',)):
    out = {}   # "pkg/Class.method" -> signature-ish text
    for pkg in packages:
        d = os.path.join(src_dir, *pkg.split('/'))
        if not os.path.isdir(d):
            continue
        for f in os.listdir(d):
            if not f.endswith('.java'):
                continue
            cls = pkg + '/' + f[:-5]
            text = open(os.path.join(d, f), encoding='utf-8', errors='replace').read()
            for m in re.finditer(r'^\s*(?:public |private |protected )?(?:static )(?:final )?[\w<>\[\], .]+\s+(\w+)\s*\(([^)]*)\)', text, re.M):
                out[cls + '.' + m.group(1)] = m.group(2).strip()
    return out


def registered(src_dir):
    names = set()
    for root, _, files in os.walk(src_dir):
        for f in files:
            if not f.endswith('.cpp'):
                continue
            text = open(os.path.join(root, f), encoding='utf-8', errors='replace').read()
            for m in re.finditer(r'register_java\(\s*(?:(\w+)\s*\+\s*)?"([^"]+)"', text):
                names.add((m.group(1) or '') + '|' + m.group(2))
            # loops like: for (const char* n : {"A", "B"}) register_java(act + "." + n, ...)
            for m in re.finditer(r'for \(const char\* n : \{([^}]*)\}\)\s*\n?\s*register_java\((\w+)', text):
                for n in re.findall(r'"(\w+)"', m.group(1)):
                    names.add(m.group(2) + '|.' + n)
    return names


def main():
    jadx, lib, src = sys.argv[1], sys.argv[2], sys.argv[3]
    strings = lib_strings(lib)
    methods = java_methods(jadx)
    reg = registered(src)
    reg_names = set(r.split('|', 1)[1].lstrip('.').split('.')[-1] for r in reg)
    called = {k: v for k, v in methods.items() if k.rsplit('.', 1)[1] in strings}
    missing = sorted(k for k in called if k.rsplit('.', 1)[1] not in reg_names)
    print('Java methods named in libgk: %d; implemented: %d; missing: %d' % (len(called), len(called) - len(missing), len(missing)))
    for k in missing:
        print('  MISSING %s(%s)' % (k, called[k]))


if __name__ == '__main__':
    main()
