# Non-API libimp symbols imported by vendor libraries (#1193)

Scan: every vendor `.so` of the Ingenic lib set (all SoC lib dirs and acceleration-modules) was checked for undefined symbols that the vendor libimp of that SoC defines and that are not `IMP_*` / `SU_*` (tool: `tools/internal_syms.py`). Only the IVS plugin `libpersonDet_inf.so` imports any:

| Symbol | SoCs | OpenIMP |
|---|---|---|
| `is_support_simd128` | T10, T20, T21, T23, T30, T31 | `src/t31/openimp_t31_state.c` (+ `openimp_simd128.h`), vendor logic with the per-SoC cpu-id mask |
| `ipu_csc_nv12_to_rgba(src_phys, dst_phys, w, h)` | T21, T31 (only these vendor libimp define it; on T10/T20/T23/T30 the plugin cannot load on the vendor stack either) | `src/t31/openimp_t31_ipu_csc.c`: the same `/dev/ipu` IPU call as the vendor, no software colour matrix |

T32/T33/T40/T41: the plugins import only `IMP_*` calls. Exported via `src/t40/libimp.map`.

Proof: `tests/t31/simd128_test.c` and `ipu_csc_test.c` against vectors from `tools/internal_syms_oracle.py` (the vendor functions under unicorn, libc/kernel seams stubbed), 0 differences, mutations killed (`make -C tests/t31`). Behaviour differences to the vendor: the unused `ipu_param` words are zeroed, and the vendor's 1 MiB OSD-pool cache flush is replaced by write-back/invalidate of the actual src/dst rmem buffers.
