// SPDX-License-Identifier: GPL-2.0
/*
 * CompactFlash driver for the Mega-Micros SBC-3
 *
 * There are two sockets, for the master and slave on one IDE bus. The cards
 * are in True IDE mode, with their command registers on even addresses and
 * the data register 16 bits wide. Their interrupts aren't connected on the
 * board, and neither is /CS1 (so there's no control register, for a software
 * reset) unless it's been modified. This uses neither.
 *
 * It isn't a libata driver because of that missing interrupt. When polling,
 * libata sleeps for a tick or two (20 ms) whenever a card takes more than
 * 50 us to respond, and it copies the data with interrupts off, which would
 * lose timer ticks and serial input. This one keeps interrupts on. It's also
 * much smaller, as it doesn't need the SCSI layer.
 *
 * The master is /dev/cfa, with partitions /dev/cfa1 and so on, and the slave
 * is /dev/cfb. But a card on its own is always /dev/cfa. One that's plugged in
 * while the board's running is the slave until the next reset, whichever
 * socket it's in, and this lets it have the name it'd usually have.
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
#define CF_CARDS	2
#define CF_TRIES	3

#define CF_TIMEOUT	(5 * HZ)	/* for any one step */
#define CF_PROBE_TIMEOUT (HZ / 2)	/* there may not be a card */
#define CF_FLUSH_TIMEOUT (30 * HZ)

/* SET FEATURES: turn 8-bit transfers off */
#define CF_8BIT_OFF	0x81

#define SECTOR_WORDS	(SECTOR_SIZE / 2)

struct cf_card {
	struct gendisk *disk;
	u8 select;			/* 0 for the master, or ATA_DEV1 */
};

static DEFINE_MUTEX(cf_lock);		/* one command at a time, on the bus */
static struct blk_mq_tag_set cf_tag_set;
static struct cf_card cf_cards[CF_CARDS];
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
 * Select a card and get it ready for a command: wait for it, and if it's still
 * trying to transfer data from one that failed, let it. (That's the best there
 * is without a reset.)
 */
