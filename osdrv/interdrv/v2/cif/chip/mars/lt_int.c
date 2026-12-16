// SPDX-License-Identifier: GPL-2.0-only
/*
 * LT-INT: HDMI bridge interrupt counter of the NanoKVM (/proc/lt_int).
 *
 * The NanoKVM's HDMI-to-CSI bridge (Lontium LT6911) signals input changes on
 * a GPIO line. The stock soph_mipi_rx module counts its edges and exposes the
 * count in /proc/lt_int, which the NanoKVM user space reads to decide when to
 * query the bridge. This file reimplements that interface from the
 * clean-room specification KD-S1 (nanokvm-kdrv specs/KD-S1-mipi-rx-addon.md);
 * section and requirement numbers below refer to it.
 *
 * Counter encoding (KD-S1 2.3): on every edge the line level is sampled in
 * the handler; a low level adds 10, a high level adds 1. While fewer than 10
 * high samples have been counted, the tens part is the number of falling
 * edges and the units digit the number of rising edges. The value is printed
 * as plain "%d\n", so it can have one digit or more than two.
 *
 * Copyright (C) 2026 The nanokvm-kdrv authors
 */

#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

#include "lt_int.h"

#define LT_INT_NAME		"LT-INT"
#define LT_INT_PROC_NAME	"lt_int"
#define LT_INT_LOW_STEP		10
#define LT_INT_HIGH_STEP	1
/* A write of more than this many bytes is refused (KD-S1 3.3). */
#define LT_INT_WRITE_MAX	15

/* Global GPIO number of the bridge interrupt line: port E line 1 (KD-S1 2.1). */
static int lt_int_gpio = 353;
module_param(lt_int_gpio, int, 0444);
MODULE_PARM_DESC(lt_int_gpio,
		 "global GPIO number of the HDMI bridge interrupt (LT-INT), -1 to disable");

static bool lt_int_log = true;
module_param(lt_int_log, bool, 0644);
MODULE_PARM_DESC(lt_int_log, "log every LT-INT edge (rate-limited)");

static struct {
	struct mutex lock;		/* serialises register/unregister */
	atomic_t count;			/* KD-S1 R2: starts at 0 at module load */
	struct gpio_desc *desc;
	struct proc_dir_entry *proc;
	int irq;
	bool gpio_claimed;
	bool irq_requested;
} lt_int = {
	.lock = __MUTEX_INITIALIZER(lt_int.lock),
	.count = ATOMIC_INIT(0),
	.irq = -1,
};

static irqreturn_t lt_int_isr(int irq, void *dev_id)
{
	/* Raw level: the line's active-low flag is ignored (KD-S1 2.3). */
	int level = gpiod_get_raw_value(lt_int.desc);

	/*
	 * Same text and default level as the stock module, so dmesg
	 * comparisons match (KD-S1 R6); rate-limited here.
	 */
	if (lt_int_log)
		printk_ratelimited(KERN_DEFAULT "LT6911--:-- INT!!##\n");

	atomic_add(level ? LT_INT_HIGH_STEP : LT_INT_LOW_STEP, &lt_int.count);

	return IRQ_HANDLED;
}

static int lt_int_proc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", atomic_read(&lt_int.count));
	return 0;
}

static int lt_int_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, lt_int_proc_show, NULL);
}

static ssize_t lt_int_proc_write(struct file *file, const char __user *ubuf,
				 size_t count, loff_t *ppos)
{
	char buf[LT_INT_WRITE_MAX + 1];
	int val;

	if (count > LT_INT_WRITE_MAX)
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	/*
	 * sscanf, not kstrtoint: the stock interface skips leading white
	 * space and ignores trailing text ("12abc" stores 12), and user space
	 * may rely on that (KD-S1 3.3).
	 */
	if (sscanf(buf, "%d", &val) != 1)
		return -EINVAL;

	/* Overwrite, not add; the file position is left alone. */
	atomic_set(&lt_int.count, val);

	return count;
}

static const struct proc_ops lt_int_proc_ops = {
	.proc_open	= lt_int_proc_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
	.proc_write	= lt_int_proc_write,
};

/**
 * cif_lt_int_uses_gpio() - whether @gpio is the LT-INT line
 * @gpio: global GPIO number
 *
 * The LT-INT line must not be used for anything else (KD-S1 R5).
 */
bool cif_lt_int_uses_gpio(int gpio)
{
	return gpio_is_valid(lt_int_gpio) && gpio == lt_int_gpio;
}

/**
 * cif_lt_int_register() - create /proc/lt_int and hook the LT-INT interrupt
 * @dev: the cif device, for messages only
 *
 * Called from probe after the CSI interrupts are set up (KD-S1 4.1). A failure
 * is reported but never fails probe (KD-S1 R1); whatever could be set up stays
 * in place. Calling it again while registered does nothing.
 */
void cif_lt_int_register(struct device *dev)
{
	int ret;

	mutex_lock(&lt_int.lock);

	/* World-writable on purpose: the stock node is 0666 (KD-S1 3.1). */
	if (!lt_int.proc) {
		lt_int.proc = proc_create(LT_INT_PROC_NAME, 0666, NULL,
					  &lt_int_proc_ops);
		if (!lt_int.proc)
			dev_warn(dev, "cannot create /proc/%s\n",
				 LT_INT_PROC_NAME);
	}

	if (!gpio_is_valid(lt_int_gpio) || lt_int.gpio_claimed)
		goto out;

	ret = gpio_request(lt_int_gpio, LT_INT_NAME);
	if (ret) {
		dev_warn(dev, "cannot claim GPIO %d for %s: %d\n",
			 lt_int_gpio, LT_INT_NAME, ret);
		goto out;
	}
	lt_int.gpio_claimed = true;
	lt_int.desc = gpio_to_desc(lt_int_gpio);

	/* Direction is left as it is: an input after reset (KD-S1 2.1). */
	lt_int.irq = gpiod_to_irq(lt_int.desc);
	if (lt_int.irq < 0) {
		dev_warn(dev, "no IRQ for GPIO %d: %d\n", lt_int_gpio,
			 lt_int.irq);
		goto out;
	}

	ret = request_irq(lt_int.irq, lt_int_isr,
			  IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING,
			  LT_INT_NAME, &lt_int);
	if (ret) {
		dev_warn(dev, "cannot request IRQ %d for %s: %d\n",
			 lt_int.irq, LT_INT_NAME, ret);
		goto out;
	}
	lt_int.irq_requested = true;
	dev_info(dev, "%s on GPIO %d, IRQ %d\n", LT_INT_NAME, lt_int_gpio,
		 lt_int.irq);
out:
	mutex_unlock(&lt_int.lock);
}

/**
 * cif_lt_int_unregister() - release what cif_lt_int_register() set up
 *
 * Releases in IRQ, GPIO, proc order and only what was acquired (KD-S1 4.2).
 * The counter keeps its value, as in the stock module, where it lives in
 * module data until the module is unloaded.
 */
void cif_lt_int_unregister(void)
{
	mutex_lock(&lt_int.lock);
	if (lt_int.irq_requested) {
		free_irq(lt_int.irq, &lt_int);
		lt_int.irq_requested = false;
	}
	lt_int.irq = -1;
	if (lt_int.gpio_claimed) {
		gpio_free(lt_int_gpio);
		lt_int.gpio_claimed = false;
	}
	lt_int.desc = NULL;
	if (lt_int.proc) {
		proc_remove(lt_int.proc);
		lt_int.proc = NULL;
	}
	mutex_unlock(&lt_int.lock);
}
