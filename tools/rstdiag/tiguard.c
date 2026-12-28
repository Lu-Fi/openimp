/*
 * tiguard.ko - runtime scan for overwritten kernel stacks (diagnostic only, #1083). Load it together with rstdiag.ko.
 *
 * - Every timer tick: thread_info of every task (task pointer, cpu, preempt_count, addr_limit) and the stack end magic.
 *   A bad word: dump of the words in front of and in the block, then panic() so that rstdiag keeps the record.
 * - pots=N: N order-1 blocks (the size of a kernel stack) filled with a pattern. One per period is checked, given back
 *   and taken again, so the blocks wander through the recycled pages. A stale writer that hits one is logged with address
 *   and value, without harm to the kernel. Read uncached, so writes of hardware engines are seen too.
 * - test=1: overwrites preempt_count of its own sleeping thread (proof that the scan and the record work).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/sched.h>
#include <linux/timer.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/gfp.h>
#include <linux/magic.h>
#include <asm/addrspace.h>
#include <asm/io.h>

static int pots = 24;
module_param(pots, int, 0444);
static int period = 100;	/* ms per pot */
module_param(period, int, 0644);
static int fatal = 1;		/* 0: log only */
module_param(fatal, int, 0644);
static int test;
module_param(test, int, 0444);
static unsigned int scans, tasks, hits, pot_checks, pot_hits, pot_moves;
module_param(scans, uint, 0444);
module_param(tasks, uint, 0444);
module_param(hits, uint, 0444);
module_param(pot_checks, uint, 0444);
module_param(pot_hits, uint, 0444);
module_param(pot_moves, uint, 0444);

#define POT_WORDS	(THREAD_SIZE / 4)
#define POT_PAT(i)	(0x70710000u | (i))

static struct timer_list timer;
static struct task_struct *pot_task, *test_task;
static u32 **pot;

static void dump(const char *what, const u32 *from, int words)
{
	int i;

	for (i = 0; i < words; i += 8)
		pr_emerg("tiguard: %s %p: %08x %08x %08x %08x %08x %08x %08x %08x\n", what, from + i, from[i], from[i + 1],
			 from[i + 2], from[i + 3], from[i + 4], from[i + 5], from[i + 6], from[i + 7]);
}

/* saved count of a task that is not running: 0..7 plus PREEMPT_ACTIVE; the running one may hold bh/irq counts too */
static const char *bad(struct task_struct *p, struct thread_info *ti)
{
	u32 pc = ti->preempt_count, lim = (u32)ti->addr_limit.seg;

	if (ti->task != p)
		return "task pointer";
	if (ti->cpu)
		return "cpu";
	if (p == current ? (pc & 0xe8000000u) != 0 : (pc & ~(PREEMPT_ACTIVE | 7u)) != 0)
		return "preempt_count";
	if (lim != (u32)KERNEL_DS.seg && lim != (u32)USER_DS.seg)
		return "addr_limit";
	if (p != &init_task && *end_of_stack(p) != STACK_END_MAGIC)
		return "stack end magic";
	return NULL;
}

static void scan(unsigned long data)
{
	struct task_struct *g, *p;
	const char *why = NULL;
	unsigned int n = 0;

	rcu_read_lock();
	do_each_thread(g, p) {
		struct thread_info *ti = task_thread_info(p);

		n++;
		/* an exiting task may lose its stack only after the RCU period: the block is valid here */
		why = bad(p, ti);
		if (why && hits++ < 8) {
			pr_emerg("tiguard: BAD %s: pid %d %s state %lx flags %x ti %p phys %08lx, current %s, jiffies %lu\n", why,
				 p->pid, p->comm, p->state, p->flags, ti, virt_to_phys(ti), current->comm, jiffies);
			dump("before", (u32 *)ti - 64, 64);
			dump("ti", (u32 *)ti, 64);
			if (fatal)
				panic("tiguard: thread_info overwritten (%s)", why);
		}
	} while_each_thread(g, p);
	rcu_read_unlock();
	tasks = n;
	scans++;
	mod_timer(&timer, jiffies + 1);
}

static u32 *pot_new(void)
{
	u32 *v = (u32 *)__get_free_pages(GFP_KERNEL | __GFP_NOWARN | __GFP_NORETRY, THREAD_SIZE_ORDER), *u;
	int i;

	if (!v)
		return NULL;
	dma_cache_wback_inv((unsigned long)v, THREAD_SIZE);
	u = (u32 *)CKSEG1ADDR(v);
	for (i = 0; i < POT_WORDS; i++)
		u[i] = POT_PAT(i);
	return v;
}

static void pot_check(u32 *v)
{
	volatile u32 *u = (u32 *)CKSEG1ADDR(v);
	int i, n = 0, first = 0, last = 0;

	/* a stray store of the CPU may still sit in the cache */
	dma_cache_wback_inv((unsigned long)v, THREAD_SIZE);
	for (i = 0; i < POT_WORDS; i++)
		if (u[i] != POT_PAT(i)) {
			if (!n++)
				first = i;
			last = i;
		}
	pot_checks++;
	if (!n)
		return;
	if (pot_hits++ < 16) {
		pr_emerg("tiguard: POT hit block %p phys %08lx: %d words, first +0x%x, last +0x%x, jiffies %lu\n", v,
			 virt_to_phys(v), n, first * 4, last * 4, jiffies);
		first = min(first & ~7, (int)POT_WORDS - 32);
		dump("pot", (const u32 *)(u + first), 32);
	}
}

static int pot_thread(void *unused)
{
	int k = 0;

	while (!kthread_should_stop()) {
		if (pot[k]) {
			pot_check(pot[k]);
			free_pages((unsigned long)pot[k], THREAD_SIZE_ORDER);
			pot_moves++;
		}
		pot[k] = NULL;
		/* free time for others, then take a recycled block */
		msleep(period);
		pot[k] = pot_new();
		k = (k + 1) % pots;
	}
	for (k = 0; k < pots; k++)
		if (pot[k])
			free_pages((unsigned long)pot[k], THREAD_SIZE_ORDER);
	return 0;
}

static int test_thread(void *unused)
{
	while (!kthread_should_stop()) {
		msleep(3000);
		if (test == 1)
			task_thread_info(pot_task)->preempt_count = -2;
		if (test == 2 && pot[1])
			pot[1][5] = 0xfffffffe;
	}
	return 0;
}

static int __init tg_init(void)
{
	pots = clamp(pots, 2, 256);
	pot = kzalloc(pots * sizeof(*pot), GFP_KERNEL);
	if (!pot)
		return -ENOMEM;
	pot_task = kthread_run(pot_thread, NULL, "tiguard");
	if (IS_ERR(pot_task)) {
		kfree(pot);
		return PTR_ERR(pot_task);
	}
	if (test) {
		test_task = kthread_run(test_thread, NULL, "tiguard_test");
		if (IS_ERR(test_task))
			test_task = NULL;
	}
	setup_timer(&timer, scan, 0);
	mod_timer(&timer, jiffies + 1);
	pr_info("tiguard: scanning every tick, %d pots, fatal %d, test %d\n", pots, fatal, test);
	return 0;
}

static void __exit tg_exit(void)
{
	del_timer_sync(&timer);
	if (test_task)
		kthread_stop(test_task);
	kthread_stop(pot_task);
	kfree(pot);
}

module_init(tg_init);
module_exit(tg_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("kernel stack / thread_info overwrite scan (diag, #1083)");
