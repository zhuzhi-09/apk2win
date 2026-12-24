"""Shows how two outputs of probe.sh differ, section by section.  usage: compare.py <phone.txt> <ours.txt>"""
import sys


def load(path):
    out, name = {}, None
    for line in open(path, encoding="utf8", errors="replace"):
        line = line.rstrip()
        if line.startswith("=== "):
            name = line[4:]
            out[name] = []
        elif name and line:
            out[name].append(line)
    return out


phone, ours = load(sys.argv[1]), load(sys.argv[2])
for name in phone:
    a, b = phone[name], ours.get(name, [])
    if name == "props":  # which there are; the values differ from phone to phone
        a, b = ([x.split("]")[0].strip("[") for x in v] for v in (a, b))
    missing, extra = [x for x in a if x not in set(b)], [x for x in b if x not in set(a)]
    if not missing and not extra:
        continue
    print(f"\n## {name}: {len(missing)} only on the phone, {len(extra)} only here")
    for sign, items in (("-", missing), ("+", extra)):
        for x in items[:40]:
            print(f"  {sign} {x[:160]}")
        if len(items) > 40:
            print(f"  {sign} ... {len(items) - 40} more")
