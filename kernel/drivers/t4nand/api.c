#include <linux/module.h>
#include <linux/slab.h>
#include "apple_flash.h"

//
// NAND
//

#include <linux/moduleparam.h>
bool apple_flash_aes = true;	/* t4ftl turns it off: AES in software there */
//EXPORT(apple_flash_aes);
module_param(apple_flash_aes, bool, 0644);
/* 2026-12-06: programs/erases only when this is set (debugfs/param), never at boot */
static bool apple_flash_allow_write;
module_param(apple_flash_allow_write, bool, 0644);

int apple_nand_special_page(struct apple_nand *_nd, u16 _ce, char _page[16],
		uint8_t* _buffer, size_t _amt)
{
	int pagesz = _nd->get(_nd, NAND_PAGE_SIZE);
	int bpce = _nd->get(_nd, NAND_BLOCKS_PER_CE);
	int bpb = _nd->get(_nd, NAND_BLOCKS_PER_BANK);
	int ppb = _nd->get(_nd, NAND_PAGES_PER_BLOCK);
	int baddr = _nd->get(_nd, NAND_BANK_ADDRESS_SPACE);
	int oobsz = _nd->get(_nd, NAND_OOB_ALLOC);
	u8 *buf, *oob;
	int lowestBlock = bpce - (bpce/10);
	int block;
	int ret;
	int retval;

	int doAes = -1;
	struct cdma_aes aes;

	buf = kmalloc(pagesz, GFP_KERNEL);
	oob = kmalloc(oobsz, GFP_KERNEL);

	for(block = bpce-1; block >= lowestBlock; block--)
	{
		int page;
		int badCount = 0;

		if(((bpce - 1 - block) & 31) == 0)
			printk(KERN_WARNING "apple_nand: looking for %.16s on ce %d: block %d\n",
			       _page, _ce, block);

		int realBlock = (block/bpb) * baddr	+ (block % bpb);
		for(page = 0; page < ppb; page++)
		{
			if(badCount > 2)
				break;

			if((doAes = _nd->default_aes(_nd, &aes, 1)) >= 0)
				_nd->aes(_nd, &aes);

			ret = apple_nand_read_page(_nd, _ce,
					(realBlock * ppb) + page, buf, oob);

			if(ret < 0)
			{
				/* pages are programmed in order: the first empty one
				 * means the rest of the block is empty too (the scan of
				 * the top 10 % of the chip read every page: 53k reads,
				 * minutes, 2026-12-05) */
				if(ret == -ENOENT)
					break;
				badCount++;
				continue;
			}

			/*{
				int sp = 1, i;
				for(i = 0; i < 16; i++)
				{
					if(!buf[i] || (buf[i] >= 'A' && buf[i] <= 'Z'))
						continue;
					
					sp = 0;
					break;
				}
				
				if(sp)
					print_hex_dump(KERN_INFO, "h2fmi special-page: ", DUMP_PREFIX_OFFSET, 32,
								   1, buf, 0x200, true);
								   }*/
				
			if(memcmp(buf, _page, 16) == 0)	/* was sizeof(_page): a pointer, 4 */
			{
				if(_buffer)
				{
					size_t size = min(((size_t)((size_t*)buf)[13]), _amt);
					memcpy(_buffer, buf + 0x38, size);
				}

				retval = 0;
				goto exit;
			}
		}
	}

	printk(KERN_ERR "apple_nand: failed to find special page %s.\n", _page);
	retval = -ENOENT;

 exit:
	kfree(buf);
	kfree(oob);
	if(doAes >= 0)
		_nd->aes(_nd, NULL);
	return retval;
}
//EXPORT(apple_nand_special_page);

