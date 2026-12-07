import json, sys
base = sys.argv[1]
f = json.load(open(base + "/behav_factory.json"))["events"]
r = json.load(open(base + "/behav_rebuild.json"))["events"]
n = min(len(f), len(r))
for i in range(n):
    if f[i] != r[i]:
        print("first-diff @%d:" % i)
        print("F:", f[i][:130])
        print("R:", r[i][:130])
        break
else:
    print("identical prefix %d rows; F=%d R=%d rows" % (n, len(f), len(r)))
    for e in r[n:n + 8]:
        print("R:", e[:140])