static int cf_settle(const struct cf_card *card, unsigned long timeout)
{
	int status, sectors = 0;

	CF_REG(ATA_REG_DEVICE) = ATA_DEVICE_OBS | ATA_LBA | card->select;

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

static void cf_command(const struct cf_card *card, u8 command, sector_t sector,
		       unsigned int count)
{
	CF_REG(ATA_REG_NSECT) = count;	/* 256 is 0 */
	CF_REG(ATA_REG_LBAL) = sector;
	CF_REG(ATA_REG_LBAM) = sector >> 8;
	CF_REG(ATA_REG_LBAH) = sector >> 16;
	CF_REG(ATA_REG_DEVICE) = ATA_DEVICE_OBS | ATA_LBA | card->select |
				 ((sector >> 24) & 0x0f);
	CF_REG(ATA_REG_CMD) = command;
}

static int cf_transfer(const struct cf_card *card, struct request *rq)
{
	bool write = rq_data_dir(rq) == WRITE;
	struct req_iterator iter;
	struct bio_vec bv;
	int status, err;

	err = cf_settle(card, CF_TIMEOUT);
	if (err)
		return err;

	cf_command(card, write ? ATA_CMD_PIO_WRITE : ATA_CMD_PIO_READ,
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

static int cf_flush(const struct cf_card *card)
{
	int status, err;

	err = cf_settle(card, CF_TIMEOUT);
	if (err)
		return err;

	cf_command(card, ATA_CMD_FLUSH, 0, 0);
	status = cf_wait(CF_FLUSH_TIMEOUT);
	if (status < 0)
		return status;

	return (status & (ATA_ERR | ATA_DF)) ? -EIO : 0;
}

static blk_status_t cf_queue_rq(struct blk_mq_hw_ctx *hctx,
				const struct blk_mq_queue_data *bd)
{
	const struct cf_card *card = hctx->queue->queuedata;
	struct request *rq = bd->rq;
	int err = -EIO;

	blk_mq_start_request(rq);

	mutex_lock(&cf_lock);
	switch (req_op(rq)) {
	case REQ_OP_READ:
	case REQ_OP_WRITE:
		for (int try = 0; try < CF_TRIES && err; try++) {
			err = cf_transfer(card, rq);
			if (err)
				pr_warn_ratelimited(CF_NAME ": %s: %s of %u sectors at %llu failed (status %02x, error %02x)\n",
						    card->disk->disk_name,
						    rq_data_dir(rq) == WRITE ? "write" : "read",
						    blk_rq_sectors(rq),
						    (unsigned long long)blk_rq_pos(rq),
						    CF_REG(ATA_REG_STATUS),
						    CF_REG(ATA_REG_ERR));
		}
		break;
	case REQ_OP_FLUSH:
		err = cf_flush(card);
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
static int __init cf_identify(const struct cf_card *card, u16 *id)
{
	const u8 ready = ATA_DRDY | ATA_DSC;
	int err;

	CF_REG(ATA_REG_DEVICE) = ATA_DEVICE_OBS | ATA_LBA | card->select;
	ndelay(400);

	/* With no card, nothing remembers what's written */
	CF_REG(ATA_REG_NSECT) = 0x55;
	CF_REG(ATA_REG_LBAL) = 0xaa;
	if (CF_REG(ATA_REG_NSECT) != 0x55 || CF_REG(ATA_REG_LBAL) != 0xaa)
		return -ENODEV;

	/*
	 * But with no slave, the master does for it, and may even answer. Only
	 * a real one says that it's ready.
	 */
	if (card->select) {
		err = cf_wait(CF_PROBE_TIMEOUT);
		if (err < 0 || (err & ready) != ready)
			return -ENODEV;
	}

	err = cf_settle(card, CF_PROBE_TIMEOUT);
	if (err)
		return err;

	/*
	 * The monitor uses 8-bit transfers. The boot loader turns them off,
	 * but make sure. A card that doesn't know the command only has 16-bit
	 * transfers, so an error doesn't matter.
	 */
	CF_REG(ATA_REG_FEATURE) = CF_8BIT_OFF;
	cf_command(card, ATA_CMD_SET_FEATURES, 0, 0);
	err = cf_wait(CF_PROBE_TIMEOUT);
	if (err < 0)
		return err;

	cf_command(card, ATA_CMD_ID_ATA, 0, 0);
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

static int __init cf_add_card(struct cf_card *card, int index, const u16 *id)
{
	struct queue_limits lim = {
		.max_hw_sectors	= CF_MAX_SECTORS,
	};
	char model[ATA_ID_PROD_LEN + 1];
	struct gendisk *disk;
	u32 sectors;
	bool cache;
	int err;

	cf_id_string(id, model, ATA_ID_PROD, ATA_ID_PROD_LEN);
	sectors = ata_id_has_lba(id) ? ata_id_u32(id, ATA_ID_LBA_CAPACITY) : 0;
	cache = ata_id_wcache_enabled(id) && ata_id_has_flush(id);

	if (!sectors) {
		pr_err(CF_NAME ": '%s' doesn't support LBA\n", model);
		return -ENODEV;
	}

	if (cache)
		lim.features |= BLK_FEAT_WRITE_CACHE;

	disk = blk_mq_alloc_disk(&cf_tag_set, &lim, card);
	if (IS_ERR(disk))
		return PTR_ERR(disk);

	card->disk = disk;
	disk->major = cf_major;
	disk->first_minor = index * CF_MINORS;
	disk->minors = CF_MINORS;
	disk->fops = &cf_fops;
	snprintf(disk->disk_name, DISK_NAME_LEN, "cf%c", 'a' + index);
	set_capacity(disk, sectors);

	pr_info(CF_NAME ": %s: '%s', %u MB, %s%s\n", disk->disk_name, model,
		sectors / 2048, card->select ? "slave" : "master",
		cache ? ", write cache on" : "");

	err = add_disk(disk);
	if (err) {
		put_disk(disk);
		card->disk = NULL;
	}
	return err;
}

static int __init sbc3_cf_init(void)
{
	const size_t id_size = ATA_ID_WORDS * sizeof(u16);
	int err, found = 0, added = 0;
	u16 *ids;

	if (!MACH_IS_SBC3)
		return -ENODEV;

	ids = kmalloc(CF_CARDS * id_size, GFP_KERNEL);
	if (!ids)
		return -ENOMEM;

	/* Look at both first, as adding one reads its partition table */
	for (int device = 0; device < CF_CARDS; device++) {
		struct cf_card *card = &cf_cards[found];
		u16 *id = ids + found * ATA_ID_WORDS;

		card->select = device ? ATA_DEV1 : 0;
		err = cf_identify(card, id);
		if (err) {
			if (err != -ENODEV)
				pr_warn(CF_NAME ": the %s doesn't respond\n",
					device ? "slave" : "master");
			continue;
		}

		/* Using one card as two would ruin it. This has its serial no. */
		if (found && !memcmp(id, ids, id_size)) {
			pr_warn(CF_NAME ": ignoring the slave, as it looks like the master\n");
			continue;
		}
		found++;
	}

	if (!found) {
		pr_info(CF_NAME ": no cards\n");
		err = -ENODEV;
		goto free_ids;
	}

	cf_major = register_blkdev(0, CF_NAME);
	if (cf_major < 0) {
		err = cf_major;
		goto free_ids;
	}

	err = blk_mq_alloc_sq_tag_set(&cf_tag_set, &cf_mq_ops, 8, BLK_MQ_F_BLOCKING);
	if (err)
		goto unregister;

	for (int i = 0; i < found; i++) {
		err = cf_add_card(&cf_cards[i], i, ids + i * ATA_ID_WORDS);
		if (!err)
			added++;
	}
	if (added) {
		err = 0;
		goto free_ids;
	}

	blk_mq_free_tag_set(&cf_tag_set);
unregister:
	unregister_blkdev(cf_major, CF_NAME);
free_ids:
	kfree(ids);
	return err;
}
device_initcall(sbc3_cf_init);

MODULE_DESCRIPTION("Mega-Micros SBC-3 CompactFlash driver");
MODULE_LICENSE("GPL");