int apple_nand_read_page(struct apple_nand *_nd, u16 _ce, page_t _page,
		uint8_t *_data, uint8_t *_oob)
{
	struct scatterlist sg_buf, sg_oob;

	if(!_nd->read)
		return -EPERM;

	sg_init_one(&sg_buf, _data, _nd->get(_nd, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _nd->get(_nd, NAND_OOB_ALLOC));

	return _nd->read(_nd, 1, &_ce, &_page, &sg_buf, _data ? 1 : 0,
					 &sg_oob, _oob ? 1 : 0);
}
//EXPORT(apple_nand_read_page);

int apple_nand_write_page(struct apple_nand *_nd, u16 _ce, page_t _page,
		const uint8_t *_data, const uint8_t *_oob)
{
	struct scatterlist sg_buf, sg_oob;

	if(!apple_flash_allow_write)
		return -EPERM;
	if(!_nd->write)
		return -EPERM;

	sg_init_one(&sg_buf, _data, _nd->get(_nd, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _nd->get(_nd, NAND_OOB_ALLOC));

	return _nd->write(_nd, 1, &_ce, &_page, &sg_buf, _data ? 1 : 0,
					  &sg_oob, _oob ? 1 : 0);
}
//EXPORT(apple_nand_write_page);

int apple_nand_erase_block(struct apple_nand *_nd, u16 _ce, page_t _page)
{
	if(!apple_flash_allow_write)
		return -EPERM;
	if(!_nd->erase)
		return -EPERM;

	return _nd->erase(_nd, 1, &_ce, &_page);
}
//EXPORT(apple_nand_erase_block);

int apple_nand_register(struct apple_nand *_nd, struct apple_vfl *_vfl, struct device *_dev)
{
	printk(KERN_INFO "%s: %p, %p, %p\n", __func__, _nd, _vfl, _dev);

	if(_nd->vfl)
		panic("apple_nand: tried to register a NAND device more than once.\n");

	_nd->device = get_device(_dev);
	if(!_nd->device)
	{
		printk(KERN_ERR "apple_nand: tried to register dying device!\n");
		return -ENOENT;
	}

	if(_vfl->num_devices >= _vfl->max_devices)
		panic("apple_nand: tried to register more devices than we said we would!\n");

	_nd->vfl = _vfl;
	_nd->index = _vfl->num_devices;
	_vfl->num_devices++;
	_vfl->devices[_nd->index] = _nd;
	return 0;
}
//EXPORT(apple_nand_register);

void apple_nand_unregister(struct apple_nand *_nd)
{
	if(!_nd->vfl)
	{
		printk(KERN_WARNING "apple_nand: tried to unregister non-registered nand!\n");
		return;
	}

	// TODO: signal vfl layer!

	put_device(_nd->device);
	_nd->vfl->devices[_nd->index] = NULL;
	_nd->vfl = NULL;
}
//EXPORT(apple_nand_unregister);

//
// VFL
//

int apple_vfl_special_page(struct apple_vfl *_vfl,
						   u16 _ce, char _page[16],
						   uint8_t* _buffer, size_t _amt)
{
	struct apple_chip_map *chip = &_vfl->chips[_ce];
	struct apple_nand *nand = _vfl->devices[chip->bus];
	return apple_nand_special_page(nand, chip->chip,
								   _page, _buffer, _amt);
}

static int __apple_vfl_read_nand_pages(struct apple_vfl *_vfl,
		size_t _count, u16 *_ces, page_t *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob,
		struct cdma_aes *_aes_override);

int apple_vfl_read_nand_pages(struct apple_vfl *_vfl,
		size_t _count, u16 *_ces, page_t *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob)
{
	return __apple_vfl_read_nand_pages(_vfl, _count, _ces, _pages, _sg_data, _sg_num_data,
					   _sg_oob, _sg_num_oob, NULL);
}

/* 2026-12-14: one page, CDMA AES with the caller's key/IV instead of the default
 * (t4ftl: user pages = key 1, IV from the logical page).  Reads only. */
int apple_vfl_read_nand_page_aes(struct apple_vfl *_vfl, u16 _ce, page_t _page,
		uint8_t *_data, uint8_t *_oob, struct cdma_aes *_aes)
{
	struct scatterlist sg_buf, sg_oob;

	sg_init_one(&sg_buf, _data, _vfl->get(_vfl, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _vfl->get(_vfl, NAND_OOB_ALLOC));
	return __apple_vfl_read_nand_pages(_vfl, 1, &_ce, &_page, &sg_buf, _data ? 1 : 0,
					   &sg_oob, _oob ? 1 : 0, _aes);
}

static int __apple_vfl_read_nand_pages(struct apple_vfl *_vfl,
		size_t _count, u16 *_ces, page_t *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob,
		struct cdma_aes *_aes_override)
{
	// Check whether this is all on one bus, if so, just pass-through

	int ret, ok = 1, ce, bus, i;

	if(!_count)
		return 0;

	ce = _ces[0];
	bus = _vfl->chips[ce].bus;
	for(i = 1; i < _count; i++)
	{
		if(_vfl->chips[_ces[i]].bus != bus)
		{
			ok = 0;
			break;
		}
	}

	if(ok)
	{
		// only one bus, pass it along!

		struct apple_nand *nand = _vfl->devices[bus];
		u16 *chips = kmalloc(sizeof(*chips)*_count, GFP_KERNEL);
		if(!chips)
			return -ENOMEM;
		/* the bus's own chip numbers: this list was passed down
		 * uninitialised, and the first VFL read of the iPhone 4 hung
		 * selecting a CE that does not exist (2026-12-05) */
		for(i = 0; i < _count; i++)
			chips[i] = _vfl->chips[_ces[i]].chip;

		/* with the default NAND AES, as openiBoot's VSVFL reads (its
		 * disable_aes = 0) and as apple_nand_special_page does: without
		 * it the VFL context came back as ciphertext ("unsupported
		 * vendor 0xff87b3e4", 2026-12-05).  apple_flash_aes=0 reads raw. */
		{
			struct cdma_aes aes;
			int doAes = (apple_flash_aes && nand->default_aes)
				? nand->default_aes(nand, &aes, 1) : -1;

			if(_aes_override)
			{
				nand->aes(nand, _aes_override);
				doAes = 0;
			}
			else if(doAes >= 0)
				nand->aes(nand, &aes);
			ret = nand->read(nand, _count, chips, _pages,
							 _sg_data, _sg_num_data,
							 _sg_oob, _sg_num_oob);
			if(doAes >= 0)
				nand->aes(nand, NULL);
		}
		kfree(chips);
		return ret;
	}
	else
	{
/*
		int nd = _vfl->num_devices;
		u16 *chips = kmalloc(sizeof(*chips)*_count*nd, GFP_KERNEL);
		page_t *pages = kmalloc(sizeof(*pages)*_count*nd, GFP_KERNEL);
		int *count = kzalloc(sizeof(*count)*nd, GFP_KERNEL);
		int num_bus = 0;

		if(!chips || !pages || !count)
		{
			kfree(chips);
			kfree(pages);
			kfree(count);
			return -ENOMEM;
		}

		for(i = 0; i < _count; i++)
		{
			int ce = _ces[i];
			int bus = _vfl->chips[ce].bus;
			int realCE = _vfl->chips[ce].chip;
			
			int idx = count[bus]++;
			chips[bus*_count + idx] = realCE;
			pages[bus*_count + idx] = _pages[i];
		}

		ret = 0;
		for(i = 0; i < nd; i++)
		{
			struct apple_nand *nand = _vfl->devices[i];

			if(!count[i])
				continue;
			
			ret = nand->read(nand, count[i],
							 &chips[i*_count],
							 &pages[i*_count],
							 
							 // ARGH, NEED TO SPLIT SGs!
		}
*/
		panic("apple-flash: SG splitting not yet implemented!\n");
	}
}
//EXPORT(apple_vfl_read_nand_pages);

int apple_vfl_write_nand_pages(struct apple_vfl *_vfl,
		size_t _count, u16 *_ces, page_t *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob)
{
	// Check whether this is all on one bus, if so, just pass-through

	int ret, ok = 1, ce, bus, i;

	if(!_count)
		return 0;

	ce = _ces[0];
	bus = _vfl->chips[ce].bus;
	for(i = 1; i < _count; i++)
	{
		if(_vfl->chips[_ces[i]].bus != bus)
		{
			ok = 0;
			break;
		}
	}

	if(ok)
	{
		// only one bus, pass it along!

		struct apple_nand *nand = _vfl->devices[bus];
		u16 *chips = kmalloc(sizeof(*chips)*_count, GFP_KERNEL);
		if(!chips)
			return -ENOMEM;
		for(i = 0; i < _count; i++)	/* as in the read path */
			chips[i] = _vfl->chips[_ces[i]].chip;

		if(!apple_flash_allow_write || !nand->write)
		{
			kfree(chips);
			return -EPERM;
		}
		/* encrypted with the default key exactly as reads decrypt
		 * (apple_flash_aes=0: data written as given) */
		{
			struct cdma_aes aes;
			int doAes = (apple_flash_aes && nand->default_aes)
				? nand->default_aes(nand, &aes, 0) : -1;

			if(doAes >= 0)
				nand->aes(nand, &aes);
			ret = nand->write(nand, _count, chips, _pages,
							 _sg_data, _sg_num_data,
							 _sg_oob, _sg_num_oob);
			if(doAes >= 0)
				nand->aes(nand, NULL);
		}
		kfree(chips);
		return ret;
	}
	else
		panic("apple-flash: SG splitting not implemented!\n");
}
//EXPORT(apple_vfl_write_nand_pages);

int apple_vfl_read_nand_page(struct apple_vfl *_vfl, u16 _ce,
		page_t _page, uint8_t *_data, uint8_t *_oob)
{
	struct scatterlist sg_buf, sg_oob;

	sg_init_one(&sg_buf, _data, _vfl->get(_vfl, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _vfl->get(_vfl, NAND_OOB_ALLOC));

	return apple_vfl_read_nand_pages(_vfl, 1, &_ce, &_page,
					&sg_buf, _data ? 1 : 0,
					&sg_oob, _oob ? 1 : 0);
}
//EXPORT(apple_vfl_read_nand_page);

int apple_vfl_write_nand_page(struct apple_vfl *_vfl, u16 _ce,
        page_t _page, const uint8_t *_data, const uint8_t *_oob)
{
	struct scatterlist sg_buf, sg_oob;

	sg_init_one(&sg_buf, _data, _vfl->get(_vfl, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _vfl->get(_vfl, NAND_OOB_ALLOC));

	return apple_vfl_write_nand_pages(_vfl, 1, &_ce,
					&_page, &sg_buf, _data ? 1 : 0,
					&sg_oob, _oob ? 1 : 0);
}
//EXPORT(apple_vfl_write_nand_page);

/* 2026-12-14: one page program that may still be running on return (t4ftl
 * write_async; only for pages whose loss on a power cut is harmless, see t4ftl.c).
 * No AES here: t4ftl encrypts (apple_flash_aes = 0 once attached). */
int apple_vfl_write_nand_page_async(struct apple_vfl *_vfl, u16 _ce,
        page_t _page, const uint8_t *_data, const uint8_t *_oob)
{
	struct apple_nand *nand;
	struct scatterlist sg_buf, sg_oob;
	u16 chip;

	if(!apple_flash_allow_write || apple_flash_aes)
		return -EPERM;
	nand = _vfl->devices[_vfl->chips[_ce].bus];
	chip = _vfl->chips[_ce].chip;
	if(!nand->write_async)
		return -EPERM;
	sg_init_one(&sg_buf, _data, _vfl->get(_vfl, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _vfl->get(_vfl, NAND_OOB_ALLOC));
	return nand->write_async(nand, 1, &chip, &_page, &sg_buf, 1, &sg_oob, 1);
}

/* finish every bus's async program; the first failure since the last drain */
int apple_vfl_drain(struct apple_vfl *_vfl)
{
	int i, r, ret = 0;

	for(i = 0; i < _vfl->num_devices; i++)
	{
		struct apple_nand *nand = _vfl->devices[i];

		if(!nand || !nand->drain)
			continue;
		r = nand->drain(nand);
		if(r && !ret)
			ret = r;
	}
	return ret;
}

/* erase the block starting at row (first page) _row of VFL chip _ce */
int apple_vfl_erase_nand_block(struct apple_vfl *_vfl, u16 _ce, page_t _row)
{
	struct apple_nand *nand;
	u16 chip;

	if(!apple_flash_allow_write)
		return -EPERM;
	nand = _vfl->devices[_vfl->chips[_ce].bus];
	chip = _vfl->chips[_ce].chip;
	if(!nand->erase)
		return -EPERM;
	return nand->erase(nand, 1, &chip, &_row);
}
//EXPORT(apple_vfl_erase_nand_block);

int apple_vfl_read_page(struct apple_vfl *_vfl, page_t _page,
		uint8_t *_data, uint8_t *_oob)
{
	struct scatterlist sg_buf, sg_oob;

	if(!_vfl->read)
		return -EPERM;

	sg_init_one(&sg_buf, _data, _vfl->get(_vfl, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _vfl->get(_vfl, NAND_OOB_ALLOC));

	return _vfl->read(_vfl, 1, &_page, &sg_buf, _data ? 1 : 0,
					  &sg_oob, _oob ? 1 : 0);
}
//EXPORT(apple_vfl_read_page);

int apple_vfl_write_page(struct apple_vfl *_vfl, page_t _page,
		const uint8_t *_data, const uint8_t *_oob)
{
	struct scatterlist sg_buf, sg_oob;

	if(!_vfl->write)
		return -EPERM;

	sg_init_one(&sg_buf, _data, _vfl->get(_vfl, NAND_PAGE_SIZE));
	sg_init_one(&sg_oob, _oob, _vfl->get(_vfl, NAND_OOB_ALLOC));

	return _vfl->write(_vfl, 1, &_page, &sg_buf, _data ? 1 : 0,
					   &sg_oob, _oob ? 1 : 0);
}
//EXPORT(apple_vfl_write_page);

void apple_vfl_init(struct apple_vfl *_vfl)
{
	_vfl->devices = kzalloc(sizeof(*_vfl->devices)*_vfl->max_devices, GFP_KERNEL);

	if(!_vfl->max_chips)
		_vfl->max_chips = _vfl->max_devices*8;

	_vfl->chips = kzalloc(sizeof(*_vfl->chips)*_vfl->max_chips, GFP_KERNEL);
}
//EXPORT(apple_vfl_init);

/* t4nand: no VFL detection (t4ftl brings its own VSVFL/YAFTL); just the chip
 * map and NAND-level geometry queries through bus 0. */
static int t4_vfl_get(struct apple_vfl *_vfl, int _info)
{
	return apple_nand_get(_vfl->devices[0], _info);
}

int apple_vfl_register(struct apple_vfl *_vfl, enum apple_vfl_detection _detect)
{
	int i;

	if (!_vfl->num_devices)
		return -ENOENT;
	_vfl->num_chips = 0;
	for (i = 0; i < _vfl->num_devices; i++) {
		struct apple_nand *nand = _vfl->devices[i];
		int count = apple_nand_get(nand, NAND_NUM_CE);
		int bmap = apple_nand_get(nand, NAND_BITMAP);
		int j;
		u16 idx = 0;

		for (j = 0; j < count; j++) {
			struct apple_chip_map *map = &_vfl->chips[j + _vfl->num_chips];

			while ((bmap & 1) == 0) {
				if (!bmap)
					return -EINVAL;
				idx++;
				bmap >>= 1;
			}
			map->bus = i;
			map->chip = idx;
			/* (iDroid never advanced past a found chip: every CE of a
			 * bus mapped to the first one; harmless with 1 CE per bus) */
			idx++;
			bmap >>= 1;
		}
		_vfl->num_chips += count;
	}
	_vfl->get = t4_vfl_get;
	return 0;
}

void apple_vfl_unregister(struct apple_vfl *_vfl)
{
	kfree(_vfl->chips);
	kfree(_vfl->devices);
}
//EXPORT(apple_vfl_unregister);

//
// FTL
//

