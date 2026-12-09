#!/bin/sh
# test_offline.sh - test integrado determinista del modo offline de csnmags.
# No arranca anillos ni Earthworm: genera un trace y un hypos.jsonl sintéticos.
set -e
cd "$(dirname "$0")/.."

mkdir -p test/tmp test/responses
for s in TST1 TST2; do
    for c in HHZ HHN HHE; do
        printf 'CONSTANT 1.0\nZEROS 0\nPOLES 0\n' > "test/responses/${s}_${c}_C1.pz"
    done
done

./test/gen_hypos test/tmp/hypos.jsonl
./test/gen_traces  test/tmp/test.traces

./csnmags test/csnmags_test.d test/tmp/hypos.jsonl test/tmp/test.traces \
    --out test/tmp/out1.jsonl > test/tmp/log1.txt
./csnmags test/csnmags_test.d test/tmp/hypos.jsonl test/tmp/test.traces \
    --out test/tmp/out2.jsonl > test/tmp/log2.txt

if ! diff -q test/tmp/out1.jsonl test/tmp/out2.jsonl >/dev/null; then
    echo "test_offline: FALLO - no es determinista"
    diff test/tmp/out1.jsonl test/tmp/out2.jsonl || true
    exit 1
fi

if ! grep -qE '"ML":[0-9]' test/tmp/out1.jsonl; then
    echo "test_offline: FALLO - ML no calculada"
    cat test/tmp/out1.jsonl
    exit 1
fi

# TST1 tiene P y S; TST2 solo S. El ancla de ML es la P: nML debe ser 1.
if ! grep -q '"nML":1' test/tmp/out1.jsonl; then
    echo "test_offline: FALLO - la S contó como ancla de ML (nML != 1)"
    cat test/tmp/out1.jsonl
    exit 1
fi

# Test integrado --test-arc con profundidad 125.40 km y centésimas implícitas Hyp2000
python3 - <<'PY'
# T0 = 1700000000.0 -> 2023-11-14 22:13:20.00 UTC
h = list(" " * 197)
def put(buf, off, s):
    for i, ch in enumerate(s):
        buf[off + i] = ch
put(h, 0,   "2023111422132000")   # originTime YYYYMMDDHHMMSSSS
put(h, 16,  "33S1200")            # -33.20 deg
put(h, 23,  "071W1200")           # -71.20 deg
put(h, 31,  "12540")              # depth = 125.40 km
put(h, 136, "9001      ")         # qid
put(h, 178, "   1")               # version

p1 = list(" " * 120)
put(p1, 0,   "TST1 ")
put(p1, 5,   "C1")
put(p1, 9,   "HHZ")
put(p1, 13,  "IP0")               # P phase, weight 0
put(p1, 17,  "202311142213")      # YYYYMMDDHHMM
put(p1, 29,  " 2500")             # P at 25.00 s (T0 + 5.0 s)
put(p1, 41,  " 2900")             # S at 29.00 s (T0 + 9.0 s)
put(p1, 46,  "ES0")               # S phase, weight 0
put(p1, 111, "--")

with open("test/tmp/test.arc", "w") as f:
    f.write("".join(h) + "\n")
    f.write("$\n")
    f.write("".join(p1) + "\n")
    f.write("$\n")
PY

./csnmags --test-arc test/csnmags_test.d test/tmp/test.arc test/tmp/test.traces > test/tmp/arc.txt
if ! grep -qE 'ARC 9001: ML=[0-9.-]+\(1\).*Ms=0\.00\(0\)' test/tmp/arc.txt; then
    echo "test_offline: FALLO --test-arc"
    cat test/tmp/arc.txt
    exit 1
fi

echo "test_offline OK"
