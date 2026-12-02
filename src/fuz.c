/**
 * @file The fuz module's implementation.
 */
#include <errno.h>
#include <stdbool.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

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

/* The flash area of slot 1. */
#define FUZ_SLOT1_ID PARTITION_ID(slot1_partition)

LOG_MODULE_REGISTER(fuz, CONFIG_FUZ_LOG_LEVEL);

/* CONFIG_FUZ_CONFIRM_TIMEOUT_MS does not exist with CONFIG_FUZ_CONFIRM_AT_BOOT. */
#if defined(CONFIG_FUZ_CONFIRM_TIMEOUT_MS) && (CONFIG_FUZ_CONFIRM_TIMEOUT_MS > 0)
#define FUZ_HAS_CONFIRM_TIMEOUT 1
#endif

/* The client must not confirm slot 1 before it has run (see docs/decisions.md and Kconfig). */
BUILD_ASSERT(
	!IS_ENABLED(CONFIG_MCUMGR_GRP_IMG_ALLOW_CONFIRM_NON_ACTIVE_SLOT),
	"fuz: CONFIG_MCUMGR_GRP_IMG_ALLOW_CONFIRM_NON_ACTIVE_SLOT must be n, so that the client "
	"cannot confirm an update before it has run");

/* The product's write function and its pointer, from fuz_init(); NULL until then. */
static fuz_write_fn fuz_write;
static void *fuz_user;

int fuz_init(fuz_write_fn write, void *user)
{
	if (write == NULL) {
		return -EINVAL;
	}

	if (fuz_write != NULL) {
		return -EALREADY;
	}

	/* fuz_write last: it tells whether fuz_init() has been called. */
	fuz_user = user;
	fuz_write = write;

	return 0;
}

bool fuz_is_initialized(void)
{
	return fuz_write != NULL;
}

int fuz_write_out(const uint8_t *data, size_t len)
{
	if (!fuz_is_initialized()) {
		return -EPERM;
	}

	return fuz_write(data, len, fuz_user);
}

#if !defined(CONFIG_FUZ_SMP)

/* With CONFIG_FUZ_SMP, smp.c has the real one. */
int fuz_receive_smp_frame(const uint8_t *data, size_t len)
{
	ARG_UNUSED(data);
	ARG_UNUSED(len);

	return -ENOTSUP;
}

#endif /* !CONFIG_FUZ_SMP */

bool fuz_is_restart_requested(void)
{
	/* Not implemented yet: nothing receives SMP, so no client can request a restart. */
	return false;
}

int fuz_set_ready_for_restart(void)
{
	/* Not implemented yet: no restart can have been requested. */
	return -ENOENT;
}

bool fuz_is_confirmed(void)
{
	return boot_is_img_confirmed();
}

/* Returns 0, -EALREADY, or -EIO if the confirmation could not be written. */
static int confirm_running_image(void)
{
	int rc;

	if (fuz_is_confirmed()) {
		return -EALREADY;
	}

	rc = boot_write_img_confirmed();
	if (rc != 0) {
		/*
		 * Not passed on: Zephyr documents a negative errno, but it can be one of MCUboot's
		 * own codes, which are positive (BOOT_EFLASH is 1), or -1, the same as -EPERM.
		 */
		LOG_ERR("Could not confirm the running image: %d", rc);
		return -EIO;
	}

	LOG_INF("Running image confirmed");

	return 0;
}

#if defined(CONFIG_FUZ_CONFIRM_AT_BOOT)

static int fuz_confirm_at_boot(void)
{
	int rc = confirm_running_image();

	return (rc == -EALREADY) ? 0 : rc;
}

