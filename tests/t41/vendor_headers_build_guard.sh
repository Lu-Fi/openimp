#!/bin/sh
# vendor_headers_build_guard.sh [project]   (Lu-Fi/openimp#2415, no cross compiler, no vendor headers)
# imp_isp.h of the T41 1.2.0 en headers closes one doc comment with "* /": with -I it stops build-t41.sh
# under -Werror=comment. Runs the real build-t41.sh with the host compiler behind a small wrapper that only
# preprocesses a source including a header with the same fault, with the include options of the script.
P=$(CDPATH= cd -- "${1:-$(dirname "$0")/../..}" && pwd)
W=$(mktemp -d) || exit 1
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/hdr/imp" "$W/out"
: >"$W/hdr/imp/imp_audio.h"
printf '/**\n * doc\n * /\nint a(void);\n/**\n * doc\n */\nint b(void);\n' >"$W/hdr/imp/imp_isp.h"
printf '#include <imp/imp_isp.h>\nint c(void);\n' >"$W/probe.c"
cat >"$W/x-gcc" <<EOW
#!/bin/sh
# keep only the options the fault depends on
hdr=
for a in "\$@"; do case \$a in *"$W/hdr"*) hdr=1 ;; esac; done
[ -n "\$hdr" ] || exit 0
echo x >>"$W/calls"
opt=
while [ \$# -gt 0 ]; do
	case \$1 in
	-isystem | -I) opt="\$opt \$1 \$2"; shift ;;
	-I* | -W*) opt="\$opt \$1" ;;
	esac
	shift
done
exec ${CC:-cc} \$opt -fsyntax-only "$W/probe.c"
EOW
printf '#!/bin/sh\nexit 0\n' >"$W/x-tool"
chmod +x "$W/x-gcc" "$W/x-tool"
for t in ar strip readelf objcopy nm objdump ld; do cp "$W/x-tool" "$W/x-$t"; done
# the link and what follows it have no objects here: only the compile steps count
THINGINO_DIR=/nonexistent TOOLCHAIN_PREFIX="$W/x" T41_HEADERS="$W/hdr" T41_OUTPUT_DIR="$W/out" \
	sh "$P/build-t41.sh" >"$W/log" 2>&1
n=$(grep -c x "$W/calls" 2>/dev/null)
want=$(grep -c '"\$T41_HEADERS"' "$P/build-t41.sh")
# one of the lines is a loop over three sources
if grep -q 'Werror=comment\|error:' "$W/log" || [ "${n:-0}" -lt "$want" ]; then
	echo "FAIL #2415: build-t41.sh stops on a fault in the vendor header (${n:-0} of $want+ compiles)"
	head -3 "$W/log"
	exit 1
fi
echo "vendor_headers_build_guard: PASS ($n compiles)"
