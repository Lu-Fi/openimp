/* rsthang.ko - TEST ONLY (#1228): simulate a driver busy-wait with IRQs off
 * (udelay loop) so the hardware watchdog bites without any kernel restart
 * path; proves the rstdiag CPSPR discrimination (ARMED survives) and that
 * such a bite also reports ErrorEPC = __delay. insmod never returns. */
#include <linux/module.h>
#include <linux/delay.h>
#include <linux/irqflags.h>

static int __init rh_init(void)
{
	pr_emerg("rsthang: IRQs off, udelay loop until the hardware WDT bites\n");
	local_irq_disable();
	for (;;)
		udelay(1000);
	return 0;
}
module_init(rh_init);
MODULE_LICENSE("GPL");
