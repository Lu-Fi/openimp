# Building OpenIMP

This document describes how to build OpenIMP for different targets.

## Table of Contents

- [Prerequisites](#prerequisites)
- [Building for Host (Development)](#building-for-host-development)
- [Cross-Compiling for Ingenic Devices](#cross-compiling-for-ingenic-devices)
- [Build Outputs](#build-outputs)
- [Installation](#installation)
- [Troubleshooting](#troubleshooting)

## Prerequisites

### For Host Build

- GCC compiler
- Make
- pthread library
- Standard C library

### For Cross-Compilation

- MIPS cross-compiler toolchain (mipsel-linux-gcc)
- Make
- Access to the Buildroot toolchain

## Building for Host (Development)

To build for your local machine (useful for development and testing):

```bash
make clean
make
```

This will create:
- `lib/libimp.so` - Shared library
- `lib/libimp.a` - Static library
- `lib/libsysutils.so` - SysUtils shared library
- `lib/libsysutils.a` - SysUtils static library

## Cross-Compiling for Ingenic Devices

### Using the Build Script (Recommended)

The easiest way to cross-compile for Ingenic T31 devices:

```bash
./build-for-device.sh <SOC>   # e.g. T31 (default when omitted), T20, T23, T41
```

This script will:
1. Set up the cross-compilation environment
2. Clean previous builds
3. Build all libraries with the MIPS toolchain
4. Strip debug symbols for smaller binaries
5. Display build information

### Manual Cross-Compilation

If you need more control or want to build for a different platform:

```bash
# Set up environment
export CROSS_COMPILE=mipsel-linux-
export PATH=/path/to/toolchain/bin:$PATH

# Clean and build
make clean
make CROSS_COMPILE=mipsel-linux- PLATFORM=T31

# Optional: Strip debug symbols
make CROSS_COMPILE=mipsel-linux- strip
```

### Supported Platforms

You can specify the target platform with the `PLATFORM` variable:

- `T20` - Ingenic T20
- `T21` - Ingenic T21
- `T23` - Ingenic T23
- `T30` - Ingenic T30 (builds against a real T30 kernel; not device-verified here)
- `T31` - Ingenic T31 (default)
- `T32` - Ingenic T32 PRJ007, **in development** (no camera, not a release gate): `build-t32.sh` builds the T32 library for the vendor 2.x kernel ABI (open-tx-isp `driver/t32`); it is checked in QEMU against the vendor libimp 2.2.0, see [docs/T32_RC.md](docs/T32_RC.md) and the T32 column of [docs/FEATURE_MATRIX.md](docs/FEATURE_MATRIX.md). Toolchain: `TOOLCHAIN_PREFIX=<T32 build>/host/bin/mipsel-linux` or a `thingino-out/*t32*` build next to the repository.
- `T33` - Ingenic T33 PRJ008, **in development** (not a release gate): `./build-t33.sh` (the T32 sources plus the measured T33 deltas, vendor libimp 2.0.2.1 ABI); QEMU only. Also `make t33` or `./build-for-device.sh T33`.
- `T40` - Ingenic T40
- `T41` - Ingenic T41

`build-for-device.sh` rejects any other platform (C100 is not covered).

Example:
```bash
make CROSS_COMPILE=mipsel-linux- PLATFORM=T40
```

### Release check

`make check` is the fast host test gate and builds no SoC. Before tagging a release run

```bash
make release-check            # tools/release-check.sh
```

It runs `make check`, builds every SoC (T20, T21, T23, T30, T31, T40, T41; T10 uses the T20 build) with
`build-for-device.sh`, then runs `make export-check` in strict mode (`EXPORT_CHECK_STRICT=1`: a SoC without a built
library fails instead of being skipped). The cross toolchain variables of the `build-<soc>.sh` scripts must be set
(`THINGINO_DIR`, for example `T20_TARGET_DIR`, `T31_TARGET_DIR`, `T40_HEADERS`; see the head of each script). `SOCS="T31 T41"`
limits the SoCs, `SKIP_CHECK=1` skips the host tests. `make export-check` compares the exported `IMP_*` names of each
`build/<soc>/libimp.so` with the vendor export lists and the names used by streamer sources
(`tools/export-check/README.md`); the release is blocked if it reports a streamer-used, vendor-exported name as
missing.

## Build Outputs

After a successful build, you'll find the following in the `lib/` directory:

### Shared Libraries

- **libimp.so** (136KB stripped) - Main IMP library
  - System module
  - Encoder module
  - FrameSource module
  - Audio module
  - OSD module
  - IVS module
  - Hardware encoder integration
  - VBM (Video Buffer Manager)
  - DMA allocator

- **libsysutils.so** (66KB stripped) - System utilities library
  - Basic system utilities

### Static Libraries

- **libimp.a** (139KB) - Static version of libimp
- **libsysutils.a** (1.7KB) - Static version of libsysutils

## Installation

### Local Installation

To install to a custom location:

```bash
make install PREFIX=/path/to/install
```

Default installation paths:
- Headers: `$(PREFIX)/include/imp/` and `$(PREFIX)/include/sysutils/`
- Libraries: `$(PREFIX)/lib/`

A program built against `include/imp` selects the SoC with the same define as the library build, because the types and
prototypes differ per SoC (as the vendor headers do): `-DPLATFORM_T20` (also T10), `T21`, `T23`, `T30`, `T31`, `T40`, `T41`,
`T32`, and `-DPLATFORM_T32 -DPLATFORM_T33` for the T33. On T41 `IMPOSDRgnAttr` has the size the library was built for
(`OPENIMP_T41_OSD_RGN_ATTR`, 256 by default or 432): pass the same define; `make install` with the option set writes it into
the installed `imp_osd.h`. `make -C tests/abi check` compares the headers with the vendor headers of every SoC;
`tests/abi/known/<SOC>.txt` lists what is still missing.

### Device Installation

To deploy to an Ingenic device:

```bash
# Copy libraries to device
scp lib/libimp.so root@device:/usr/lib/
scp lib/libsysutils.so root@device:/usr/lib/

# Copy headers (if needed for development)
scp -r include/imp root@device:/usr/include/
scp -r include/sysutils root@device:/usr/include/
```

## Verifying the Build

### Check Binary Type

```bash
file lib/libimp.so
```

Expected output for MIPS:
```
lib/libimp.so: ELF 32-bit LSB shared object, MIPS, MIPS32 rel2 version 1 (SYSV), dynamically linked, stripped
```

### Check Library Size

```bash
ls -lh lib/
```

Expected sizes (stripped):
- libimp.so: ~136KB
- libsysutils.so: ~66KB

### Check Dependencies

```bash
mipsel-linux-readelf -d lib/libimp.so | grep NEEDED
```

Expected dependencies:
- libpthread.so.0
- librt.so.1
- libc.so.0

## Troubleshooting

### Toolchain Not Found

If you get "command not found" errors:

```bash
# Verify toolchain path
export PATH=/home/user/output/wyze_cam3_t31x_gc2053_rtl8189ftv/per-package/toolchain-external-custom/host/bin/:$PATH

# Verify compiler exists
which mipsel-linux-gcc
```

### Build Warnings

The build may show some warnings about:
- Unused parameters (normal for stub functions)
- Array bounds (expected due to structure size differences)
- Unused functions (normal for helper functions)

These warnings are expected and don't affect functionality.

### Clean Build

If you encounter issues, try a clean build:

```bash
make clean
./build-for-device.sh
```

## Build Configuration

### Compiler Flags

Default flags (can be overridden):
- `-Wall -Wextra` - Enable warnings
- `-O2` - Optimization level 2
- `-fPIC` - Position independent code (for shared libraries)
- `-DPLATFORM_T31` - Platform-specific defines

### Custom Flags

To add custom compiler flags:

```bash
make CFLAGS="-Wall -O3 -DCUSTOM_DEFINE"
```

## Development Workflow

For active development:

1. **Edit source files** in `src/`
2. **Rebuild**: `make`
3. **Test locally** (if possible)
4. **Cross-compile**: `./build-for-device.sh`
5. **Deploy to device**
6. **Test on device**

## Performance Optimization

For production builds, consider:

1. **Strip symbols**: `make strip` (already done by build script)
2. **Optimize for size**: `make CFLAGS="-Os -fPIC -Iinclude -DPLATFORM_T31"`
3. **Link-time optimization**: Add `-flto` to CFLAGS

## Additional Resources

- [README.md](README.md) - Project overview
- [IMPLEMENTATION_SUMMARY.md](docs/archive/IMPLEMENTATION_SUMMARY.md) - Implementation details
- [include/imp/](include/imp/) - API headers

