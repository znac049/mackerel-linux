// SPDX-License-Identifier: GPL-2.0
/*
 * CompactFlash driver for the Mega-Micros SBC-3
 *
 * The card is in True IDE mode, with its command registers on even
 * addresses and its data register 16 bits wide. The card's interrupt isn't
 * connected on the board, and neither is /CS1 (so there's no control
 * register, for a software reset) unless it's been modified. This uses
 * neither.
 *
 * It isn't a libata driver because of that missing interrupt. When polling,
 * libata sleeps for a tick or two (20 ms) whenever a card takes more than
 * 50 us to respond, and it copies the data with interrupts off, which would
 * lose timer ticks and serial input. This one keeps interrupts on. It's also
 * much smaller, as it doesn't need the SCSI layer.
 *
 * The disk is /dev/cfa, and its partitions are /dev/cfa1 and so on.
 */

#include <linux/ata.h>
#include <linux/blk-mq.h>
#include <linux/blkdev.h>
#include <linux/delay.h>
#include <linux/hdreg.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>

#include <asm/io.h>
#include <asm/sbc3.h>
#include <asm/setup.h>

#define CF_NAME		"sbc3-cf"

#define CF_REG(n)	(*(volatile u8 *)(SBC3_CF_VIRT + 2 * (n)))
#define CF_DATA		((volatile u16 __iomem *)SBC3_CF_VIRT)

#define CF_MAX_SECTORS	128		/* in one command (256 is possible) */
#define CF_MINORS	8		/* the disk and 7 partitions */
#define CF_TRIES	3

#define CF_TIMEOUT	(5 * HZ)	/* for any one step */
#define CF_PROBE_TIMEOUT (HZ / 2)	/* there may not be a card */
#define CF_FLUSH_TIMEOUT (30 * HZ)

/* SET FEATURES: turn 8-bit transfers off */
#define CF_8BIT_OFF	0x81

#define SECTOR_WORDS	(SECTOR_SIZE / 2)

static DEFINE_MUTEX(cf_lock);		/* one command at a time */
static struct blk_mq_tag_set cf_tag_set;
static struct gendisk *cf_disk;
static int cf_major;

/*
 * Wait for the card to stop being busy, and return its status, or -EIO if it
 * takes too long. Cards usually respond within a millisecond or so, which is
 * much less than a timer tick, so poll at first, letting anything else run.
 */
static int cf_wait(unsigned long timeout)
{
	unsigned long start = jiffies;
	u8 status;

	ndelay(400);			/* BSY can take this long to appear */

	for (;;) {
		status = CF_REG(ATA_REG_STATUS);
		if (!(status & ATA_BUSY))
			return status;

		if (time_after(jiffies, start + timeout))
			return -EIO;

		if (time_after(jiffies, start + 2))
			schedule_timeout_uninterruptible(1);
		else
			cond_resched();
	}
}

/* Wait until the card is ready to transfer a sector */
static int cf_wait_data(unsigned long timeout)
{
	int status = cf_wait(timeout);

	if (status < 0)
		return status;
	if (status & (ATA_ERR | ATA_DF))
		return -EIO;

	return (status & ATA_DRQ) ? 0 : -EIO;
}

/*
 * Get the card ready for a command: wait for it, and if it's still trying to
 * transfer data from one that failed, let it. (That's the best there is
 * without a reset.)
 */
static int cf_settle(unsigned long timeout)
{
	int status, sectors = 0;

	for (;;) {
		status = cf_wait(timeout);
		if (status < 0 || !(status & ATA_DRQ))
			return status < 0 ? status : 0;
		if (sectors++ == 256)
			return -EIO;

		for (int i = 0; i < SECTOR_WORDS; i++)
			(void)raw_inw(CF_DATA);
	}
}

static void cf_command(u8 command, sector_t sector, unsigned int count)
{
	CF_REG(ATA_REG_NSECT) = count;	/* 256 is 0 */
	CF_REG(ATA_REG_LBAL) = sector;
	CF_REG(ATA_REG_LBAM) = sector >> 8;
	CF_REG(ATA_REG_LBAH) = sector >> 16;
	CF_REG(ATA_REG_DEVICE) = ATA_DEVICE_OBS | ATA_LBA | ((sector >> 24) & 0x0f);
	CF_REG(ATA_REG_CMD) = command;
}

