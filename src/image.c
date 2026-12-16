/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief Reading MCUboot images: the running image's version, the image in slot 1, and comparing
 * versions.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <bootutil/bootutil_public.h>
#include <bootutil/image.h>

#include "fuz/fuz.h"
#include "fuz_internal.h"

/* The hash TLV MCUboot checks, as mcumgr's image management chooses it. */
#if defined(CONFIG_MCUBOOT_BOOTLOADER_USES_SHA512)
#define FUZ_TLV_SHA     IMAGE_TLV_SHA512
#define FUZ_TLV_SHA_LEN 64U
#else
#define FUZ_TLV_SHA     IMAGE_TLV_SHA256
#define FUZ_TLV_SHA_LEN 32U
#endif

/* A TLV type in erased flash: the TLV area ends here. */
#define FUZ_TLV_ERASED 0xffffU

LOG_MODULE_DECLARE(fuz, CONFIG_FUZ_LOG_LEVEL);

int fuz_get_running_version(struct mcuboot_img_sem_ver *version)
{
	struct mcuboot_img_header header;
	int rc;

	if (version == NULL) {
		return -EINVAL;
	}

	rc = boot_read_bank_header(boot_fetch_active_slot(), &header, sizeof(header));
	if (rc != 0) {
		LOG_ERR("Could not read the running image's header: %d", rc);
		return rc;
	}

	*version = header.h.v1.sem_ver;

	return 0;
}

/* Check that len bytes at off fit in the slot; counted in 64 bits, so that nothing wraps around. */
static bool fits_in_slot(const struct flash_area *fa, off_t off, size_t len)
{
	return (off >= 0) && ((uint64_t)off + len <= fa->fa_size);
}

/*
 * Find where the TLV areas of the image at off start: right after its header and code. Returns 0,
 * or -ENOENT if that is outside the slot. Counted in 64 bits: on a 32-bit target, a broken header's
 * sizes would wrap around in off_t, to a negative offset or one inside the code.
 */
static int find_tlv_areas(const struct flash_area *fa, off_t off, const struct image_header *header,
			  off_t *area_off)
{
	uint64_t start;

	if (off < 0) {
		return -ENOENT;
	}

	start = (uint64_t)off + sys_le16_to_cpu(header->ih_hdr_size) +
		sys_le32_to_cpu(header->ih_img_size);
	if (start > fa->fa_size) {
		return -ENOENT;
	}

	*area_off = (off_t)start;

	return 0;
}

/*
 * Read the image header at off. Returns 0, -ENOENT if no image starts there (not MCUboot's magic),
 * or the flash read's error.
 */
static int read_header(const struct flash_area *fa, off_t off, struct image_header *header)
{
	int rc;

	rc = flash_area_read(fa, off, header, sizeof(*header));
	if (rc != 0) {
		return rc;
	}

	if (sys_le32_to_cpu(header->ih_magic) != IMAGE_MAGIC) {
		return -ENOENT;
	}

	return 0;
}

/*
 * Read the header of a TLV area at off. Returns 0, -ENOENT if it does not fit in the slot, or the
 * flash read's error.
 */
static int read_tlv_info(const struct flash_area *fa, off_t off, struct image_tlv_info *info)
{
	if (!fits_in_slot(fa, off, sizeof(*info))) {
		return -ENOENT;
	}

	return flash_area_read(fa, off, info, sizeof(*info));
}

/*
 * Find the TLV area with the hash: right after the code, or after the protected TLV area if there
 * is one. Gives its offset and its header. Returns 0, -ENOENT if there is none, or the flash read's
 * error.
 */
static int find_hash_area(const struct flash_area *fa, off_t off, const struct image_header *header,
			  off_t *area_off, struct image_tlv_info *info)
{
	int rc;

	rc = find_tlv_areas(fa, off, header, area_off);
	if (rc != 0) {
		return rc;
	}

	rc = read_tlv_info(fa, *area_off, info);
	if (rc != 0) {
		return rc;
	}

	if (sys_le16_to_cpu(info->it_magic) == IMAGE_TLV_PROT_INFO_MAGIC) {
		/* Past the protected area: it_tlv_tot includes its header. */
		*area_off += sys_le16_to_cpu(info->it_tlv_tot);

		rc = read_tlv_info(fa, *area_off, info);
		if (rc != 0) {
			return rc;
		}
	}

	if (sys_le16_to_cpu(info->it_magic) != IMAGE_TLV_INFO_MAGIC) {
		return -ENOENT;
	}

	return 0;
}

