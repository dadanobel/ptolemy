#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Ptolemy's PowerPC disassembler against GNU as: what it prints must assemble back to the same word.

  test-disppc.py TEST_BINARY [SEED [N]]     TEST_BINARY is tests/disppc.c built; N fillings of every table row

Development tool: needs powerpc-linux-gnu-as and -ld (binutils-powerpc-linux-gnu). Lines the assembler refuses are
counted and listed by mnemonic (encodings it checks more strictly than the architecture does); they are not failures.
"""
import collections, os, re, struct, subprocess, sys, tempfile

AS, LD = 'powerpc-linux-gnu-as', 'powerpc-linux-gnu-ld'


def main():
    seed, n = (sys.argv[2:] + ['1', '40'])[:2] if len(sys.argv) < 4 else sys.argv[2:4]
    rows = [l.split(None, 2) for l in subprocess.run([sys.argv[1], seed, n], check=True, capture_output=True,
                                                     text=True).stdout.splitlines()]
    base = int(rows[0][0], 16)
    text = []
    for at, word, line in rows:  # a relative branch names its target: give the assembler the same target from "."
        w, target = int(word, 16), re.search(r'0x([0-9a-f]{8})$', line)
        if target and w >> 26 in (16, 18) and not w & 2:
            line = line[:target.start()] + '.%+d' % ((int(target.group(1), 16) - int(at, 16) + (1 << 31)) % (1 << 32) - (1 << 31))
        text.append(line)
    refused = collections.Counter()
    with tempfile.TemporaryDirectory() as tmp:
        s, o, b = (os.path.join(tmp, x) for x in ('t.s', 't.o', 't.bin'))
        for _ in range(3):
            open(s, 'w').write('\n'.join(text) + '\n')
            p = subprocess.run([AS, '-a32', '-mbig', '-mppc', '-many', '-mregnames', '-o', o, s], capture_output=True, text=True)
            if not p.returncode:
                break
            for line in set(int(x) for x in re.findall(r':(\d+): Error', p.stderr)):
                refused[rows[line - 1][2].split()[0]] += 1
                text[line - 1] = '.long 0x' + rows[line - 1][1]
        else:
            sys.exit(p.stderr[:2000])
        subprocess.run([LD, '-Ttext=0x%x' % base, '-e', '0x%x' % base, '--oformat', 'binary', '-o', b, o], check=True)
        words = struct.unpack('>%dI' % len(rows), open(b, 'rb').read()[:4 * len(rows)])
    bad = [(r, w) for r, w in zip(rows, words) if int(r[1], 16) != w]
    for r, w in bad[:40]:
        print('%s: %s "%s" assembles to %08x' % (r[0], r[1], r[2], w))
    unknown = sum(t.startswith('.long') for t in (r[2] for r in rows))
    print('%d words: %d differ, %d refused by the assembler %s, %d not decoded' %
          (len(rows), len(bad), sum(refused.values()), dict(refused) if refused else '', unknown))
    sys.exit(1 if bad or unknown else 0)


if __name__ == '__main__':
    main()