static int cf_transfer(struct request *rq)
{
	bool write = rq_data_dir(rq) == WRITE;
	struct req_iterator iter;
	struct bio_vec bv;
	int status, err;

	err = cf_settle(CF_TIMEOUT);
	if (err)
		return err;

	cf_command(write ? ATA_CMD_PIO_WRITE : ATA_CMD_PIO_READ,
		   blk_rq_pos(rq), blk_rq_sectors(rq));

	rq_for_each_segment(bv, rq, iter) {
		void *buf = bvec_virt(&bv);

		for (unsigned int done = 0; done < bv.bv_len; done += SECTOR_SIZE) {
			err = cf_wait_data(CF_TIMEOUT);
			if (err)
				return err;

			/* Byte 0 is in the high byte, as in memory: no swapping */
			if (write)
				raw_outsw(CF_DATA, buf + done, SECTOR_WORDS);
			else
				raw_insw(CF_DATA, buf + done, SECTOR_WORDS);
		}
	}

	/* The last sector has to be stored, or may have had an error */
	status = cf_wait(CF_TIMEOUT);
	if (status < 0)
		return status;

	return (status & (ATA_ERR | ATA_DF | ATA_DRQ)) ? -EIO : 0;
}

static int cf_flush(void)
{
	int status, err;

	err = cf_settle(CF_TIMEOUT);
	if (err)
		return err;

	cf_command(ATA_CMD_FLUSH, 0, 0);
	status = cf_wait(CF_FLUSH_TIMEOUT);
	if (status < 0)
		return status;

	return (status & (ATA_ERR | ATA_DF)) ? -EIO : 0;
}

static blk_status_t cf_queue_rq(struct blk_mq_hw_ctx *hctx,
				const struct blk_mq_queue_data *bd)
{
	struct request *rq = bd->rq;
	int err = -EIO;

	blk_mq_start_request(rq);

	mutex_lock(&cf_lock);
	switch (req_op(rq)) {
	case REQ_OP_READ:
	case REQ_OP_WRITE:
		for (int try = 0; try < CF_TRIES && err; try++) {
			err = cf_transfer(rq);
			if (err)
				pr_warn_ratelimited(CF_NAME ": %s of %u sectors at %llu failed (status %02x, error %02x)\n",
						    rq_data_dir(rq) == WRITE ? "write" : "read",
						    blk_rq_sectors(rq),
						    (unsigned long long)blk_rq_pos(rq),
						    CF_REG(ATA_REG_STATUS),
						    CF_REG(ATA_REG_ERR));
		}
		break;
	case REQ_OP_FLUSH:
		err = cf_flush();
		break;
	default:
		break;
	}
	mutex_unlock(&cf_lock);

	blk_mq_end_request(rq, errno_to_blk_status(err));
	return BLK_STS_OK;
}

static const struct blk_mq_ops cf_mq_ops = {
	.queue_rq	= cf_queue_rq,
};

/* For fdisk: a made-up geometry, as the card's own is meaningless */
static int cf_getgeo(struct gendisk *disk, struct hd_geometry *geo)
{
	geo->heads = 16;
	geo->sectors = 63;
	geo->cylinders = min_t(sector_t, get_capacity(disk) >> 10, 65535);
	return 0;
}

static const struct block_device_operations cf_fops = {
	.owner		= THIS_MODULE,
	.getgeo		= cf_getgeo,
};

