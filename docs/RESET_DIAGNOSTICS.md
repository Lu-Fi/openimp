# Reset diagnostics: how to capture the cause of an unplanned reboot

Status 2026-10-31, update 2026-11-07: the unexplained resets #94 (T31L) and #108 (T23) were closed after a 3 h debug-kernel stress without a reset (rule of 2026-11-07; their causes stay unexplained and a recurrence re-opens them; later resets during power outages were power-on resets). The T23 reset of 2026-11-05 (#229, closed) was our own rotation test running the MXU2 selftest on a T23N (no MXU2); OpenIMP never probes MXU2 on T23 since 2026-11-06. Written so nobody has to repeat this research. Evidence: camera runs on T31L/T31X (Cinnado, Wuuk) and T23N (Galayou), the U-Boot/kernel sources of the firmware build, the Ingenic docs archive.

## The problem
An unplanned reset (watchdog) leaves no panic text: the kernel messages never reach the remote syslog (the forwarder is a user-space process; after a panic the machine restarts within seconds). The boot log only shows `CPU0 RESET ERROR PC:`, which is the CP0 ErrorEPC. `801A5Exx` / `801A8Exx` = `__delay` in the restart path = a planned reboot or a panic (panic=2), NOT a hang.

## What survives a watchdog reset (measured on cameras)
| Store | T31L / T31X | T23N | Notes |
|---|---|---|---|
| RTC alarm register RTCSAR (0x10003008) | **survives** | no RTC block (reads 0) | needs the RTC write-enable sequence (WENR 0x1000303c = 0xa55a); the old "skip if alarm enable set" gate must not be used |
| CPM scratch CPSPR (0x10000034, unlock 0x5a5a/0xa5a5 at 0x10000038) | reset to default 0x0101 (both halves) | same | not usable |
| TCSM 0x132c0000 | - | constant 0x1, not RAM | not usable |
| DRAM (ramoops/pstore) | unproven (see below) | unproven | |
| **ErrorEPC (CP0)** | survives | **survives** | the reset PC itself: basis of the "sled" |
| SD card (FAT) | survives (user space only, not in panic) | same | ring log of the last seconds |

### T41 (kernel 4.4.94, measured on the Cinnado D1 T41NQ, 2026-11-29, #952)
- RTCSAR survives the watchdog reset (like T31). But WEN (WENR 0x1000303c) clears after every RTC write, a write without it leaves WRDY low for > 2 s, the first unlock after a reset takes tens of seconds, and writing WENR again restarts the unlock. So the record is written with a write enable that a delayed work armed long before (firmware soc/t41/0003): 3/3 sysrq crashes gave `reason=oops epc=` sysrq_handle_crash+0x10.
- Watchdog bite without a panic: an "alive" word every 10 s carries the seconds since the last watchdog ping; 3/3 bites (watchdog daemon stopped) gave `NORECORD ... wdt_ping_age_s=55-57 wdt_timeout_s=60 wdt_starved=1`.
- A clean reboot still leaves no reboot record (the write inside kernel_restart does not land; cause open); it shows as NORECORD with a fresh watchdog ping.
- CPU0 ErrorEPC is overwritten by the boot ROM/SPL; one of the two CPUs keeps its pc at the reset (shown as errorepc/errorepc1).
- RTC RAM (0x10004000, 4 KB) takes plain stores once WKUPPINCR (0x10003048) is set to the vendor rtc_ram_write_enable() value 0x00330064, but a warm reboot in that state hung the board until a power cycle (once): not used (kernel parameter diag_rtcram=1 only).

