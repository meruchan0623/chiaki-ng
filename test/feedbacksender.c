// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>
#include "test_log.h"

// Compile the sender with a deterministic clock and transport. Exercise the real
// queue and worker loop without a console, UDP timing, or scheduler-dependent sleeps.
#define chiaki_feedback_sender_init test_feedback_sender_init
#define chiaki_feedback_sender_fini test_feedback_sender_fini
#define chiaki_feedback_sender_set_controller_state test_feedback_sender_set_controller_state
#define chiaki_feedback_sender_get_stats test_feedback_sender_get_stats
#define chiaki_takion_send_feedback_state test_send_feedback_state
#define chiaki_takion_send_feedback_history test_send_feedback_history
#define chiaki_time_now_monotonic_us test_feedback_now_us
#define chiaki_thread_create test_feedback_thread_create
#define chiaki_thread_join test_feedback_thread_join
#define chiaki_thread_set_name test_feedback_thread_set_name
#include "../lib/src/feedbacksender.c"

static uint64_t now_us;
static ChiakiFeedbackSender *active_sender;
static unsigned sends_remaining;
static ChiakiErrorCode send_result;

uint64_t test_feedback_now_us(void) { return now_us; }
ChiakiErrorCode test_feedback_thread_create(ChiakiThread *thread, ChiakiThreadFunc func, void *arg) { return CHIAKI_ERR_SUCCESS; }
ChiakiErrorCode test_feedback_thread_join(ChiakiThread *thread, void **ret) { return CHIAKI_ERR_SUCCESS; }
ChiakiErrorCode test_feedback_thread_set_name(ChiakiThread *thread, const char *name) { return CHIAKI_ERR_SUCCESS; }

static ChiakiErrorCode complete_send(void)
{
	now_us += 40;
	munit_assert_uint(sends_remaining, >, 0);
	if(--sends_remaining == 0)
	{
		chiaki_mutex_lock(&active_sender->state_mutex);
		active_sender->should_stop = true;
		chiaki_mutex_unlock(&active_sender->state_mutex);
	}
	return send_result;
}

ChiakiErrorCode test_send_feedback_state(ChiakiTakion *takion, ChiakiSeqNum16 seq_num, ChiakiFeedbackState *state)
{
	return complete_send();
}

ChiakiErrorCode test_send_feedback_history(ChiakiTakion *takion, ChiakiSeqNum16 seq_num, uint8_t event_count, uint8_t *buf, size_t size)
{
	return complete_send();
}

static void init_sender(ChiakiFeedbackSender *sender, ChiakiTakion *takion)
{
	memset(sender, 0xa5, sizeof(*sender)); // init must establish zero statistics itself
	memset(takion, 0, sizeof(*takion));
	takion->log = get_test_log();
	now_us = 1000;
	send_result = CHIAKI_ERR_SUCCESS;
	active_sender = sender;
	munit_assert_int(test_feedback_sender_init(sender, takion), ==, CHIAKI_ERR_SUCCESS);
	ChiakiFeedbackSenderStats stats;
	munit_assert_int(test_feedback_sender_get_stats(sender, &stats), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_uint64(stats.state.count, ==, 0);
	munit_assert_uint64(stats.history.count, ==, 0);
	munit_assert_double(stats.state.average_us, ==, 0.0);
}

static void run_sender(ChiakiFeedbackSender *sender, unsigned sends)
{
	sender->should_stop = false;
	sends_remaining = sends;
	feedback_sender_thread_func(sender);
	munit_assert_uint(sends_remaining, ==, 0);
}

static MunitResult test_input_packets(const MunitParameter params[], void *user)
{
	ChiakiFeedbackSender sender;
	ChiakiTakion takion;
	init_sender(&sender, &takion);
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);
	state.left_x = 100;
	state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
	munit_assert_int(test_feedback_sender_set_controller_state(&sender, &state), ==, CHIAKI_ERR_SUCCESS);
	// Equal updates must not move the source timestamp or enqueue another event.
	now_us += 100;
	munit_assert_int(test_feedback_sender_set_controller_state(&sender, &state), ==, CHIAKI_ERR_SUCCESS);
	run_sender(&sender, 2);
	ChiakiFeedbackSenderStats stats;
	test_feedback_sender_get_stats(&sender, &stats);
	munit_assert_uint64(stats.state.count, ==, 1);
	munit_assert_uint64(stats.state.last_us, ==, 140);
	munit_assert_uint64(stats.state.last_sample_us, ==, 1140);
	munit_assert_uint64(stats.history.count, ==, 1);
	munit_assert_uint64(stats.history.last_us, ==, 180);
	munit_assert_double(stats.history.average_us, ==, 180.0);

	// A second analog update gives a second sample and a cumulative average.
	now_us = 2000;
	state.left_x = 200;
	test_feedback_sender_set_controller_state(&sender, &state);
	run_sender(&sender, 1);
	test_feedback_sender_get_stats(&sender, &stats);
	munit_assert_uint64(stats.state.count, ==, 2);
	munit_assert_uint64(stats.state.last_us, ==, 40);
	munit_assert_uint64(stats.state.max_us, ==, 140);
	munit_assert_double(stats.state.average_us, ==, 90.0);
	munit_assert_uint64(stats.history.count, ==, 1);
	test_feedback_sender_fini(&sender);
	return MUNIT_OK;
}

