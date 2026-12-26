# #2311 / #2316 (reviews K-01, K2-03), #2222, #2235: the installed public headers (include/imp) against the vendor headers
# of every SoC: sizeof, member offsets, bit field positions, enumerator values and the function prototypes (abi_probe.py).
#   make -C tests/abi check                one line per SoC, differences that are not in known/<SOC>.txt fail
#   make -C tests/abi check SOCS=T31 V=1   one SoC, also print the listed differences
#   make -C tests/abi exports              functions declared for a SoC whose library does not export them (#2526)
#   make -C tests/abi list SOCS=T31        differences that are not listed yet, in the known/ format
# known/<SOC>.txt lists what still differs with the reason / issue; a line whose difference is gone fails too.
# Headers: <SOC>_HEADERS (directory with imp/), else dl/thingino-raptor-hal of the firmware checkout.  Missing headers fail
# the step (#2225); T32_VENDOR_HEADERS_OPTIONAL=1 keeps a warning for hosts that cannot have them.
# Compiler: ABI_CC=<mipsel-linux-gcc> or the newest one of thingino-out (the real o32 layout, our layout asserts on), else
# only the host compiler (the same comparison with 8-byte pointers).
CC ?= cc
CXX ?= c++
PROJECT_DIR := $(abspath ../..)
ABI_DL := $(firstword $(wildcard $(PROJECT_DIR)/../../thingino-firmware-LuFi/dl/thingino-raptor-hal/git/ingenic-headers \
	/mnt/NVMe/git/thingino-firmware-LuFi/dl/thingino-raptor-hal/git/ingenic-headers))