## The "sled" (T23, works): record in the reset PC
In the panic/oops/restart notifier the CPU spins at an uncached address that encodes the record; the watchdog reset leaves that address in ErrorEPC, the boot script decodes it. About 23 bits: the exact kernel or module oops/lockup address, or reason + uptime class + two characters of the task name (hung task: the blocked task). Camera proof (T23N .28, image diag6b): reboot -f -> reason=reboot, selftest -> kernel_oops loc 0x80123468, oops -> inside diag_write, panic -> reason=panic. Decode table and test steps: audit notes `t23-sled-only.md` (kernel patch 0107 in the firmware tree). A non-sled PC (`__delay`, or a user-space address) is a stock restart or a watchdog bite = silent hang.
On T31 the RTCSAR channel gives the same record (`/proc/diag_lastpanic`, `resetcause` in the syslog).

Since 2026-12-02 (firmware, local diagnostics options): the T21 (#1083) and T20 (#1142) kernels carry the same hooks, and boards whose Linux RAM ends below the sled area (T23DL with a 25 MB kernel) use a compact layout: the "other" sleds drop the uptime bucket so reboot/restart/lockup land inside RAM, and the steps are 16 bytes with 6-bit upper-case comm characters, because ErrorEPC reads back the sled address + 8 (#1145). Only a real reset proves the chain on T20/T21; the soak is still waiting for one.

### Sled layouts per SoC (class "other")
All layouts share the oops/lockup classes (phys `0x0000000-0x17fffff`, exact code address in 4-byte steps) and put class "other" at phys `0x1800000-0x1bffffc` (below the low ramoops window at `0x1c00000`). `Q = (phys - 0x1800000) >> step`:

| layout | SoCs | step | fields of Q |
|---|---|---|---|
| T23/T31 | T23, T31 (Linux RAM >= 28 MB) | 4 bytes (`>> 2`) | `[19:16]` reason, `[15:14]` uptime `<10m / 10m-1h / 1h-24h / >=24h`, `[13:7] [6:0]` two 7-bit comm chars |
| compact (#1145) | T23 / T31 with Linux RAM < 28 MB (QC3 T23DL mem=25M) | 16 bytes (`>> 4`) | `[15:12]` reason, `[11:6] [5:0]` two 6-bit upper-case comm chars (+0x20), no uptime |
| T21/T20 (#1083, #1142) | T21, T20 | 16 bytes (`>> 4`) | `Q[17]=0`: `[16:14]` reason (selftest 8 stored as 0), `[13:7] [6:0]` two 7-bit comm chars, no uptime. `Q[17]=1` (firmware patch 0117, 2026-12-05): reason panic, `[16:0]` = (panic() call site - `_text`) >> 5 |

Reason codes: 1 oops, 2 panic, 3 hung_task, 4 lockup, 5 reboot, 6 restart, 7 oops_in_irq, 8 selftest. The comm is the current task (hung_task: the blocked task).
- 16-byte steps on the T21: after the WDT reset ErrorEPC reads the sled address A or A+4 / A+8 / A+12 (measured on the PC420 .27, 2026-12-01), so 4-byte steps would garble the second comm char. Example: the .24 reset of 2026-12-05 read `CPU0 RESET ERROR PC:A18BA68C`: phys 0x18BA68C, Q = 0xBA68, reason 2 = panic, comm "th", low nibble 0xC = A+12.
- Panic caller (T21/T20, patch 0117, #1083): `panic()` passes `__builtin_return_address(0)` to the diag code; the call site is ra - 8 (jal + delay slot). A direct `panic()` (not after an oops, hung task or lockup record) with a call site in kernel text stores the 32-byte bucket of that call site instead of the comm (kernel text is 0x36e928 bytes on the T21, 112k buckets < 2^17). Panics from modules (only fat/exfat import `panic`) keep the reason/comm form. `/proc/diag_lastpanic` prints `sled class=other reason=panic caller=0x8xxxxxxx-0x8xxxxxxx text_off=0x...`; our kernels have no KALLSYMS, so map it with the `System.map` of the image that crashed: `python3 tools/sled_decode.py --layout t21 <errorepc> --map System.map` (also decodes all other forms; `--selftest`). An older kernel without 0117 misreads a caller sled as reason/comm garbage: decode with the layout of the kernel that wrote it.
- The T21/T20 RTC is not writable on the PC420 / Wyze boards (WENR unlock accepted, WRDY never returns): `/proc/diag_lastpanic` says `record none (rtc not writable ...)` and the sled is the only record; `S02resetcause` logs that as `NORECORD ... rtc=not-writable` plus the `SLED` line.

## Why the memory layout would have to change (and why we did not do it)
To keep the FULL panic text we would put ramoops in DRAM, which only works if (a) the kernel never uses that window and (b) the boot chain does not wipe it:
- U-Boot 2013.07 zeroes its 32 MB malloc area at the TOP of the 64 MB on every boot (`memset` in `mem_malloc_init`, about physical 0x1f40000-0x3f50000). SPL does a full DDR init but no RAM clear. Everything above about 0x1e00000 is wiped; our early DRAM test patterns (0x29c8000, 0x29d8000) lay inside that area, so "DRAM does not survive a reset" is NOT proven, only "the wiped area is wiped".
- The kernel normally uses 0..0x2a00000 (`osmem=42M`), followed by the DMA area (`rmem`). A window that survives must lie below 0x1e00000, i.e. INSIDE the kernel's own memory. To keep the kernel away it needs a hole in its memory map: two ranges (`osmem=28M@0x0` + `mem=14016K@0x1c50000`, ramoops 256 KB at 0x1c00000). Shrinking the kernel to 28 MB instead would starve the drivers.
- Risk: booting with two `mem=` ranges is untested; a boot loop needs the SD recovery (below). That is why the sled-only image (diag6b, U-Boot env identical to the normal image) is the first step. The ramoops window is only needed if the address from the sled is not enough.
Untested next step (if needed): flash the image with the low ramoops window (diag6, build recipe in the firmware tree), write a pattern in the window with devmem, `reboot -f`, read back; only then trust it.

## Other options we evaluated and rejected
- Polled flash write from the panic notifier: no free flash sector (`backup` is used by sysupgrade), risk of bricking.
- Polled raw SD write at panic: needs the MMC driver in polled mode, not implemented.
- GPIO/PWM/TCU registers: a watchdog reset clears the whole chip.
- mtdoops/netconsole: not in the 3.10 kernel / `jz_sfc` has no panic_write.
- Serial console (USB-UART 115200 8N1 on the board's console pads): zero risk and complete, needs hardware work by hand.

## Lessons that cost time
- `CONFIG_KALLSYMS=y` changes `struct module` size (0x120 -> 0x140): prebuilt rootfs modules then misbehave at the first modprobe and the board boot-loops (panic_on_oops + panic=2). Rebuild all modules or keep KALLSYMS off; check `readelf` `.gnu.linkonce.this_module` of every `.ko`.
- The ISP boot guard (`S10isp-guard`) empties `/etc/modules.d/20-isp` and `30-sensor` after quick resets (boot not up 300 s with the streamer): after reset tests run `/etc/init.d/S10isp-guard clear; load` and check a snapshot.
- A full OTA wipes the overlay (settings, local init scripts): reinstall them.
- Recovery without UART: FAT32 SD with the full image as `autoupdate-full.bin` in the root, power cycle (proven on the T31L; U-Boot writes `autoupdate-full.done`). Not available on the Eufy T40.
- Reading a gated peripheral register can stall the bus: do not read ISP registers after `rmmod`.

## "RESET ERROR PC = __delay" is the restart path, not a cause (#1083, #1142, #1228)
Every Ingenic 3.10 restart ends in `jz_wdt_restart()`: it arms the hardware watchdog (`wdt_start_count(4)` on T20/T21/T31,
`wdt_start_count(500)` on T32/PRJ007) and then waits in `mdelay()` until the reset hits, so the CPU0 ErrorEPC printed at the
next boot is `__delay` or `__delay+4` for EVERY kernel restart: `reboot`, sysrq-b, and `panic()` with `panic=N`
(build trees: `arch/mips/xburst/soc-t20/common/reset.c` T21, `soc-4780/common/reset.c` T20, `soc-PRJ007/common/reset.c` T32).
Measured on T32: planned reboot `801970E4`, a forced panic `801970E0`, the #1228 reset `801970E4` (`__delay` = 0x801970e0).
A hardware watchdog bite while a driver spins in `udelay()` with interrupts off also lands in `__delay`, so the PC alone
cannot tell a panic from a WDT starvation: use the sled (T20/T21/T23/T31), `/proc/diag_lastpanic`, or rstdiag below.
Panic sources on these kernels: `panic_on_oops` (T20/T21/T31: on; T32: off), `hung_task_panic` (T20/T21/T31: 120 s; T32: no
hung-task detector), `softlockup_panic` (all: on), an oops in interrupt context ("Fatal exception in interrupt", always),
and direct `panic()` calls (TLB machine check, OOM without a victim, dmmu_v2pfn, dwc2 host, ...).

## rstdiag.ko: full panic text without a new image (T32/PRJ007 proven, #1228)
`tools/rstdiag/` is a small runtime module (insmod, no flash): a kmsg dumper copies the last 16 KB of the kernel log, the
`die()` registers (epc, ra, badvaddr, cause) and the current task into a DRAM window at panic/oops time (uncached KSEG1
stores, no cache flush needed), and on T32 it arms the CPM scratch register CPSPR.
- Build: `tools/rstdiag/build.sh <thingino-out dir of the image> <outdir>` (vermagic must match the running kernel).
- Load: `insmod rstdiag.ko [phys=0x...] [cpspr=0]` after every boot (the record of the previous reset must be read FIRST,
  insmod clears its magic). Default window `phys=0x047f0000` = top 64 KB of `mem=72M` (T32 PRJ007). For other boards use
  the top of the kernel memory (`mem=` minus 0x10000) and prove survival first (below). T20/T21: `cpspr=0`.
- Read after a reset: `devmem 0x10000034` (T32) and `dd if=/dev/mem bs=4096 skip=$((PHYS/4096)) count=4 > rec.bin`, then
  `tools/rstdiag/rstdiag_read.py rec.bin <cpspr-hex>`.
- CPSPR on T32 (0x10000034, unlock 0x5a5a at 0x10000038) survives the watchdog reset and `jz_wdt_restart()` writes
  REBOOT_SIGNATURE 0x3535 there. rstdiag writes 0xa5000001 at load: after a reset `0xa5000001` = no kernel restart path ran
  (hardware watchdog bite: CPU or bus stuck), `0x3535` = kernel restart (reboot or panic; the DRAM record tells which).
  On T20/T21/T31/T23 CPSPR does not help (T31/T23: reset to 0x0101; T20/T21: the restart does not write it).
- Survival on T21 (PC420, 64 MB, `mem=41M`, 2026-12-06, #1083): U-Boot wipes its 32 MB malloc area at the top of RAM and the
  kernel reuses lowmem at boot: a record at 0x01d00000 was overwritten by slab data of the next boot, 0x01000000 holds a boot
  hash table. The 44 KB hole below the kernel image (0x5000-0x10000, kernel code starts at 0x10000) still shows the power-on
  DRAM pattern after many reboots (never written by U-Boot or the kernel): use `phys=0x8000 cpspr=0` (rstdiag accepts
  phys >= 0x1000 since this change). Proof on .27: sysrq-c panic -> record PANIC, comm "sh", die epc 0x801d1e8c
  (sysrq_handle_crash+0x10), full oops text + "Kernel panic - not syncing: Fatal exception" read back after the restart;
  rsthang WDT bite -> `RESET ERROR PC:801A46E4` (`__delay+4`) and no record (magic 0 from the insmod intact). T20 (Wyze,
  `mem=95M`) uses the same kernel layout (code at 0x10000): same window, survival not yet proven on a T20.
- Survival on T32 PRJ007 (2026-12-05): DRAM at 0x02000000, 0x047f0000, 0x06000000 survives a reboot and a panic restart
  (U-Boot there does not wipe it); the rmem tail 0x07ff0000-0x07ffffff and 0x05000000 are reused at boot (not usable).
  Proof: forced panic (`panic_on_oops=1`, sysrq-c) -> record PANIC, comm "sh", epc 0x801c182c (sysrq_handle_crash), full
  oops text and "Kernel panic - not syncing: Fatal exception" read back after the restart.
- `rsthang.ko` (TEST=1 build) is a test module only: it spins in `udelay()` with IRQs off until the watchdog bites.
  Proof on T32 (2026-12-05): the bite came ~45 s after the insmod (busybox `watchdog -T 60`), the next boot showed
  `RESET ERROR PC:801970E4` (`__delay+4`, the same PC as a reboot and as #1228), CPSPR still `0xa5000001` and no DRAM
  record: the CPSPR mark separates a watchdog bite from a kernel restart where the PC cannot.

## tiguard.ko: find an overwritten kernel stack at runtime (T21, #1083)
`tools/rstdiag/tiguard.c`, built by the same `build.sh`, loaded after `rstdiag.ko` (which keeps the record):
- Every tick it checks the thread_info of every task (task pointer, cpu, preempt_count, addr_limit) and the stack end magic.
  A bad word prints the 64 words in front of the block and the block, then panics (`fatal=0`: log only).
- `pots=24`: 8 KB blocks with a pattern that go back to the page allocator and are taken again, one per `period` (100 ms). A
  stale writer that hits one is logged with address and value. The check reads DRAM, so DMA writes count too.
- Counters: `/sys/module/tiguard/parameters/{scans,tasks,hits,pot_checks,pot_hits}`. `test=1` overwrites a preempt_count (planned
  panic), `test=2` writes into a pot.
- T21 PC420 (2026-12-28): `test=1` -> panic within one tick, record read back from `phys=0x8000` after the restart with the
  word `fffffffe` at offset 0x14; `test=2` -> block, offset and value logged.
- The T21 ISP driver has `stats_guard=1` for its statistics DMA buffers (open-tx-isp). Full kernel version of these checks:
  thingino-firmware kernel patch 0120 (`BR2_THINGINO_DIAG_POISON`); all modules must come from that build.

## How to read a reset
1. Syslog host: kernel boot lines `RESET ERROR PC` and the `resetcause` lines (`PANIC`, `RESTART`, `SLED`, `NORECORD`).
2. On the camera: `dmesg | grep "RESET ERROR"`, `/proc/diag_lastpanic`.
3. SD ring log (if installed): `/mnt/mmcblk0p1/flashlog.*`, a line every 5 s (uptime, load, memory, ISP interrupts, last kernel line); it stops at the freeze.
4. Resolve a kernel address with `mipsel-linux-nm -n vmlinux` of the build (`thingino-out/<profile>-<tag>-<ip>/build/linux-3.10.14/`); module addresses: subtract the module load base. A sled ErrorEPC (`0xa0xxxxxx`) of any layout: `python3 tools/sled_decode.py --layout t21|t23|compact <errorepc> [--map System.map]`.
5. A power-on reset (`rsr=0x1`, no WDT bit 1) carries no record: the cameras have no RTC backup supply, so after a power cycle RTCSAR and ErrorEPC hold power-on garbage (Wuuk T31X: rtcsar `0x?bd25e8?`, errorepc `0xcb?8eb1?`, seen on 5 power-on boots). Before the firmware fix of #1168 the decoder turned that into `oops_in_irq epc=0xc1497a10`, `lockup` or `reboot`; now `resetcause` logs `POWERON ... record lost`. A hang that ended with a power cycle therefore leaves no cause at all: only the serial console or the SD ring log can show it.