static MunitResult test_coalescing_and_history_queue(const MunitParameter params[], void *user)
{
	ChiakiFeedbackSender sender;
	ChiakiTakion takion;
	init_sender(&sender, &takion);
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);
	state.left_x = 100;
	state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
	test_feedback_sender_set_controller_state(&sender, &state);
	now_us = 1100;
	state.left_x = 200;
	state.buttons = 0;
	test_feedback_sender_set_controller_state(&sender, &state);
	run_sender(&sender, 3);
	ChiakiFeedbackSenderStats stats;
	test_feedback_sender_get_stats(&sender, &stats);
	munit_assert_uint64(stats.state.count, ==, 1);
	munit_assert_uint64(stats.state.last_us, ==, 40); // latest analog update
	munit_assert_uint64(stats.history.count, ==, 2); // press AND release retained
	munit_assert_uint64(stats.history.max_us, ==, 180); // first update timestamp
	munit_assert_uint64(stats.history.last_us, ==, 120); // second update timestamp
	munit_assert_double(stats.history.average_us, ==, 150.0);
	test_feedback_sender_fini(&sender);
	return MUNIT_OK;
}

static MunitResult test_failed_and_repeat_packets(const MunitParameter params[], void *user)
{
	ChiakiFeedbackSender sender;
	ChiakiTakion takion;
	init_sender(&sender, &takion);
	ChiakiControllerState state;
	chiaki_controller_state_set_idle(&state);
	state.left_x = 100;
	state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
	test_feedback_sender_set_controller_state(&sender, &state);
	send_result = CHIAKI_ERR_UNKNOWN;
	run_sender(&sender, 2);
	ChiakiFeedbackSenderStats stats;
	test_feedback_sender_get_stats(&sender, &stats);
	munit_assert_uint64(stats.state.count, ==, 0);
	munit_assert_uint64(stats.history.count, ==, 0);
	// A due history tail repeat must not be counted as a new input sample.
	send_result = CHIAKI_ERR_SUCCESS;
	now_us += 20000;
	run_sender(&sender, 1);
	test_feedback_sender_get_stats(&sender, &stats);
	munit_assert_uint64(stats.history.count, ==, 0);
	test_feedback_sender_fini(&sender);
	return MUNIT_OK;
}

MunitTest tests_feedback_sender[] = {
	{ "/input_packets", test_input_packets, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/coalescing_and_history_queue", test_coalescing_and_history_queue, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/failed_and_repeat_packets", test_failed_and_repeat_packets, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};
