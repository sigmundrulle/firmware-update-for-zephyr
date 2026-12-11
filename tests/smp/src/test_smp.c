/* SPDX-License-Identifier: MIT */
/**
 * @file
 * @brief Ztest: SMP frames in with fuz_receive_smp_frame(), and mcumgr's responses out with the
 * function given to fuz_init().
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt_defines.h>
#include <zephyr/mgmt/mcumgr/smp/smp.h>
#include <zephyr/mgmt/mcumgr/transport/serial.h>
#include <zephyr/net_buf.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include "client.h"
#include "fuz/fuz.h"

/* One frame, two frames and three frames as requests; their responses need as many. */
#define SHORT_TEXT "a text for one frame, 32 letters"
#define MEDIUM_TEXT                                                                                \
	"a text that needs two frames: more than 69 letters, since base64 makes four of every "    \
	"three bytes, and a frame holds 124 of them"
#define LONG_TEXT MEDIUM_TEXT ", and then some more, so that it needs three frames"

/* How long to wait for a response, and how long to see that none comes (simulated time). */
#define RESPONSE_TIMEOUT K_MSEC(1000)
#define SILENCE          K_MSEC(50)

/* What the product's write function has been given since the test started. */
static struct {
	uint8_t data[1024];
	size_t len;
	size_t frame_len[8];
	size_t count;
	k_tid_t thread;
	void *user;
	int rc;
} written;

/* Given once for each write. */
static K_SEM_DEFINE(write_sem, 0, K_SEM_MAX_LIMIT);

/* Its address is the pointer given to fuz_init(). */
static int user_marker;

/* From suite_setup(), checked in test_refuses_before_init. */
static int rc_before_init;
static int rc_init;

static int write_frame(const uint8_t *data, size_t len, void *user)
{
	if ((written.count < ARRAY_SIZE(written.frame_len)) &&
	    (written.len + len <= sizeof(written.data))) {
		memcpy(&written.data[written.len], data, len);
		written.len += len;
		written.frame_len[written.count] = len;
	}

	written.count++;
	written.thread = k_current_get();
	written.user = user;
	k_sem_give(&write_sem);

	return written.rc;
}

/* fuz_init() succeeds once per program, so what comes before it is tried here, not in a test. */
static void *suite_setup(void)
{
	struct client_request request;

	client_make_echo(&request, 0, SHORT_TEXT);
	rc_before_init = fuz_receive_smp_frame(request.frame[0], request.len[0]);
	rc_init = fuz_init(write_frame, &user_marker);

	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	memset(&written, 0, sizeof(written));
	k_sem_reset(&write_sem);
}

ZTEST_SUITE(fuz_smp, NULL, suite_setup, before, NULL, NULL);

static void send_frames(const struct client_request *request)
{
	for (size_t i = 0; i < request->count; i++) {
		zassert_ok(fuz_receive_smp_frame(request->frame[i], request->len[i]));
	}
}

static void expect_silence(void)
{
	zassert_equal(k_sem_take(&write_sem, SILENCE), -EAGAIN, "nothing more is written");
}

/* Wait for a response of count frames, and check what it says. */
static void expect_echo(size_t count, uint8_t seq, const char *text)
{
	struct client_response response;

	for (size_t i = 0; i < count; i++) {
		zassert_ok(k_sem_take(&write_sem, RESPONSE_TIMEOUT), "frame %zu is written", i);
	}
	expect_silence();

	zassert_true(client_read_echo(written.data, written.len, &response));
	zassert_equal(response.seq, seq);
	zassert_str_equal(response.text, text);

	before(NULL);
}

/* A request that works: what came before it has left nothing behind. */
static void expect_still_working(void)
{
	struct client_request request;

	before(NULL);
	client_make_echo(&request, 99, SHORT_TEXT);
	send_frames(&request);
	expect_echo(1, 99, SHORT_TEXT);
}

ZTEST(fuz_smp, test_refuses_before_init)
{
	zassert_equal(rc_before_init, -EPERM);
	zassert_ok(rc_init);
}

ZTEST(fuz_smp, test_refuses_invalid_arguments)
{
	uint8_t frame[129] = {MCUMGR_SERIAL_HDR_PKT_1, MCUMGR_SERIAL_HDR_PKT_2};

	zassert_equal(fuz_receive_smp_frame(NULL, 2), -EINVAL);
	zassert_equal(fuz_receive_smp_frame(frame, 0), -EINVAL);
	zassert_equal(fuz_receive_smp_frame(frame, 1), -EINVAL, "no room for the start bytes");
	zassert_equal(fuz_receive_smp_frame(frame, sizeof(frame)), -EINVAL, "too long");

	expect_still_working();
}

