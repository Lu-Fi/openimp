#!/bin/sh
# ivdc_jpeg_bound_mutants.sh "<compiler and flags>": faults in the buffer rule of src/t30/helix_jpeg.c must fail
# ivdc_jpeg_bound_test (#2667)
cc=$1; r=../..; m=$(mktemp -d) || exit 1; trap 'rm -rf "$m"' EXIT
mkdir -p "$m/src/t30" "$m/tests/t41"; cp ivdc_jpeg_bound_test.c "$m/tests/t41/"; cp $r/src/t30/helix_jpeg.h "$m/src/t30/"
n=0; bad=0
mutant() { # sed expression
	n=$((n + 1)); sed "$1" $r/src/t30/helix_jpeg.c > "$m/src/t30/helix_jpeg.c"
	if cmp -s "$m/src/t30/helix_jpeg.c" $r/src/t30/helix_jpeg.c; then echo "mutant does not apply: $1"; bad=1; return; fi
	$cc -w -I$r/src/t30 -o "$m/t" "$m/tests/t41/ivdc_jpeg_bound_test.c" $r/src/core/imp_log_emit.c -lm -pthread 2>"$m/cc.log" ||
		{ echo "mutant does not build: $1"; head -3 "$m/cc.log"; bad=1; return; }
	if "$m/t" >/dev/null 2>&1; then echo "mutant not caught: $1"; bad=1; fi
}
mutant 's/{ 75, 468 }/{ 75, 368 }/'
mutant 's/ref\[k\] <= qt\[k\]/ref[k] <= qt[k] + 4/'
mutant 's/    slice.qt = header_qt;/    header_qt = qt;/'
mutant 's/^        \*use = coarse;/        *use = qt;/'
mutant 's/helix_jpeg.bound_refused \&\& need >= helix_jpeg.bound_refused/0/'
[ $bad = 0 ] && echo "ivdc_jpeg_bound_mutants: $n mutants caught"; exit $bad