/* Is there a card? If so, read its identity (as little-endian words) */
static int __init cf_identify(u16 *id)
{
	int err;

	CF_REG(ATA_REG_DEVICE) = ATA_DEVICE_OBS | ATA_LBA;
	ndelay(400);

	/* With no card, nothing remembers what's written */
	CF_REG(ATA_REG_NSECT) = 0x55;
	CF_REG(ATA_REG_LBAL) = 0xaa;
	if (CF_REG(ATA_REG_NSECT) != 0x55 || CF_REG(ATA_REG_LBAL) != 0xaa)
		return -ENODEV;

	err = cf_settle(CF_PROBE_TIMEOUT);
	if (err)
		return err;

	/*
	 * The monitor uses 8-bit transfers. The boot loader turns them off,
	 * but make sure. A card that doesn't know the command only has 16-bit
	 * transfers, so an error doesn't matter.
	 */
	CF_REG(ATA_REG_FEATURE) = CF_8BIT_OFF;
	cf_command(ATA_CMD_SET_FEATURES, 0, 0);
	err = cf_wait(CF_PROBE_TIMEOUT);
	if (err < 0)
		return err;

	cf_command(ATA_CMD_ID_ATA, 0, 0);
	err = cf_wait_data(CF_PROBE_TIMEOUT);
	if (err)
		return err;

	raw_insw(CF_DATA, id, ATA_ID_WORDS);
	for (int i = 0; i < ATA_ID_WORDS; i++)
		le16_to_cpus((__le16 *)&id[i]);

	err = cf_wait(CF_PROBE_TIMEOUT);
	return err < 0 ? err : 0;
}

/* Text in the identity has its bytes the other way round, and is padded */
static void __init cf_id_string(const u16 *id, char *s, unsigned int word,
				unsigned int len)
{
	unsigned int i;

	for (i = 0; i < len; i++)
		s[i] = i & 1 ? id[word + i / 2] : id[word + i / 2] >> 8;
	while (i > 0 && (s[i - 1] == ' ' || !s[i - 1]))
		i--;
	s[i] = '\0';
}

static int __init sbc3_cf_init(void)
{
	struct queue_limits lim = {
		.max_hw_sectors	= CF_MAX_SECTORS,
	};
	char model[ATA_ID_PROD_LEN + 1];
	u32 sectors;
	bool cache;
	u16 *id;
	int err;

	if (!MACH_IS_SBC3)
		return -ENODEV;

	id = kmalloc_array(ATA_ID_WORDS, sizeof(*id), GFP_KERNEL);
	if (!id)
		return -ENOMEM;

	err = cf_identify(id);
	if (err) {
		pr_info(CF_NAME ": no card%s\n", err == -ENODEV ? "" : " that responds");
		kfree(id);
		return -ENODEV;
	}

	cf_id_string(id, model, ATA_ID_PROD, ATA_ID_PROD_LEN);
	sectors = ata_id_has_lba(id) ? ata_id_u32(id, ATA_ID_LBA_CAPACITY) : 0;
	cache = ata_id_wcache_enabled(id) && ata_id_has_flush(id);
	kfree(id);

	if (!sectors) {
		pr_err(CF_NAME ": '%s' doesn't support LBA\n", model);
		return -ENODEV;
	}

	if (cache)
		lim.features |= BLK_FEAT_WRITE_CACHE;

	cf_major = register_blkdev(0, CF_NAME);
	if (cf_major < 0)
		return cf_major;

	err = blk_mq_alloc_sq_tag_set(&cf_tag_set, &cf_mq_ops, 8, BLK_MQ_F_BLOCKING);
	if (err)
		goto unregister;

	cf_disk = blk_mq_alloc_disk(&cf_tag_set, &lim, NULL);
	if (IS_ERR(cf_disk)) {
		err = PTR_ERR(cf_disk);
		goto free_tags;
	}

	cf_disk->major = cf_major;
	cf_disk->first_minor = 0;
	cf_disk->minors = CF_MINORS;
	cf_disk->fops = &cf_fops;
	strscpy(cf_disk->disk_name, "cfa", DISK_NAME_LEN);
	set_capacity(cf_disk, sectors);

	pr_info(CF_NAME ": cfa: '%s', %u MB%s\n", model, sectors / 2048,
		cache ? ", write cache on" : "");

	err = add_disk(cf_disk);
	if (err)
		goto put_disk;

	return 0;

put_disk:
	put_disk(cf_disk);
free_tags:
	blk_mq_free_tag_set(&cf_tag_set);
unregister:
	unregister_blkdev(cf_major, CF_NAME);
	return err;
}
device_initcall(sbc3_cf_init);

MODULE_DESCRIPTION("Mega-Micros SBC-3 CompactFlash driver");
MODULE_LICENSE("GPL");
