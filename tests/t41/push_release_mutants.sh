#!/bin/sh
# push_release_mutants.sh <cc> (#2509): push_self_test must turn red when a release no longer wakes Encoder-0
# (the old fault the "no prompt encode after the release" check was written for).
CC=${1:-cc}
P=$(cd ../.. && pwd)
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
FLAGS="-std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -D_Static_assert(c,m)= -Wno-unused-result -I$P/include -I$P/src -I$P/src/t40 -DPLATFORM_T41"
LIBS="$P/src/t40/t4x_unbound.c $P/src/hw_encoder.c $P/src/t40/openimp_t41_ivdc.c $P/src/openimp_profile.c $P/src/t40/t31_stream_layout.c $P/src/core/imp_log_emit.c -no-pie -lpthread -lm"
python3 - "$P/src/t40/openimp_p2_encoder.c" "$T/enc.c" <<'PY' || exit 1
import sys
t = open(sys.argv[1]).read()
old = "        ch->push_returning--;\n        pthread_cond_broadcast(&ch->push_cond);\n"
if old not in t:
    sys.exit("mutation did not apply")
open(sys.argv[2], "w").write(t.replace(old, "        ch->push_returning--;\n"))
PY
sed "s|#include \"../../src/t40/openimp_p2_encoder.c\"|#include \"$T/enc.c\"|" push_self_test.c >"$T/t.c"
$CC $FLAGS -I. "$T/t.c" $LIBS -o "$T/mut" || exit 1
for i in 1 2 3; do
	if "$T/mut" >"$T/out.log" 2>&1; then echo "FAIL: mutant (release without wake-up) survived run $i"; exit 1; fi
	grep -q "round running out" "$T/out.log" || { echo "FAIL: mutant failed for another reason"; tail -3 "$T/out.log"; exit 1; }
done
echo "ok: push release mutant (no wake-up on release) died 3 times"