ABI_CC ?= $(lastword $(sort $(wildcard $(PROJECT_DIR)/../../thingino-out/*/host/bin/mipsel-linux-gcc \
	$(HOME)/thingino-out/*/host/bin/mipsel-linux-gcc /mnt/NVMe/git/thingino-out/*/host/bin/mipsel-linux-gcc)))
SOCS ?= T10 T20 T20P T21 T23 T30 T31 T32 T33 T40 T41 T41L

# header release per SoC = the vendor library the OpenIMP code of that SoC is compared with.  T20P: the library build's own
# define pair.  T41 / T41L: the two IMPOSDRgnAttr layouts of #2315 (OPENIMP_T41_OSD_RGN_ATTR 256 / 432).
HDR_T10 := $(or $(T10_HEADERS),$(wildcard $(ABI_DL)/T10/3.12.0/zh))
HDR_T20 := $(or $(T20_HEADERS),$(wildcard $(ABI_DL)/T20/3.12.0/zh))
HDR_T20P := $(HDR_T20)
HDR_T21 := $(or $(T21_HEADERS),$(wildcard $(ABI_DL)/T21/1.0.33/zh))
HDR_T23 := $(or $(T23_HEADERS),$(wildcard $(ABI_DL)/T23/1.3.0/en))
HDR_T30 := $(or $(T30_HEADERS),$(wildcard $(ABI_DL)/T30/1.0.5/zh))
HDR_T31 := $(or $(T31_HEADERS),$(wildcard $(ABI_DL)/T31/1.1.6/en))
HDR_T32 := $(or $(T32_HEADERS),$(wildcard $(ABI_DL)/T32/2.2.0/en))
HDR_T33 := $(or $(T33_HEADERS),$(wildcard $(ABI_DL)/T33/2.0.2.1/en))
HDR_T40 := $(or $(T40_HEADERS),$(wildcard $(ABI_DL)/T40/1.3.1/en))
HDR_T41 := $(or $(T41_HEADERS),$(wildcard $(ABI_DL)/T41/1.2.5/en))
HDR_T41L := $(or $(T41L_HEADERS),$(wildcard $(ABI_DL)/T41/1.2.6/en))
DEF_T10 := -D PLATFORM_T10 -D PLATFORM_T20
DEF_T20P := -D PLATFORM_T20 -D PLATFORM_T21
DEF_T33 := -D PLATFORM_T32 -D PLATFORM_T33
DEF_T41L := -D PLATFORM_T41 -D OPENIMP_T41_OSD_RGN_ATTR=432
defs = $(or $(DEF_$(1)),-D PLATFORM_$(1))
KNOWN_T20P := known/T20.txt
PROBE := python3 abi_probe.py --ours $(PROJECT_DIR)/include --all-headers --proto $(if $(V),-v)

.PHONY: check ext list selftest syntax lib-layout exports $(addprefix abi-,$(SOCS))

check: selftest syntax lib-layout exports $(addprefix abi-,$(SOCS))

# #2526: a declared function is in the library of the SoC (docs/api_exports.json); no vendor headers needed
exports:
	@rc=0; $(foreach s,$(SOCS),python3 declared_exports.py --soc $(patsubst T41L,T41,$(patsubst T20P,T20,$(s))) --cc $(CC) \
		$(call defs,$(s)) || rc=1;) exit $$rc

$(addprefix abi-,$(SOCS)): abi-%:
	@$(if $(HDR_$*),true,echo "$(if $(T32_VENDOR_HEADERS_OPTIONAL),WARNING,ERROR): $* header abi test SKIPPED: no vendor headers (set $*_HEADERS)"; \
		$(if $(T32_VENDOR_HEADERS_OPTIONAL),true,false))
	@$(if $(HDR_$*),$(PROBE) --name "header-abi $* host" --allow $(or $(KNOWN_$*),known/$*.txt) --vendor $(HDR_$*) \
		--cc $(CC) --ours-flag='-D_Static_assert(c,m)=' $(call defs,$*))
	@$(if $(HDR_$*),$(if $(ABI_CC),$(PROBE) --name "header-abi $* o32" --allow $(or $(KNOWN_$*),known/$*.txt) \
		--vendor $(HDR_$*) --cc $(ABI_CC) $(call defs,$*),echo "header-abi $*: no mipsel compiler, host layout only"))

list:
	@$(foreach s,$(SOCS),$(PROBE) --list --name "# $(s)" --allow $(or $(KNOWN_$(s)),known/$(s).txt) --vendor $(HDR_$(s)) \
		--cc $(or $(ABI_CC),$(CC)) $(call defs,$(s));) true

# include/imp/openimp_abi_<soc>.h again from the vendor headers (after a change of a header or of the export list)
ext:
	@set -e; $(foreach s,$(filter-out T20P,$(SOCS)),python3 $(PROJECT_DIR)/tools/gen_abi_ext.py --soc $(patsubst T41L,T41,$(s)) \
		--name $(shell echo $(s) | tr A-Z a-z) --vendor $(HDR_$(s)) --cc $(or $(ABI_CC),$(CC)) $(call defs,$(s));)

# the probe itself: small header pairs with one difference of each kind
selftest:
	@python3 abi_probe_selftest.py $(CC)

# no vendor headers needed: every public header alone, as C and C++, per SoC; a lone PLATFORM_T10 / PLATFORM_T33 is refused
syntax:
	@set -e; for s in "-DPLATFORM_T20" $(foreach s,$(SOCS),"$(subst -D ,-D,$(call defs,$(s)))"); do \
		for h in $(notdir $(wildcard $(PROJECT_DIR)/include/imp/*.h)); do \
			echo "#include <imp/$$h>" | $(CC) -std=gnu99 -Wall -Wextra -Werror '-D_Static_assert(c,m)=' $$s \
				-I$(PROJECT_DIR)/include -fsyntax-only -x c - || { echo "FAIL $$s $$h (C)"; exit 1; }; \
			echo "#include <imp/$$h>" | $(CXX) -std=c++11 -Wall -Wextra -Werror -Wno-pedantic '-D_Static_assert(c,m)=' $$s \
				-I$(PROJECT_DIR)/include -fsyntax-only -x c++ - || { echo "FAIL $$s $$h (C++)"; exit 1; }; \
		done; done
	@for s in T10 T33; do ! echo "#include <imp/imp_common.h>" | $(CC) -DPLATFORM_$$s -I$(PROJECT_DIR)/include \
		-fsyntax-only -x c - 2>/dev/null || { echo "FAIL: PLATFORM_$$s alone is accepted"; exit 1; }; done
	@echo "header syntax: every include/imp header compiles alone as C and C++ for $(SOCS)"

# the public types against the layouts the library is compiled with: host (readable), then o32 (same table = same assembly)
LAYOUT_FLAGS = -std=gnu99 -Wall -Wextra -Werror -I$(PROJECT_DIR)/include -I$(PROJECT_DIR)/src
LIBDEF_T10 := -D PLATFORM_T20 -D PLATFORM_T21
LIBDEF_T20 := $(LIBDEF_T10)
libdefs = $(or $(LIBDEF_$(1)),$(call defs,$(1)))
lib-layout:
	@mkdir -p $(PROJECT_DIR)/build/tests/abi
	@set -e; b=$(PROJECT_DIR)/build/tests/abi; $(foreach s,$(SOCS), \
		$(CC) $(LAYOUT_FLAGS) '-D_Static_assert(c,m)=' $(call defs,$(s)) -DHOST64 -DPUBLIC -c lib_layout.c -o $$b/pub-$(s).o; \
		$(CC) $(LAYOUT_FLAGS) '-D_Static_assert(c,m)=' $(call libdefs,$(s)) -DHOST64 -c lib_layout.c -o $$b/lib-$(s).o; \
		$(CC) lib_layout_main.c $$b/pub-$(s).o $$b/lib-$(s).o -o $$b/layout-$(s); $$b/layout-$(s) $(s); \
		$(if $(ABI_CC),$(ABI_CC) $(LAYOUT_FLAGS) $(call defs,$(s)) -DPUBLIC -DTABLE=t -S lib_layout.c -o $$b/pub-$(s).s; \
		$(ABI_CC) $(LAYOUT_FLAGS) $(call libdefs,$(s)) -DTABLE=t -S lib_layout.c -o $$b/lib-$(s).s; \
		cmp $$b/pub-$(s).s $$b/lib-$(s).s || { echo "FAIL $(s): o32 layout of the public and the library types"; exit 1; };))
	@$(if $(ABI_CC),echo "library layout o32: equal for $(SOCS)",echo "library layout: no mipsel compiler, host layout only")
