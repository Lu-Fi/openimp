<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/banner-dark.svg">
    <img src="docs/assets/banner.svg" alt="OpenIMP - OSS stack for Ingenic SoCs" width="560">
  </picture>
</p>

<h1 align="center">OpenIMP</h1>

<p align="center">

[![license](https://img.shields.io/badge/license-per%20file-blue)](NOTICE)
[![SoCs](https://img.shields.io/badge/SoC-T10%20%C2%B7%20T20%20%C2%B7%20T21%20%C2%B7%20T23%20%C2%B7%20T30%20%C2%B7%20T31%20%C2%B7%20T32%20%C2%B7%20T33%20%C2%B7%20T40%20%C2%B7%20T41-3e63dd)](#status)
[![status](https://img.shields.io/badge/open%20stack-device%20tested-30a46c)](#status)
[![branch aperto](https://img.shields.io/badge/branch-aperto-e5484d)](https://github.com/opensensor/openimp/tree/aperto)
[![thingino](https://img.shields.io/badge/thingino-integrated-orange)](https://github.com/themactep/thingino-firmware)
[![platform](https://img.shields.io/badge/platform-MIPS%20%C2%B7%20Linux%203.10%20%C2%B7%204.4%20%C2%B7%207.x%20(experimental)-lightgrey)](#build)
[![last commit (next)](https://img.shields.io/github/last-commit/Lu-Fi/openimp/next?label=last%20commit%20(next))](https://github.com/Lu-Fi/openimp/commits/next)
[![latest tag](https://img.shields.io/github/v/tag/Lu-Fi/openimp?label=latest%20tag)](https://github.com/Lu-Fi/openimp/tags)
[![PRs welcome](https://img.shields.io/badge/PRs-welcome-brightgreen)](https://github.com/opensensor/openimp/pulls)

</p>

OpenIMP is an open replacement for Ingenic's closed `libimp.so` (the IMP video,
encoder, OSD, IVS and audio API). Together with
[open-tx-isp](https://github.com/opensensor/open-tx-isp) (the open ISP kernel driver) and
a camera application it forms an open camera stack
for Ingenic T10, T20, T21, T23, T30, T31, T40 and T41 SoCs; T32 and T33 joined the Release 1 gate on 2026-11-25. The public API is the
vendor IMP API, so existing camera applications link against it unchanged.

The `aperto` branch carries the released open stack (RC3 `v2026.11.07-rc3`, device-tested on
T10/T20/T21/T23/T30/T31/T40/T41; T32/T33 came after RC3) on top of the original `main` line; see [Branches and releases](#branches-and-releases).
Current development happens daily on [Lu-Fi `next`](https://github.com/Lu-Fi/openimp/tree/next); since RC3 it gained light-box gate runs per SoC and the Release 1 soak gate (as of 2027-01-01, 2 of 10 SoCs have a green light-box run plus a 3-day soak of the box camera; Release 1 is not tagged yet, current state in the [release gates](docs/FEATURE_MATRIX.md#release-gates)), and the T32/T33 API now follows the vendor 2.2.0 library (QEMU, T33 also on the T33L module); details in [CHANGELOG.md](CHANGELOG.md).

## Status

Open stack = open-tx-isp + OpenIMP. **Newest release candidate: RC3 `v2026.11.07-rc3` (OpenIMP and open-tx-isp tag `v2026.11.07-rc3`, timps v1.12.0; RC3 gate green): release note [docs/releases/RC3.md](docs/releases/RC3.md), [GitHub release](https://github.com/Lu-Fi/openimp/releases/tag/v2026.11.07-rc3), rendered feature matrix: **[https://lu-fi.github.io/openimp/feature-matrix.html](https://lu-fi.github.io/openimp/feature-matrix.html)**, start page with the light-box protocols: **[https://lu-fi.github.io/openimp/](https://lu-fi.github.io/openimp/)**.** Previous: **RC2 `v2026.10.25-rc2`** ([docs/RELEASE_NOTES_RC2.md](docs/RELEASE_NOTES_RC2.md)), **RC1 v2026.10.11-rc1: openimp fe9307c (agg-35 687a68e4 + docs), open-tx-isp 191be6c5 (agg-35 6e464ac7 + docs).** RC3 gate SoCs: T10, T20, T21, T23, T30, T31, T40, T41; T32 and T33 joined the Release 1 gate on 2026-11-25. The agg-35 soak of 2026-10-10/11 on 10 cameras was clean (0 oopses, 0 unexplained reboots, 0 application restarts). Release notes and known issues: [CHANGELOG.md](CHANGELOG.md). The per-SoC table below is a short summary as of RC3 (2026-11-07); the authoritative per-feature state is the matrix.

| SoC | Status |
|---|---|
| T10 | Runs the open stack from a flashed image (H.264, hardware JPEG/MJPEG, second stream, OSD, motion detection, day/night, image controls, AE/AWB); RC3 gate: all 228 streamer-used function cells work, OEM rate controller and `SetChnRcTrigLevel` checked against the vendor library. |
| T20 | Fully open from a flashed image; RC3 gate (228/228 streamer-used function cells work); OEM rate controller default with macroblock rate control, A/B against the vendor stack measured. |
| T21 | Fully open from a flashed image; RC3 gate (252/252 streamer-used function cells work); vendor-identical rate controller, reference-buffer sharing on. |
| T23 | Fully open, native Helix H.264 encoder, no vendor helper (2 h 34 min soak); optional IVDC direct mode (`direct_mode=1`) like the vendor 1.3.0. Frequent Helix frame drops fixed (residual interrupt 0x100, kernel patch merged upstream); the rare single Helix encode error (errno 5) has not recurred since the kernel fix (0 errors in 6 days, provisionally closed); software rotation 90/270 up to 1280x720 (beyond vendor); no real WDR yet. RC3 gate. |
| T30 | Runs the open stack on the T30X lab camera (since 2026-11-03, gate SoC for RC3): H.264 at 2048x1536/1080p/720p + sub-stream, H.265 on the Radix encoder with vendor-equal CBR and live rate-control changes, OEM picture rate controller (bit-exact), calm first stream window, software rotation, ISP bypass graph (RAW). Device tests per issue (#208, #209, #216, #218, #228). |
| T31 | Reference SoC. H.264, HEVC, hardware JPEG, OSD, rotation, AEC; RC3 gate; optional ISP bypass graph (default off). |
| T40 | Runs the open stack (open-tx-isp driver + OpenIMP) from a flashed image on the T40XP test camera (sc830ai): H.264/H.265, day/night, AE/AWB and the tuning API with device tests. Vendor-equal picture in a fair light-box comparison against the vendor stack (2026-11-07, #84): same brightness and white balance at the same exposure, luma and chroma noise vendor-equal, AE target and metering from the hardware statistics like the OEM (`ae_compensation` 40..200: Y 94..137 vs vendor 92..142, #232), night floor per tuning bank; streamer CPU 0.34 % vs 2.26 % on the vendor stack. Only the sc830ai board is device-tested. |
| T41 | Runs from a flashed image with H.264 and H.265 on the test cameras, with day/night and AE/AWB; RC3 gate (all 253 streamer-used function cells work); the API coverage is strict (every vendor function has a case). Open items are tracked in the GitHub issues (label `soc:T41`). |
| T32 | Release 1 gate since 2026-11-25 (not part of RC3): runs the open stack on the PRJ007 module (gc4653); streamer-used functions device-proven, ISP privacy masks device-checked (2026-12-26). Light box and 72 h soak open. |
| T33 | Release 1 gate since 2026-11-25 (not part of RC3): runs the open stack on a T33L module (bench, not in the light box); H.264 and sub-stream device-proven. Light box and 72 h soak open. |

### Completeness

Vendor IMP/SU functions per SoC on 2026-12-28, `next` after RC3 `v2026.11.07-rc3` (from the "All areas" coverage summary of [FEATURE_MATRIX](docs/FEATURE_MATRIX.md#coverage-summary); rendered: https://lu-fi.github.io/openimp/feature-matrix.html). "Works" = device-tested or vendor no-op (a round trip counts as working); "implemented" = exists but not device-tested; gaps = error, missing, stub or cache-only; "?" = state not yet judged. All streamer-used functions work on every gate SoC (RC3 gate).

| SoC | Vendor functions | Works | Implemented, not device-tested | Gaps | ? | Status |
|---|--:|--:|--:|--:|--:|---|
| T10 | 331 | 331 (100.0 %) | 0 | 0 | 0 | RC3 gate |
| T20 | 331 | 331 (100.0 %) | 0 | 0 | 0 | RC3 gate |
| T21 | 335 | 335 (100.0 %) | 0 | 0 | 0 | RC3 gate |
| T23 | 461 | 459 (99.6 %) | 2 | 0 | 0 | RC3 gate |
| T30 | 352 | 352 (100.0 %) | 0 | 0 | 0 | RC3 gate |
| T31 | 403 | 401 (99.5 %) | 2 | 0 | 0 | RC3 gate |
| T40 | 389 | 388 (99.7 %) | 0 | 1 (ISP tuning; no streamer calls it) | 0 | RC3 gate |
| T41 | 427 | 427 (100.0 %) | 0 | 0 | 0 | RC3 gate |
| T32 | 603 | 601 (99.7 %) | 0 | 2 | 0 | Release 1 gate (device: PRJ007 module; streamer functions 258/258; light box and 72 h open) |
| T33 | 573 | 573 (100.0 %) | 0 | 0 | 0 | Release 1 gate (device: T33L module; streamer functions 258/258; light box and 72 h open) |

T32 and T33 joined the Release 1 gate on 2026-11-25; cells not yet judged on a device were checked in QEMU against the vendor libraries. T32 runs the open stack on the PRJ007 module since 2026-11-24 (first device API test the same day; bench, no light box yet). T33 runs the open stack on a T33L module since 2026-11-14; its "works" cells are device-tested (first full device API test on the module 2026-11-17, plus the later device checks) or vendor no-ops; the module is on the bench, not in the light box.

The counts follow `next` and are refreshed by hand after each merge round (the generated source is the FEATURE_MATRIX). Release notes (index: [docs/releases/](docs/releases/README.md)): [docs/releases/RC3.md](docs/releases/RC3.md) (RC3), [docs/RELEASE_NOTES_RC2.md](docs/RELEASE_NOTES_RC2.md) (RC2), [docs/RELEASE-v2026.10.11-rc1.md](docs/RELEASE-v2026.10.11-rc1.md) (RC1).

Details per feature and SoC: [FEATURE_MATRIX](docs/FEATURE_MATRIX.md).
History: [CHANGELOG.md](CHANGELOG.md) and the full
[OPEN_STACK_CHANGELOG](docs/OPEN_STACK_CHANGELOG.md).
Only device-tested behaviour is listed as working; everything else is marked as pending.

## Where it is better than the vendor stack

Measured on a T20 at night, same scene, same application, only libimp and the ISP driver differ:

| Metric | Vendor | Open |
|---|---|---|
| application CPU (all threads) | 25.2 % | 10.5 % |
| snapshot latency (mean of 10) | 0.45 s | 0.20 s |
| application RSS | 6.8 MB | 3.7 MB |

Other points, all device-tested:

- T20 and T10: about 8 MB more free RAM after the unused V4L2 frame pool was switched off.
- libimp is about 0.5-0.6 MB instead of 1.0-1.3 MB; T21 has 2.76 MB instead of ~1.2 MB free video memory.
- Reference-frame sharing on T21/T23 saves ~1.5 MB.
- Reload and stop robustness: 10 stop/start and reload cycles without an oops.
- Privacy masks stay: the CPU draws the OSD covers while the IPU fails, and ISP mask windows are cut to the picture instead of being dropped (T31 and T23 cameras, 2026-12-26). Masks also survive a sensor restart and are in the first frame (T23; T31, T32, T33 measured without loss), and on T40 no frame without them reaches a reader (2026-12-26).
- Controls and noise reduction that the vendor ignores act on T10/T20/T21; real motion detection on T20/T21/T30; HEVC fails cleanly on SoCs without HEVC hardware.
- Motion detection v2 (per-cell background model, suppression after IR/gain jumps, bounding boxes and strength through the versioned `OpenIMP_IVS_MoveGetResultEx` API) is on by default; `OPENIMP_MOTION_V2=0` restores the vendor algorithm. Device-tested on T20 and T23 over one night.
- Memory diagnostics: rmem peak logging and a shortfall message with a concrete `rmem=<n>M` suggestion instead of silent degradation (see the wiki page Memory).
- T23 kernel fast start (`fast_start=1` in open-tx-isp, default off): the library reserves the kernel-primed channel 0 buffers and adopts them as its first pool like the vendor RVBMPool0; first snapshot about 120 ms earlier on a T23 test camera. User page: [T23_FAST_START.md](https://github.com/Lu-Fi/open-tx-isp/blob/next/docs/T23_FAST_START.md)

Integration notes for application authors, env switches and defaults:
[OPENIMP_BEYOND_VENDOR](docs/OPENIMP_BEYOND_VENDOR.md).

## Build

OpenIMP is cross-built for MIPS against a Thingino firmware checkout that already built
the target (toolchain and headers come from its `output/` tree).

```sh
export THINGINO_DIR=/path/to/thingino-firmware      # checkout with a built target
make t31                    # or t20 t21 t23 t30 t40 t41; equivalent: ./build-for-device.sh T31
```

- Each `build-<soc>.sh` takes the toolchain from `THINGINO_DIR` (override with
  `TOOLCHAIN_PREFIX`, `<SOC>_TARGET`, `<SOC>_OUTPUT_DIR`; T20 reuses the T21 script).
  T40/T41 additionally need the vendor header root (`T41_HEADERS`, auto-detected in the Thingino build tree via `thingino-raptor-hal`).
- Output: `build/<soc>/libimp.so` and `build/<soc>/openimp-tuningd`. A build is rejected if the library depends on an OEM `libimp.so`.
- `make t21 OPENIMP_SW_JPEG=1` builds the software JPEG fallback for T20/T21/T23/T30.
- `make install PLATFORM=T31 PREFIX=...` installs headers, library and tuning daemon.
- `make check` runs the host tests (rate-control oracles, T23/T30/T31/T40/T41 checks). The steps run `CHECK_JOBS` at a time (default nproc, max 8; `CHECK_JOBS=1` = one by one); the timing-sensitive steps in `CHECK_SERIAL` run one by one after the parallel part. Each step prints one output block in `CHECK_STEPS` order, a `=== step <st>: PASS|FAIL <s> s` line and a duration table; the exit code fails when any step fails.
- `BUILD.md` describes an older host build and is outdated; the scripts above are authoritative.

## QEMU scene AE/AWB regression

`tools/qemu/scene_ae_test.sh <t31|t20|t20j> <grey|step|ramp_up|ramp_down|tint|all>` plays a synthetic video through the
`scene=` input of the QEMU image-sensor model (ingenic QEMU 0.7.14 or newer) into the open ISP stack and checks what AE and
AWB do with it. The clips come from `tools/qemu/gen_scenes.sh` (ffmpeg lavfi only, no camera pictures; 320x180, 15 fps,
90 s, looped by the model): static grey, brightness ramp up and down, a dark-to-bright step at 30 s, and a warm-to-cool
tint shift (Cb/Cr 103/153 to 153/103) from 20 to 70 s.

- The script boots the SoC's flash image read-only (`snapshot=on`) on the QEMU in `$Q/build` (`taskset -c 2-15 nice -n 19`,
  one QEMU at a time), starts the ISP stack with day/night switching neutralised, and runs `tools/qemu/ae_sample.sh` in the
  guest: once per loop (about 1 to 2 s of guest time on this emulated CPU) it records the sensor's integration time and gains,
  the ISP EV value, the WB weighted gains and colour temperature, the running mode, the ISP frame counter and (T31) the AE
  luma. The clock is the frame counter divided by the frame rate, so the time axis is the scene's own.
- `tools/qemu/ae_analyze.py` writes `audit/qemu-scene/<soc>-<stack>-<clip>.{txt,json,csv,png}` and exits 1 on a failed check:
  convergence time, steady state, overshoot after the step, exposure direction against the scene (rank correlation over the
  ramp), final luma against the grey-run target, AE not stuck at a limit, and the red/blue gain ratio and colour
  temperature moving the right way under the tint. The limits are in the `LIMITS` table of the script.
- Limits of the model (QEMU 0.7.14): only some sensor models turn the exposure into picture brightness (jxf22, gc2053,
  sc4236, os02g10, os08c10, cv2005). With sc2336 (T31) and jxf23 (T20) the picture does not follow the exposure, the AE loop
  stays open, and the script judges the exposure (direction, settling, overshoot) instead of the luma. `t20j` is the T20X
  image with the jxf22 and is the closed-loop T20 case. The T20 driver has no AE luma query; there the exposure is judged.
- AWB on T20: the driver's AWB waits for four AE-stable frames before it moves the gains. With jxf23 (open AE loop) the AE
  never settles, so `t20 tint` cannot pass. That is a limit of the model, not of the driver. `t20j tint` is the T20 AWB
  check. Until #353 (open-tx-isp fix; jxf22 bin with four calibrated light sources), the T20 AWB did not run with jxf22 at all.
  With the fix, `t20j tint` passes the direction checks. The time correlation stays below the limit because the gains
  hold during the AE settling at the start of the clip.
- T31 snapshots while an H.264 stream runs crash the daemon with SIGBUS in QEMU 0.7.14 (#354). This is not a library bug.
  The hardware JPEG path maps its coherent EP1 buffer through the AVPU driver (`GET_DMA_MMAP`). The 3.10 MIPS kernel's
  `dma_common_mmap` turns the uncached KSEG1 address into the physical alias 0x2xxxxxxx (DDR + 512 MiB). The T31 model has
  no DDR alias there, so the first store (the EP1 `memset`) is a data bus error. Real T31 hardware works. In QEMU, take
  snapshots without a running H.264 consumer or set `OPENIMP_T31_HW_JPEG=0`; the model would need a DDR alias at 0x20000000.
- The vendor stack cannot be tested this way: the `1a-*` images carry only the open stack and the guest has no network or
  other path for the vendor driver and library (the serial console is the only way in).

Results and the raw samples of the last run are in `audit/qemu-scene/`.

## Integration in Thingino

The packages `openimp` (this repository) and `open-tx-isp` (kernel driver) are in the upstream
[thingino-firmware](https://github.com/themactep/thingino-firmware) branch `aperto`
([#1756](https://github.com/themactep/thingino-firmware/pull/1756)), selected with
`BR2_PACKAGE_THINGINO_ISP_OPEN` (menu "ISP stack"). The `aperto` branches of thingino-firmware (upstream and Lu-Fi) pin
both packages to the tag `v2026.11.07-rc3` (sources `Lu-Fi/openimp` and `Lu-Fi/open-tx-isp`) and timps to v1.12.0 at RC3 (the upstream `aperto` branch has moved on to timps v1.12.1);
the upstream pull request for RC3 is [#1945](https://github.com/themactep/thingino-firmware/pull/1945) (merged 2026-11-07). Both replace the proprietary `libimp.so` and `tx-isp-<soc>.ko`; the
SDK sensor, audio and AVPU modules stay; T23 runs fully on OpenIMP without any vendor helper. The
kernel VPU/rmem stability patches
([#1748](https://github.com/themactep/thingino-firmware/pull/1748),
[#1752](https://github.com/themactep/thingino-firmware/pull/1752)) and the optional boot guard
`BR2_PACKAGE_THINGINO_ISP_GUARD` ([#1749](https://github.com/themactep/thingino-firmware/pull/1749),
default off) are merged there as well. The camera application is built with `USE_OPENIMP=1` to enable
features that exist only in OpenIMP. thingino pins a release tag, not a commit SHA.

## Branches and releases

- `main`: the original author's line (opensensor). It is left untouched and is a strict ancestor of `aperto`.
- `aperto`: the open stack release line: OpenIMP + open-tx-isp, as used by the thingino `aperto` branch. Fast-forward only; every commit was flashed and checked on cameras. Releases are tagged `vYYYY.MM.DD` on this branch, and thingino pins a tag instead of a SHA.
- Development and the device-test campaign happen in the [Lu-Fi forks](https://github.com/Lu-Fi/openimp) (branch `next` = integration, `claude/<topic>` = topic branches); tested work reaches `aperto` from `next` after a clean soak.
- Companion repository: [opensensor/open-tx-isp](https://github.com/opensensor/open-tx-isp) (branch `aperto`). Both repositories are released together; use matching tags.

## Architecture

The public encoder graph is shared by T23, T30, T31, T40 and T41; the hardware backend is
selected only where the SoC ABI differs.

- `src/t40/openimp_p2_encoder.c`: public encoder lifecycle; `src/t40/codec-t40.c`: shared AVPU backend.
- `include/openimp/openimp_avc.h`: that backend without the IMP graph, for contiguous NV12 producers such as V4L2 DMA-BUF.
- `include/openimp/openimp_tuning.h` and `openimp-tuningd`: image policy and gain feedback, see [`docs/TUNING_DAEMON.md`](docs/TUNING_DAEMON.md).
- `src/al_avpu.c`, `src/device_pool.c`, `src/fifo.c`, `src/hw_encoder.c`: common hardware path.
- `src/t30/`: Helix descriptor and `/dev/soc_vpu` adapter (T20/T21/T23/T30 Helix encoder, native T23 encoder).
- `src/t31/`, `src/framesource/framesource_tseries.c`, `src/isp/isp_tseries.c`, `src/kernel_interface.c`, `src/dma_alloc.c`: T31 stock-driver ABI seam.
- `src/t40/openimp_p1.c`, `src/t40/openimp_p2_dma.c`: T40/T41 seam.

Platform conditionals are limited to real ABI differences (structure sizes, ioctl layouts,
device behaviour, cache maintenance). Status notes per SoC: [`docs/T30_STATUS.md`](docs/T30_STATUS.md),
[`docs/T40_STATUS.md`](docs/T40_STATUS.md), [`docs/T41_STATUS.md`](docs/T41_STATUS.md),
profiling: [`docs/PROFILING.md`](docs/PROFILING.md),
unexplained reboots: [`docs/RESET_DIAGNOSTICS.md`](docs/RESET_DIAGNOSTICS.md).

Audio processing belongs to [`libaudioProcess-neo`](https://github.com/gtxaspec/libaudioProcess-neo),
logging and system libraries to [`ingenic-system-libs-neo`](https://github.com/gtxaspec/ingenic-system-libs-neo).
OpenIMP provides the native IMP audio I/O layer on T31 and T40/T41; HPF, noise suppression and AGC are
loaded at runtime from `libaudioProcess-neo`. Acoustic echo cancellation uses the bundled WebRTC AECM.
On the vendor 3.10 kernel the audio I/O talks to `/dev/dsp`; on mainline kernels, which only have ALSA, T31 falls back
to raw ALSA PCM ioctls on `/dev/snd/pcmC0D0c` / `pcmC0D0p` (`src/t31/openimp_alsa_pcm.h`, no alsa-lib). Mono is
converted to the stereo-only I2S, volume is software, AEC is not available on that backend.

## Documentation

- [Wiki](https://github.com/Lu-Fi/openimp/wiki): build and install, module parameters, `OPENIMP_*` variables, memory sizing, troubleshooting, release scheme (one wiki for OpenIMP and open-tx-isp).
- [`docs/FEATURE_MATRIX.md`](docs/FEATURE_MATRIX.md) (also as [`feature-matrix.html`](docs/feature-matrix.html), [rendered](https://lu-fi.github.io/openimp/feature-matrix.html)): what works on which SoC.
- [`docs/OPEN_STACK_CHANGELOG.md`](docs/OPEN_STACK_CHANGELOG.md) and [`CHANGELOG.md`](CHANGELOG.md): history of the open stack.
- [`docs/OPENIMP_BEYOND_VENDOR.md`](docs/OPENIMP_BEYOND_VENDOR.md) and [`docs/OPENIMP_SOC_DIFFS.md`](docs/OPENIMP_SOC_DIFFS.md): differences to the vendor stack, for application authors.
- [`docs/PERFORMANCE.md`](docs/PERFORMANCE.md): performance and resources, open stack versus vendor stack, per SoC, with sources and caveats.
- [`docs/test-reports/`](docs/test-reports): raw device test reports.
- [`docs/re/`](docs/re): reverse-engineering dumps (vendor `libimp.so` HLIL, register traces) used by the RE notes.
- [`docs/archive/`](docs/archive): historical status and design notes from the early OpenIMP work (kept for reference, may be outdated).

## How status and issues are tracked

- **Status data**: the implementation status per feature and SoC lives in structured files, [`docs/status/features.yaml`](docs/status/features.yaml) (symbol, detail text, issue numbers per cell) and [`docs/status/history.md`](docs/status/history.md) (update log), plus [`docs/api_evidence.json`](docs/api_evidence.json) for the per-function API coverage. [`docs/FEATURE_MATRIX.md`](docs/FEATURE_MATRIX.md) and [`docs/feature-matrix.html`](docs/feature-matrix.html) are **generated** from them (`python3 tools/gen_feature_matrix_html.py`; needs PyYAML) and published with GitHub Pages; do not edit them by hand. `make check` validates the data (unknown symbols, missing SoCs, dangling issue numbers).
- **Gaps, bugs and progress** are public [GitHub Issues](https://github.com/Lu-Fi/openimp/issues) of this repository, labelled `soc:T..`, `area:..`, `type:gap|bug|wip`, `prio:release-gate|streamer|long-term` and `repo:openimp|open-tx-isp` (the kernel driver is [open-tx-isp](https://github.com/Lu-Fi/open-tx-isp)). An open issue with the label `type:wip` shows as the construction sign on the linked matrix cell; cells link to their issues. The cached issue state is `docs/status/issues.json` (`python3 tools/status_data.py --refresh-issues`, also done by the Pages workflow). The RC3 release gate is red while an open issue is labelled `severity:critical` or `severity:high` or sits in the milestone RC3 (current state: section "Release gates" of [docs/FEATURE_MATRIX.md](docs/FEATURE_MATRIX.md)). The issues are collected on the GitHub Project "OpenIMP / open-tx-isp status" (Todo / In progress / Review / Done).

## Reporting problems

Open an issue at [opensensor/openimp](https://github.com/opensensor/openimp/issues) (library, encoder, application integration) or [opensensor/open-tx-isp](https://github.com/opensensor/open-tx-isp/issues) (kernel driver, ISP, memory). Please include the SoC and sensor, the revisions of open-tx-isp, OpenIMP and the camera application, `dmesg`, the application log (including the `rmem peak` and "effective rate control" lines), the stream set and the `rmem`/`ispmem` values. Do not post addresses, credentials or location names. Details: [Troubleshooting](https://github.com/Lu-Fi/openimp/wiki/Troubleshooting#reporting-a-problem).

## Credits

OpenIMP started as [opensensor/openimp](https://github.com/opensensor/openimp). It builds on the
Thingino and Ingenic reverse-engineering community: [thingino-firmware](https://github.com/themactep/thingino-firmware),
[ingenic-sdk](https://github.com/themactep/ingenic-sdk), `libaudioProcess-neo` and
`ingenic-system-libs-neo` (gtxaspec). Vendored third-party code: WebRTC AECM (BSD-3-Clause),
x264 bitstream helpers (GPL-2.0-or-later).

## Licensing

Licensing is per file, and there is no project-wide license yet. See [`NOTICE`](NOTICE) for the
files that carry a license (LGPL-2.1-or-later, GPL-2.0-or-later x264-derived `src/t30/h264enc/`,
and others) and the "Third-party code" section. The vendored WebRTC AECM in `src/audio/webrtc/`
is BSD-3-Clause with its own `LICENSE`, `PATENTS` and `LICENSE_THIRD_PARTY`. Files without a
header carry no explicit grant.

---

<sub>Not affiliated with or endorsed by Ingenic Semiconductor. "Ingenic" is used only to name the SoCs this project supports.</sub>
