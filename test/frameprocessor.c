// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include <munit.h>
#include <chiaki/frameprocessor.h>
#include <chiaki/session.h>
#include <chiaki/time.h>

static MunitResult test_video_windows(const MunitParameter params[], void *user)
{
	(void)params;
	(void)user;
	ChiakiVideoStats stats;
	chiaki_video_stats_reset(&stats);
	chiaki_video_stats_sample(&stats, 9000000);
	munit_assert_false(stats.snapshot.valid);
	chiaki_video_stats_add(&stats, 30, 1000000, 10000000);
	chiaki_video_stats_sample(&stats, 10999999);
	munit_assert_false(stats.snapshot.valid);
	// Actual two-second window, independent of requested FPS and polling cadence.
	chiaki_video_stats_sample(&stats, 12000000);
	munit_assert_true(stats.snapshot.valid);
	munit_assert_double(stats.snapshot.completed_bitrate_bps, ==, 4000000.0);
	munit_assert_double(stats.snapshot.completed_fps, ==, 15.0);
	munit_assert_uint64(stats.snapshot.elapsed_us, ==, 2000000);
	munit_assert_uint64(stats.snapshot.bytes, ==, 1000000);
	munit_assert_uint64(stats.snapshot.frames, ==, 30);
	munit_assert_uint64(stats.snapshot.last_sample_us, ==, 12000000);
	chiaki_video_stats_sample(&stats, 12000000);
	chiaki_video_stats_sample(&stats, 11999999);
	munit_assert_double(stats.snapshot.completed_fps, ==, 15.0);
	// Silence must replace the prior nonzero measurement.
	chiaki_video_stats_sample(&stats, 13000000);
	munit_assert_true(stats.snapshot.valid);
	munit_assert_double(stats.snapshot.completed_bitrate_bps, ==, 0.0);
	munit_assert_double(stats.snapshot.completed_fps, ==, 0.0);
	munit_assert_uint64(stats.snapshot.frames, ==, 0);
	// The frame at the window boundary belongs to the new window.
	chiaki_video_stats_add(&stats, 1, 100, 14000000);
	munit_assert_uint64(stats.snapshot.frames, ==, 0);
	chiaki_video_stats_sample(&stats, 15000000);
	munit_assert_double(stats.snapshot.completed_bitrate_bps, ==, 800.0);
	munit_assert_double(stats.snapshot.completed_fps, ==, 1.0);
	chiaki_video_stats_reset(&stats);
	munit_assert_false(stats.snapshot.valid);
	munit_assert_false(stats.started);
	return MUNIT_OK;
}

static MunitResult test_completed_frames(const MunitParameter params[], void *user)
{
	(void)params;
	(void)user;
	ChiakiFrameProcessor processor;
	chiaki_frame_processor_init(&processor, NULL);
	uint8_t data[] = { 0, 0, 0x12, 0x34, 0x56 };
	ChiakiTakionAVPacket packet = { 0 };
	packet.is_video = true;
	packet.units_in_frame_total = 1;
	packet.data = data;
	packet.data_size = sizeof(data);
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	uint8_t *frame;
	size_t frame_size;
	munit_assert_int(chiaki_frame_processor_flush(&processor, &frame, &frame_size), ==, CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_SUCCESS);
	munit_assert_uint64(processor.completed_stats.frames, ==, 1);
	munit_assert_uint64(processor.completed_stats.bytes, ==, 3);
	// Resetting the compatibility estimate must not reset completion counters.
	chiaki_stream_stats_reset(&processor.stream_stats);
	munit_assert_uint64(processor.completed_stats.bytes, ==, 3);
	// Missing source units cannot count as a complete frame.
	packet.units_in_frame_total = 3;
	packet.units_in_frame_fec = 1;
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_frame_processor_flush(&processor, &frame, &frame_size), ==, CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_FAILED);
	munit_assert_uint64(processor.completed_stats.frames, ==, 1);
	munit_assert_uint64(processor.completed_stats.bytes, ==, 3);
	chiaki_frame_processor_fini(&processor);
	return MUNIT_OK;
}

static MunitResult test_video_snapshot(const MunitParameter params[], void *user)
{
	(void)params;
	(void)user;
	ChiakiSession session = { 0 };
	ChiakiStreamConnection connection = { 0 };
	munit_assert_int(chiaki_stream_connection_init(&connection, &session, 0.0), ==, CHIAKI_ERR_SUCCESS);
	ChiakiVideoStatsSnapshot snapshot;
	// Data callbacks may already hold state_mutex; snapshots must not acquire it.
	munit_assert_int(chiaki_mutex_lock(&connection.state_mutex), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_stream_connection_get_video_stats(&connection, &snapshot), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_false(snapshot.valid);
	munit_assert_false(snapshot.target_bitrate_valid);
	munit_assert_int(chiaki_mutex_lock(&connection.video_stats_mutex), ==, CHIAKI_ERR_SUCCESS);
	uint64_t now_us = chiaki_time_now_monotonic_us();
	chiaki_video_stats_add(&connection.video_stats, 25, 500000, now_us - 2000000);
	connection.video_stats.snapshot.target_bitrate_valid = true;
	connection.video_stats.snapshot.target_bitrate_bps = 15000000;
	connection.video_stats.snapshot.target_bitrate_last_sample_us = now_us;
	munit_assert_int(chiaki_mutex_unlock(&connection.video_stats_mutex), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_stream_connection_get_video_stats(&connection, &snapshot), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_true(snapshot.valid);
	munit_assert_uint64(snapshot.frames, ==, 25);
	munit_assert_double(snapshot.completed_fps, >, 0.0);
	munit_assert_double(snapshot.completed_fps, <=, 12.5);
	munit_assert_true(snapshot.target_bitrate_valid);
	munit_assert_uint32(snapshot.target_bitrate_bps, ==, 15000000);
	munit_assert_uint64(snapshot.target_bitrate_last_sample_us, ==, now_us);
	munit_assert_int(chiaki_mutex_unlock(&connection.state_mutex), ==, CHIAKI_ERR_SUCCESS);
	chiaki_stream_connection_fini(&connection);
	return MUNIT_OK;
}

MunitTest tests_frameprocessor[] = {
	{ "/video_snapshot", test_video_snapshot, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/video_windows", test_video_windows, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/completed_frames", test_completed_frames, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};
