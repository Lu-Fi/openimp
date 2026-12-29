# #2553: range flag of the H.264 / H.265 headers against the ISP's CSC (T31, T40, T41, T21, T23)
# #2568: the matrix of T21 / T23 too (T32 / T33: tests/t32 vui)
CC ?= cc
D := build/tests/vui-range
FLAGS := -std=gnu99 -O1 -w '-D_Static_assert(a,b)=' -Iinclude -Isrc -Isrc/t30 -Isrc/t30/h264enc
LIBS := -pthread -no-pie -Wl,--unresolved-symbols=ignore-all
SOCS := T31 T40 T41 T21 T23
MSOCS := T31 T40 T41 T21 T23
DEF_T41 := -DPLATFORM_T40

check: $(SOCS:%=run-%) $(MSOCS:%=matrix-%) csc-range csc-sync csc-sync-calls sps-order

run-%:
	mkdir -p $(D)
	$(CC) $(FLAGS) -DPLATFORM_$* $(DEF_$*) tests/core/vui_range_test.c $(LIBS) -o $(D)/$*
	timeout 30 $(D)/$*

# #2554: matrix_coefficients of the same headers
matrix-%:
	mkdir -p $(D)
	$(CC) $(FLAGS) -DPLATFORM_$* $(DEF_$*) tests/core/vui_matrix_test.c $(LIBS) -o $(D)/matrix-$*
	timeout 30 $(D)/matrix-$*

# #2581 / #2583: restart reset, six presets, T32 / T33 start range (header only)
csc-range:
	mkdir -p $(D)
	$(CC) $(FLAGS) -DPLATFORM_T32 tests/core/csc_range_test.c -o $(D)/csc-range
	timeout 30 $(D)/csc-range

# #2586: the SPS refresh runs again after the scene-cut decision (the second call follows helix_eprc_scene_cut)
sps-order:
	awk '/helix_eprc_scene_cut\(encoder\)/ {s=1} s && /t30_csc_sps_refresh\(encoder, idr\)/ {f=1} END {exit !f}' src/t30/t30_helix_encoder.c

# #2607 / #2609: tags from the driver's CSC, one read of the CSC block per sensor start
csc-sync: $(MSOCS:%=sync-%) sync-T32

sync-%:
	mkdir -p $(D)
	$(CC) $(FLAGS) -DPLATFORM_$* $(DEF_$*) tests/core/csc_sync_test.c -o $(D)/sync-$*
	timeout 30 $(D)/sync-$*

# every EnableSensor asks with restart = 1, every EnableTuning with 0
csc-sync-calls:
	sh tests/core/csc_sync_calls.sh