/*
 * Check that the TLV area at area_off holds exactly one hash and no erased TLV, the same check as
 * mcumgr's img_mgmt_read_info(). Returns 0, -ENOENT if not, or the flash read's error.
 */
static int check_one_hash(const struct flash_area *fa, off_t area_off,
			  const struct image_tlv_info *info)
{
	struct image_tlv tlv;
	off_t tlv_off;
	off_t tlv_end;
	int hashes = 0;
	int rc;

	/* it_tlv_tot includes the area's header; the slot's end is the limit if it is broken. */
	tlv_end = MIN(area_off + (off_t)sys_le16_to_cpu(info->it_tlv_tot), (off_t)fa->fa_size);
	tlv_off = area_off + sizeof(*info);

	while (tlv_off + (off_t)sizeof(tlv) <= tlv_end) {
		rc = flash_area_read(fa, tlv_off, &tlv, sizeof(tlv));
		if (rc != 0) {
			return rc;
		}

		/* Erased flash: an upload that has not finished. */
		if (sys_le16_to_cpu(tlv.it_type) == FUZ_TLV_ERASED) {
			return -ENOENT;
		}

		if (sys_le16_to_cpu(tlv.it_type) == FUZ_TLV_SHA &&
		    sys_le16_to_cpu(tlv.it_len) == FUZ_TLV_SHA_LEN) {
			hashes++;
		}

		/* To the next TLV: past this one's type and length, then its value. */
		tlv_off += sizeof(tlv) + sys_le16_to_cpu(tlv.it_len);
	}

	if (hashes != 1) {
		return -ENOENT;
	}

	return 0;
}

/* Copy the version from the image header, in the CPU's byte order. */
static void copy_version(const struct image_header *header, struct mcuboot_img_sem_ver *version)
{
	version->major = header->ih_ver.iv_major;
	version->minor = header->ih_ver.iv_minor;
	/* major and minor are single bytes; only the wider fields have a byte order. */
	version->revision = sys_le16_to_cpu(header->ih_ver.iv_revision);
	version->build_num = sys_le32_to_cpu(header->ih_ver.iv_build_num);
}

/*
 * Read the version of the image that starts at off in fa, if the image is complete: a header, the
 * TLV area after the code and exactly one hash TLV, the same check as mcumgr's
 * img_mgmt_read_info(). A half-written upload has no TLVs yet, since they come last.
 *
 * Returns 0, -ENOENT if no complete image starts at off, or the flash read's error. version is
 * written only on success.
 */
static int read_version_at(const struct flash_area *fa, off_t off,
			   struct mcuboot_img_sem_ver *version)
{
	struct image_header header;
	struct image_tlv_info info;
	off_t area_off;
	int rc;

	rc = read_header(fa, off, &header);
	if (rc != 0) {
		return rc;
	}

	rc = find_hash_area(fa, off, &header, &area_off, &info);
	if (rc != 0) {
		return rc;
	}

	rc = check_one_hash(fa, area_off, &info);
	if (rc != 0) {
		return rc;
	}

	copy_version(&header, version);

	return 0;
}

int fuz_version_cmp(const struct mcuboot_img_sem_ver *a, const struct mcuboot_img_sem_ver *b)
{
	if (a->major != b->major) {
		return (a->major < b->major) ? -1 : 1;
	}
	if (a->minor != b->minor) {
		return (a->minor < b->minor) ? -1 : 1;
	}
	if (a->revision != b->revision) {
		return (a->revision < b->revision) ? -1 : 1;
	}

	return 0;
}

int fuz_read_upload_version(const uint8_t *data, size_t len, struct mcuboot_img_sem_ver *version)
{
	struct image_header header;

	if (len < sizeof(header)) {
		return -ENOENT;
	}
	memcpy(&header, data, sizeof(header));
	if (sys_le32_to_cpu(header.ih_magic) != IMAGE_MAGIC) {
		return -ENOENT;
	}

	copy_version(&header, version);

	return 0;
}

bool fuz_is_downgrade(const struct mcuboot_img_sem_ver *version)
{
	struct mcuboot_img_sem_ver running;

	if (fuz_get_running_version(&running) != 0) {
		return false;
	}

	return fuz_version_cmp(version, &running) < 0;
}

int fuz_read_secondary_version(const struct flash_area *fa, off_t start,
			       struct mcuboot_img_sem_ver *version)
{
	int rc = read_version_at(fa, start, version);

	/* After a confirmed swap, the previous image is at the start, where Zephyr doesn't look. */
	if (rc == -ENOENT && start != 0) {
		rc = read_version_at(fa, 0, version);
	}

	return rc;
}

