/*
 * rstdiag.ko - runtime reset-cause recorder for Ingenic 3.10.14 kernels
 * without pstore/ramoops (diagnostic only, #1228 / #1083 / #1142).
 *
 * - On load: CPM CPSPR (scratch pad, survives the WDT reset) = ARMED.
 *   jz_wdt_restart() (every kernel restart: reboot, sysrq-b, panic=N) writes
 *   REBOOT_SIGNATURE 0x3535 there, so after a reset:
 *     ARMED      -> no kernel restart path ran: hardware WDT bite (CPU stuck,
 *                   e.g. a busy-wait with IRQs off, or a bus hang)
 *     0x3535     -> kernel restart (reboot or panic; see the DRAM record)
 * - kmsg dumper (panic/oops/emerg): copies the log tail + reason into a fixed
 *   DRAM window (uncached KSEG1, default 0x047f0000) with a magic header.
 *   Read it back after the reset with devmem/dd before loading rstdiag again.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kmsg_dump.h>
#include <linux/notifier.h>
#include <linux/kdebug.h>
#include <linux/sched.h>
#include <linux/io.h>
#include <linux/string.h>
#include <linux/ptrace.h>

#define CPM_BASE	0xb0000000u	/* KSEG1 of CPM 0x10000000 */
#define CPSPR		0x34
#define CPSPPR		0x38
#define ARMED		0xa5000001u
#define MAGIC		0x52535444u	/* "RSTD" */

static unsigned long phys = 0x047f0000;	/* top of lowmem (mem=72M): survives the WDT reset, rmem tail does not (cleared at boot) */
module_param(phys, ulong, 0444);
static unsigned int size = 0x4000;
module_param(size, uint, 0444);
/* 0 on T20/T21: their jz_wdt_restart does not write REBOOT_SIGNATURE (#if 0),
 * there the reset sled (CONFIG_JZ_DIAG_EPC_SLED) separates panic from WDT */
static int cpspr = 1;
module_param(cpspr, int, 0444);

struct rec {
	u32 magic, seq, reason, len;
	u32 die_epc, die_ra, die_badv, die_cause;
	char comm[16];
	u32 jiffies_lo, pad[3];
};

static u32 seq;
static struct pt_regs die_regs;
static int die_seen;

static void cpspr_write(u32 v)
{
	__raw_writel(0x5a5a, (void __iomem *)(CPM_BASE + CPSPPR));
	__raw_writel(v, (void __iomem *)(CPM_BASE + CPSPR));
	__raw_writel(0, (void __iomem *)(CPM_BASE + CPSPPR));
}

static int rd_die(struct notifier_block *nb, unsigned long val, void *data)
{
	struct die_args *a = data;

	if (val == DIE_OOPS && a && a->regs && !die_seen) {
		die_regs = *a->regs;
		die_seen = 1;
	}
	return NOTIFY_DONE;
}
static struct notifier_block die_nb = { .notifier_call = rd_die };

static void rd_dump(struct kmsg_dumper *d, enum kmsg_dump_reason reason)
{
	u8 *base = (u8 *)(0xa0000000u | phys);
	struct rec *r = (struct rec *)base;
	size_t n = 0;

	memset(r, 0, sizeof(*r));
	r->seq = ++seq;
	r->reason = reason;
	if (die_seen) {
		r->die_epc = die_regs.cp0_epc;
		r->die_ra = die_regs.regs[31];
		r->die_badv = die_regs.cp0_badvaddr;
		r->die_cause = die_regs.cp0_cause;
	}
	strncpy(r->comm, current->comm, sizeof(r->comm) - 1);
	r->jiffies_lo = (u32)jiffies;
	kmsg_dump_get_buffer(d, false, (char *)(r + 1), size - sizeof(*r) - 1, &n);
	((char *)(r + 1))[n] = 0;
	r->len = n;
	wmb();
	r->magic = MAGIC;
	wmb();
}
static struct kmsg_dumper dumper = { .dump = rd_dump, .max_reason = KMSG_DUMP_EMERG };

static int __init rd_init(void)
{
	int ret;

	/* phys >= 0x1000 keeps page 0 (exception vectors) safe; the T20/T21 window lies in the never-written
	 * hole below the kernel image (0x5000-0x10000, power-on DRAM pattern there over many reboots, #1083) */
	if (phys < 0x1000 || phys + size > 0x20000000 || size < 512)
		return -EINVAL;
	ret = kmsg_dump_register(&dumper);
	if (ret)
		return ret;
	register_die_notifier(&die_nb);
	/* the previous record was read by the host before this insmod */
	((struct rec *)(0xa0000000u | phys))->magic = 0;
	if (cpspr)
		cpspr_write(ARMED);
	pr_info("rstdiag: armed, CPSPR=%08x, record at phys %08lx size %x\n",
		__raw_readl((void __iomem *)(CPM_BASE + CPSPR)), phys, size);
	return 0;
}

static void __exit rd_exit(void)
{
	unregister_die_notifier(&die_nb);
	kmsg_dump_unregister(&dumper);
	if (cpspr)
		cpspr_write(0x3535);	/* back to what the kernel restart path writes */
}

module_init(rd_init);
module_exit(rd_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("reset-cause recorder (diag, #1228)");
