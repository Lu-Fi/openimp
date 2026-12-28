# Known kernel 3.10.14 limits (not fixed on purpose)

## CGU `cgu_set_parent` drops a parent-only change (#2066, #2142)

Kernels 3.10.14 of T10, T20, T21, T23 and T30 (`arch/mips/xburst/soc-*/common/clk/clk_cgu.c`):

- `cgu_set_parent` writes the CGU register only when the divider differs (`(mask & reg_val) != i`),
  `cgu_enable` compares only the divider too. A change of the parent with an unchanged divider is not written,
  but `clk->parent` is updated. T31 has the fix (patch 0091).
- T10 only (#2142): the non-SELECTOR_2 branch does `cgu |= ~(i << 30)` (the other SoCs `cgu |= i << 30`) and
  `clk->parent = parent` is missing.
- T30 `cal_pll_setting` compares 32-bit wrapped products (no solution for EPLL 891 MHz with the 24 MHz crystal).

Status: **not fixed, by decision 2026-12-28.**

- Measured on four cameras (T10, T20, T21, T23; every CGU register read on a booted, streaming camera): each PLL
  is on and locked, every rate equals parent / ((div+1) * coe), every stop bit matches the kernel enable state
  (I2S clocks excluded, their divider is fractional). No deviation between the kernel's clock tree and the hardware.
- A patch is risky: boot-time order (set_parent, set_rate, enable while the clock is still stopped), and the
  busy-wait after a parent write waits forever with interrupts off when the new parent PLL is off. On T10 the VPLL
  and EPLL are off (registers 0), so moving a clock there would probably hang the camera at boot (inference from
  the code, not tried). The T10 inverted selector would change every working T10 clock.
- Nothing is visible to the user, so the risk is not worth it. Reopen if a camera is found where a clock
  register and `clk->parent` disagree.