ZTEST(fuz_smp, test_refuses_text)
{
	const char text[] = "on\r\n";

	zassert_equal(fuz_receive_smp_frame((const uint8_t *)text, strlen(text)), -EINVAL);
	expect_silence();
}

ZTEST(fuz_smp, test_mcumgr_options_from_fuz)
{
	/* Not in prj.conf: CONFIG_FUZ implies them. The image group and progressive erase need
	 * MCUboot's image manager, which native_sim does not have, so imply leaves them off here.
	 */
	zassert_true(IS_ENABLED(CONFIG_MCUMGR_GRP_OS));
	zassert_true(IS_ENABLED(CONFIG_MCUMGR_GRP_OS_MCUMGR_PARAMS));
}

ZTEST(fuz_smp, test_echo)
{
	struct client_request request;

	client_make_echo(&request, 7, SHORT_TEXT);
	zassert_equal(request.count, 1);
	send_frames(&request);

	zassert_ok(k_sem_take(&write_sem, RESPONSE_TIMEOUT));
	zassert_equal(written.count, 1, "the frame in one write");
	zassert_equal_ptr(written.user, &user_marker);
	zassert_not_equal(written.thread, k_current_get(), "written from mcumgr's thread");
	k_sem_give(&write_sem);

	expect_echo(1, 7, SHORT_TEXT);
}

ZTEST(fuz_smp, test_newline_is_optional)
{
	struct client_request request;

	client_make_echo(&request, 1, SHORT_TEXT);
	zassert_ok(fuz_receive_smp_frame(request.frame[0], request.len[0] - 1));
	expect_echo(1, 1, SHORT_TEXT);

	zassert_ok(fuz_receive_smp_frame(request.frame[0], request.len[0]));
	expect_echo(1, 1, SHORT_TEXT);
}

/*
 * native_sim reads a uint16_t at an odd address without a fault, so this only checks that the frame
 * arrives whole; the fault is on Cortex-M0+.
 */
ZTEST(fuz_smp, test_odd_address)
{
	struct client_request request;
	uint8_t buffer[130] __aligned(2);

	client_make_echo(&request, 2, SHORT_TEXT);
	memcpy(&buffer[1], request.frame[0], request.len[0]);

	zassert_ok(fuz_receive_smp_frame(&buffer[1], request.len[0]));
	expect_echo(1, 2, SHORT_TEXT);
}

ZTEST(fuz_smp, test_two_fragments)
{
	struct client_request request;

	client_make_echo(&request, 3, MEDIUM_TEXT);
	zassert_equal(request.count, 2);

	zassert_ok(fuz_receive_smp_frame(request.frame[0], request.len[0]));
	expect_silence();

	zassert_ok(fuz_receive_smp_frame(request.frame[1], request.len[1]));
	expect_echo(2, 3, MEDIUM_TEXT);
}

ZTEST(fuz_smp, test_new_packet_replaces_a_half_one)
{
	struct client_request half;
	struct client_request whole;

	client_make_echo(&half, 4, MEDIUM_TEXT);
	client_make_echo(&whole, 5, SHORT_TEXT);

	zassert_ok(fuz_receive_smp_frame(half.frame[0], half.len[0]));
	send_frames(&whole);
	expect_echo(1, 5, SHORT_TEXT);
}

ZTEST(fuz_smp, test_long_response)
{
	struct client_request request;
	size_t start = 0;

	client_make_echo(&request, 6, LONG_TEXT);
	zassert_equal(request.count, 3);
	send_frames(&request);

	for (size_t i = 0; i < 3; i++) {
		zassert_ok(k_sem_take(&write_sem, RESPONSE_TIMEOUT));
	}
	zassert_equal(written.count, 3, "one write for each frame");

	for (size_t i = 0; i < 3; i++) {
		size_t len = written.frame_len[i];
		uint16_t expected = (i == 0) ? MCUMGR_SERIAL_HDR_PKT : MCUMGR_SERIAL_HDR_FRAG;

		zassert_between_inclusive(len, 4, MCUMGR_SERIAL_MAX_FRAME);
		zassert_equal(sys_get_be16(&written.data[start]), expected);
		zassert_equal(written.data[start + len - 1], '\n');
		start += len;
		k_sem_give(&write_sem);
	}

	expect_echo(3, 6, LONG_TEXT);
}