SYS_INIT(fuz_confirm_at_boot, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* CONFIG_FUZ_CONFIRM_AT_BOOT */

#if defined(FUZ_HAS_CONFIRM_TIMEOUT)

static void fuz_confirm_timeout_expired(struct k_work *work)
{
	ARG_UNUSED(work);

	/* The product or the client confirmed in time. */
	if (fuz_is_confirmed()) {
		return;
	}

	LOG_WRN("Running image not confirmed within %d ms", CONFIG_FUZ_CONFIRM_TIMEOUT_MS);
	(void)fuz_revert();
}

static K_WORK_DELAYABLE_DEFINE(fuz_confirm_timeout, fuz_confirm_timeout_expired);

static int fuz_start_confirm_timeout(void)
{
	if (fuz_is_confirmed()) {
		return 0;
	}

	(void)k_work_schedule(&fuz_confirm_timeout, K_MSEC(CONFIG_FUZ_CONFIRM_TIMEOUT_MS));
	LOG_INF("Running image not confirmed: restarting in %d ms unless it is",
		CONFIG_FUZ_CONFIRM_TIMEOUT_MS);

	return 0;
}

SYS_INIT(fuz_start_confirm_timeout, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* FUZ_HAS_CONFIRM_TIMEOUT */

int fuz_confirm(void)
{
	int rc;

	if (IS_ENABLED(CONFIG_FUZ_CONFIRM_BY_CLIENT)) {
		return -EPERM;
	}

	/*
	 * With CONFIG_FUZ_CONFIRM_AT_BOOT, fuz_confirm_at_boot() has confirmed already, so this
	 * returns -EALREADY; if that write failed, this tries again.
	 */
	rc = confirm_running_image();
	if (rc != 0) {
		return rc;
	}

#if defined(FUZ_HAS_CONFIRM_TIMEOUT)
	/* Only after a successful write, so that MCUboot still goes back if the write failed. */
	(void)k_work_cancel_delayable(&fuz_confirm_timeout);
#endif

	return 0;
}

int fuz_revert(void)
{
	struct mcuboot_img_header header;
	int swap_type;
	int rc;

	if (fuz_is_confirmed()) {
		return -EALREADY;
	}

	/*
	 * Not confirmed is not enough: an image flashed with imgtool's --pad, or a trailer that
	 * could not be read, is not confirmed either, and a restart would start the same image
	 * again.
	 */
	swap_type = mcuboot_swap_type();

	switch (swap_type) {
	case BOOT_SWAP_TYPE_REVERT:
	/* The client has marked the image in slot 1, so MCUboot starts that one instead. */
	case BOOT_SWAP_TYPE_TEST:
	case BOOT_SWAP_TYPE_PERM:
		break;
	case BOOT_SWAP_TYPE_NONE:
		LOG_ERR("Cannot revert: MCUboot has no image to go back to");
		return -ENOENT;
	case BOOT_SWAP_TYPE_FAIL:
		LOG_ERR("Cannot revert: MCUboot says that the image to start is not valid");
		return -EIO;
	case BOOT_SWAP_TYPE_PANIC:
	default:
		LOG_ERR("Cannot revert: could not read MCUboot's swap state: %d", swap_type);
		return -EIO;
	}

	/*
	 * The swap type comes from the trailers and says nothing about the image. If slot 1 has
	 * been erased, MCUboot would start this image again, still not confirmed. The header is
	 * enough: MCUboot erases an image that it finds broken, so there is at most one restart too
	 * many.
	 */
	rc = boot_read_bank_header(FUZ_SLOT1_ID, &header, sizeof(header));
	if (rc != 0) {
		LOG_ERR("Cannot revert: no image header in slot 1: %d", rc);
		return -ENOENT;
	}

	LOG_INF("Restarting without confirming, MCUboot starts the image in slot 1");
	/* Deferred logging would lose the line above at the restart: write it out now. */
	LOG_PANIC();

	/* Never returns (FUNC_NORETURN): the board restarts, or hangs if it cannot. */
	sys_reboot(SYS_REBOOT_WARM);
}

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

/* Check that len bytes at off fit in the slot. */
static inline bool fits_in_slot(const struct flash_area *fa, off_t off, size_t len)
{
	return off + (off_t)len <= (off_t)fa->fa_size;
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

	/* The TLV areas follow the header and the code. */
	*area_off =
		off + sys_le16_to_cpu(header->ih_hdr_size) + sys_le32_to_cpu(header->ih_img_size);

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

int fuz_get_secondary_version(struct mcuboot_img_sem_ver *version)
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
	rc = fuz_read_secondary_version(fa, start, version);

	flash_area_close(fa);

	if (rc != 0 && rc != -ENOENT) {
		LOG_ERR("Could not read slot 1: %d", rc);
	}

	return rc;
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
