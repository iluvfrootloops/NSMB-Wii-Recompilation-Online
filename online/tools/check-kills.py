"""Checks a test run's client logs: no enemy one player defeated shows up again for another.
   python check-kills.py [testrun dir]"""
import glob, os, re, sys

root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'testrun')
taken, died, appears, kept, events = {}, {}, [], 0, []
for c in sorted(glob.glob(os.path.join(root, 'c*'))):
    logs = sorted(glob.glob(os.path.join(c, 'UserData', 'NewerWiiSaveData', 'Logs', '*', 'console.log')))
    if not logs:
        continue
    name = os.path.basename(c)
    for line in open(logs[-1], encoding='utf-8', errors='replace'):
        m = re.search(r'online: enemy ([0-9A-F]{12}) (appears|taken|kept out|died here).*\(t=(\d+)\)', line)
        if m:
            key, what, t = m.group(1), m.group(2), int(m.group(3))
            if what == 'died here':
                died.setdefault(key, (name, t))
            elif what == 'taken':
                taken.setdefault(key, (name, t, line.strip()))
            elif what == 'appears':
                appears.append((name, key, t))
            else:
                kept += 1
            continue
        m = re.search(r'online: (test: .*|course \d-\d area \d.*)', line)
        if m:
            events.append((name, m.group(1)))
for e in events:
    print('%s: %s' % e)
# An enemy that died in one game (its dEn_c death flag: the truth, reported or not) must not be made
# again in another game a second or more later.
bad = [(n, k, t) for n, k, t in appears if k in died and died[k][0] != n and died[k][1] < t - 1000]
unreported = [k for k in died if k not in taken]
print('enemies died: %d (reported: %d, not reported: %d), kept out: %d, enemy appearances: %d' %
      (len(died), len(died) - len(unreported), len(unreported), kept, len(appears)))
for n, k, t in bad:
    v = int(k, 16)
    print('BUG: %s made enemy %s (sprite type %d at %d,%d) %.1f s after %s saw it die' %
          (n, k, (v >> 32) & 0xFFFF, (v >> 16) & 0xFFFF, v & 0xFFFF, (t - died[k][1]) / 1000, died[k][0]))
print('PASS' if not bad else 'FAIL (%d)' % len(bad))