ZTEST(fuz_smp, test_broken_frame_is_dropped)
{
	struct client_request request;

	client_make_echo(&request, 8, SHORT_TEXT);
	/* Another base64 character, in the text: the checksum is wrong. */
	request.frame[0][30] = (request.frame[0][30] == 'A') ? 'B' : 'A';

	zassert_ok(fuz_receive_smp_frame(request.frame[0], request.len[0]));
	expect_silence();

	expect_still_working();
}

ZTEST(fuz_smp, test_continuation_without_start_is_dropped)
{
	struct client_request request;

	client_make_echo(&request, 9, SHORT_TEXT);
	sys_put_be16(MCUMGR_SERIAL_HDR_FRAG, request.frame[0]);

	zassert_ok(fuz_receive_smp_frame(request.frame[0], request.len[0]));
	expect_silence();

	expect_still_working();
}

ZTEST(fuz_smp, test_no_buffers)
{
	struct net_buf *taken[CONFIG_MCUMGR_TRANSPORT_NETBUF_COUNT + 1];
	struct client_request request;
	size_t count = 0;

	client_make_echo(&request, 10, SHORT_TEXT);

	do {
		taken[count] = smp_packet_alloc();
	} while ((taken[count] != NULL) && (++count < ARRAY_SIZE(taken)));
	zassert_equal(count, CONFIG_MCUMGR_TRANSPORT_NETBUF_COUNT,
		      "fuz holds no buffer between packets");

	zassert_equal(fuz_receive_smp_frame(request.frame[0], request.len[0]), -ENOMEM);

	while (count > 0) {
		smp_packet_free(taken[--count]);
	}
	expect_silence();

	expect_still_working();
}

ZTEST(fuz_smp, test_write_error)
{
	struct client_request request;

	written.rc = -EIO;
	client_make_echo(&request, 11, LONG_TEXT);
	send_frames(&request);

	zassert_ok(k_sem_take(&write_sem, RESPONSE_TIMEOUT));
	expect_silence();
	zassert_equal(written.count, 1, "neither the rest of the response nor an error response");

	expect_still_working();
}

/*
 * The restart handshake: os reset waits for the product. The test's thread is the product, mcumgr's
 * thread waits in fuz's reset hook. An accepted reset would restart after
 * CONFIG_MCUMGR_GRP_OS_RESET_MS, which is longer than the tests take.
 */

/* Wait until fuz reports the client's request, as the product's main loop would see it. */
static void wait_for_request(void)
{
	for (int i = 0; (i < 100) && !fuz_is_restart_requested(); i++) {
		k_sleep(K_MSEC(1));
	}
	zassert_true(fuz_is_restart_requested(), "the os reset reached the product");
}

/* Wait for one os reset response, and return its rc. */
static int expect_reset_response(uint8_t seq)
{
	uint8_t response_seq = 0;
	int rc = -1;

	zassert_ok(k_sem_take(&write_sem, K_MSEC(CONFIG_FUZ_RESET_READY_TIMEOUT_MS + 1000)));
	expect_silence();
	zassert_true(client_read_rc(written.data, written.len, &response_seq, &rc));
	zassert_equal(response_seq, seq);
	before(NULL);

	return rc;
}

static void send_reset(uint8_t seq, bool force)
{
	struct client_request request;

	client_make_reset(&request, seq, force);
	send_frames(&request);
}

ZTEST(fuz_smp, test_restart_not_requested)
{
	zassert_false(fuz_is_restart_requested());
	zassert_equal(fuz_set_ready_for_restart(), -ENOENT, "nothing to be ready for");
}

ZTEST(fuz_smp, test_restart_waits_for_the_product)
{
	send_reset(20, false);
	wait_for_request();
	expect_silence();

	zassert_ok(fuz_set_ready_for_restart());
	zassert_false(fuz_is_restart_requested(), "false again once ready");
	zassert_equal(expect_reset_response(20), 0, "the restart goes ahead");

	expect_still_working();
}

ZTEST(fuz_smp, test_restart_busy_when_the_product_is_not_ready)
{
	send_reset(21, false);
	wait_for_request();

	zassert_equal(expect_reset_response(21), MGMT_ERR_EBUSY);
	zassert_false(fuz_is_restart_requested(), "false again after the time limit");
	zassert_equal(fuz_set_ready_for_restart(), -ENOENT, "too late");

	expect_still_working();
}