int fuz_read_mcumgr_secondary_version(const struct flash_area *fa, off_t start,
				      struct mcuboot_img_sem_ver *version)
{
	return read_version_at(fa, start, version);
}

int fuz_find_protected_tlv(const struct flash_area *fa, off_t off, uint16_t type, off_t *value_off,
			   uint16_t *len)
{
	struct image_header header;
	struct image_tlv_info info;
	struct image_tlv tlv;
	off_t area_off;
	off_t tlv_off;
	off_t tlv_end;
	uint16_t prot_size;
	int rc;

	rc = read_header(fa, off, &header);
	if (rc != 0) {
		return rc;
	}

	/* The hash and the signature cover the protected area as far as the header says. */
	prot_size = sys_le16_to_cpu(header.ih_protect_tlv_size);
	if (prot_size == 0U) {
		return -ENODATA;
	}

	/* A broken header whose code ends past the slot: no TLV area at all. */
	rc = find_tlv_areas(fa, off, &header, &area_off);
	if (rc != 0) {
		return -ENODATA;
	}

	rc = read_tlv_info(fa, area_off, &info);
	if (rc == -ENOENT) {
		return -ENODATA;
	}
	if (rc != 0) {
		return rc;
	}

	if (sys_le16_to_cpu(info.it_magic) != IMAGE_TLV_PROT_INFO_MAGIC) {
		return -ENODATA;
	}

	tlv_end = MIN(area_off + (off_t)prot_size, (off_t)fa->fa_size);
	tlv_off = area_off + sizeof(info);

	/* Go through the TLVs one at a time. */
	while (tlv_off + (off_t)sizeof(tlv) <= tlv_end) {
		rc = flash_area_read(fa, tlv_off, &tlv, sizeof(tlv));
		if (rc != 0) {
			return rc;
		}

		if (sys_le16_to_cpu(tlv.it_type) == type) {
			/* The value must be inside the protected area too. */
			if (tlv_off + (off_t)sizeof(tlv) + sys_le16_to_cpu(tlv.it_len) > tlv_end) {
				return -ENODATA;
			}

			*value_off = tlv_off + sizeof(tlv);
			*len = sys_le16_to_cpu(tlv.it_len);
			return 0;
		}

		tlv_off += sizeof(tlv) + sys_le16_to_cpu(tlv.it_len);
	}

	return -ENODATA;
}

/* Open slot 1 and read its image's version, either way fuz looks or only where mcumgr looks. */
static int get_secondary_version(struct mcuboot_img_sem_ver *version, bool as_mcumgr)
{
	const struct flash_area *fa;
	off_t start;
	int rc;

	if (version == NULL) {
		return -EINVAL;
	}

	rc = flash_area_open(FUZ_SLOT1_ID, &fa);
	if (rc != 0) {
		LOG_ERR("Could not open slot 1: %d", rc);
		return rc;
	}

	/*
	 * Where Zephyr places the image: with swap using offset, one sector in before a swap and at
	 * the start while the previous image waits to be swapped back; elsewhere at the start.
	 */
	start = (off_t)boot_get_image_start_offset(FUZ_SLOT1_ID);
	if (as_mcumgr) {
		rc = fuz_read_mcumgr_secondary_version(fa, start, version);
	} else {
		rc = fuz_read_secondary_version(fa, start, version);
	}

	flash_area_close(fa);

	if (rc != 0 && rc != -ENOENT) {
		LOG_ERR("Could not read slot 1: %d", rc);
	}

	return rc;
}

int fuz_get_secondary_version(struct mcuboot_img_sem_ver *version)
{
	return get_secondary_version(version, false);
}

int fuz_get_mcumgr_secondary_version(struct mcuboot_img_sem_ver *version)
{
	return get_secondary_version(version, true);
}

int fuz_is_secondary_pending(void)
{
	int swap_type = mcuboot_swap_type();

	switch (swap_type) {
	case BOOT_SWAP_TYPE_TEST:
	case BOOT_SWAP_TYPE_PERM:
		return 1;
	case BOOT_SWAP_TYPE_NONE:
	/*
	 * The previous image comes back, nothing new waits: smpmgr image state-read does not
	 * show slot 1 as pending either.
	 */
	case BOOT_SWAP_TYPE_REVERT:
		return 0;
	case BOOT_SWAP_TYPE_FAIL:
		LOG_ERR("MCUboot says that the image to start is not valid");
		return -EIO;
	/* 0xff, not an errno: a trailer could not be read. */
	case BOOT_SWAP_TYPE_PANIC:
	default:
		LOG_ERR("Could not read MCUboot's swap state: %d", swap_type);
		return -EIO;
	}
}
