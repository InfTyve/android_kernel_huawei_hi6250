// SPDX-License-Identifier: GPL-2.0
/*
 * Cache-partition kernel console logger.
 *
 * Mirrors the kernel console into the last 8 MiB of the cache partition.
 * Debug only: if boot hangs before adbd starts, reboot into recovery and
 * dump that region with dd.
 */

#include <linux/console.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#define KCACHE_DEV	"/dev/block/bootdevice/by-name/cache"
#define KCACHE_REGION	(8 * 1024 * 1024)
#define KCACHE_RING	(2 * 1024 * 1024)
#define KCACHE_BUF	4096

static char kcache_ring[KCACHE_RING];
static unsigned int kcache_head;
static unsigned int kcache_tail;
static DEFINE_SPINLOCK(kcache_lock);

static struct file *kcache_file;
static loff_t kcache_base;
static loff_t kcache_pos;
static bool kcache_ready;

static struct delayed_work kcache_work;

static void kcache_console_write(struct console *co, const char *s,
				 unsigned int count)
{
	unsigned long flags;

	spin_lock_irqsave(&kcache_lock, flags);
	while (count--) {
		kcache_ring[kcache_head] = *s++;
		kcache_head = (kcache_head + 1) % KCACHE_RING;
		if (kcache_head == kcache_tail)
			kcache_tail = (kcache_tail + 1) % KCACHE_RING;
	}
	spin_unlock_irqrestore(&kcache_lock, flags);
}

static struct console kcache_console = {
	.name	= "kcache",
	.write	= kcache_console_write,
	.flags	= CON_PRINTBUFFER,
	.index	= -1,
};

static bool kcache_open_device(void)
{
	struct file *f;
	loff_t size;
	char hdr[96];
	int len;

	f = filp_open(KCACHE_DEV, O_WRONLY | O_SYNC, 0);
	if (IS_ERR(f))
		return false;

	size = i_size_read(file_inode(f));
	if (size < KCACHE_REGION) {
		filp_close(f, NULL);
		return false;
	}

	kcache_base = (size - KCACHE_REGION) & ~(loff_t)0xfff;
	kcache_pos = kcache_base;
	kcache_file = f;
	kcache_ready = true;

	len = scnprintf(hdr, sizeof(hdr),
			"\n===== KCACHELOG v1 base=%lld region=%d =====\n",
			kcache_base, KCACHE_REGION);
	kernel_write(kcache_file, hdr, len, kcache_pos);
	kcache_pos += len;
	return true;
}

static void kcache_flush(struct work_struct *work)
{
	char buf[KCACHE_BUF];
	unsigned long flags;
	unsigned int n;
	ssize_t ret;

	if (!kcache_ready)
		kcache_open_device();
	if (!kcache_ready)
		goto out;

	for (;;) {
		spin_lock_irqsave(&kcache_lock, flags);
		if (kcache_head == kcache_tail) {
			spin_unlock_irqrestore(&kcache_lock, flags);
			break;
		}
		if (kcache_head > kcache_tail)
			n = min_t(unsigned int, kcache_head - kcache_tail,
				  sizeof(buf));
		else
			n = min_t(unsigned int, KCACHE_RING - kcache_tail,
				  sizeof(buf));
		memcpy(buf, kcache_ring + kcache_tail, n);
		spin_unlock_irqrestore(&kcache_lock, flags);

		if (kcache_pos + n > kcache_base + KCACHE_REGION) {
			kcache_pos = kcache_base;
			kernel_write(kcache_file, "\n", 1, kcache_pos);
			kcache_pos++;
		}

		ret = kernel_write(kcache_file, buf, n, kcache_pos);
		if (ret <= 0)
			break;
		kcache_pos += ret;

		spin_lock_irqsave(&kcache_lock, flags);
		kcache_tail = (kcache_tail + ret) % KCACHE_RING;
		spin_unlock_irqrestore(&kcache_lock, flags);
		if (ret != n)
			break;
	}
out:
	schedule_delayed_work(&kcache_work, msecs_to_jiffies(1000));
}

static int __init kcache_console_init(void)
{
	register_console(&kcache_console);
	return 0;
}
early_initcall(kcache_console_init);

static int __init kcache_flush_init(void)
{
	INIT_DELAYED_WORK(&kcache_work, kcache_flush);
	schedule_delayed_work(&kcache_work, 0);
	return 0;
}
late_initcall(kcache_flush_init);