ZTEST(fuz_smp, test_restart_ignores_force)
{
	send_reset(22, true);
	wait_for_request();
	expect_silence();

	zassert_ok(fuz_set_ready_for_restart());
	zassert_equal(expect_reset_response(22), 0);
}

ZTEST(fuz_smp, test_restart_ready_is_not_kept_for_the_next_request)
{
	/* Ready before any request, and too late for an earlier one: neither counts later. */
	zassert_equal(fuz_set_ready_for_restart(), -ENOENT);
	send_reset(23, false);
	wait_for_request();
	zassert_equal(expect_reset_response(23), MGMT_ERR_EBUSY);
	zassert_equal(fuz_set_ready_for_restart(), -ENOENT);

	send_reset(24, false);
	wait_for_request();
	expect_silence();

	zassert_ok(fuz_set_ready_for_restart());
	zassert_equal(expect_reset_response(24), 0, "a new request after busy works as the first");
}

/*
 * Image state writes: with CONFIG_FUZ_CONFIRM_BY_PRODUCT, the client's image test and image confirm
 * are rejected until the product has confirmed the running image. mcumgr's image management needs
 * MCUboot, which native_sim does not have, so a fake image group with only the state command takes
 * its place and counts the requests that reach it. boot_is_img_confirmed() is a fake too: Zephyr's
 * is built only with MCUboot.
 */

/* IMG_MGMT_ID_STATE: img_mgmt.h needs MCUboot's headers, which the test app does not have. */
#define FAKE_STATE_ID 0

DEFINE_FFF_GLOBALS;
FAKE_VALUE_FUNC(bool, boot_is_img_confirmed);

/* The image state requests that got past fuz to the image group. */
static atomic_t state_reads;
static atomic_t state_writes;

static int fake_state_read(struct smp_streamer *ctxt)
{
	ARG_UNUSED(ctxt);

	atomic_inc(&state_reads);

	return MGMT_ERR_EOK;
}

static int fake_state_write(struct smp_streamer *ctxt)
{
	ARG_UNUSED(ctxt);

	atomic_inc(&state_writes);

	return MGMT_ERR_EOK;
}

static const struct mgmt_handler fake_image_handlers[] = {
	[FAKE_STATE_ID] = {.mh_read = fake_state_read, .mh_write = fake_state_write},
};

static struct mgmt_group fake_image_group = {
	.mg_handlers = fake_image_handlers,
	.mg_handlers_count = ARRAY_SIZE(fake_image_handlers),
	.mg_group_id = MGMT_GROUP_ID_IMAGE,
};

/* Send an image state request while the running image is confirmed or not; returns the rc. */
static int image_state(uint8_t seq, bool write, bool confirmed)
{
	static bool registered;
	struct client_request request;
	uint8_t response_seq = 0;
	int rc = -1;

	if (!registered) {
		mgmt_register_group(&fake_image_group);
		registered = true;
	}

	RESET_FAKE(boot_is_img_confirmed);
	boot_is_img_confirmed_fake.return_val = confirmed;
	atomic_clear(&state_reads);
	atomic_clear(&state_writes);

	client_make_image_state(&request, seq, write);
	send_frames(&request);

	zassert_ok(k_sem_take(&write_sem, RESPONSE_TIMEOUT));
	expect_silence();
	zassert_true(
		client_read_image_state_rc(written.data, written.len, write, &response_seq, &rc));
	zassert_equal(response_seq, seq);
	before(NULL);

	return rc;
}

ZTEST(fuz_smp, test_image_state_write_waits_for_the_product)
{
	int rc = image_state(30, true, false);

	if (IS_ENABLED(CONFIG_FUZ_CONFIRM_BY_PRODUCT)) {
		zassert_equal(rc, MGMT_ERR_EACCESSDENIED);
		zassert_equal(atomic_get(&state_writes), 0, "stopped before the image group");
	} else {
		zassert_equal(rc, 0, "only CONFIG_FUZ_CONFIRM_BY_PRODUCT stops the client");
		zassert_equal(atomic_get(&state_writes), 1);
	}

	expect_still_working();
}

ZTEST(fuz_smp, test_image_state_write_once_confirmed)
{
	zassert_equal(image_state(31, true, true), 0);
	zassert_equal(atomic_get(&state_writes), 1, "passed on to the image group");
}

ZTEST(fuz_smp, test_image_state_read_is_not_stopped)
{
	zassert_equal(image_state(32, false, false), 0);
	zassert_equal(atomic_get(&state_reads), 1, "passed on to the image group");
}
