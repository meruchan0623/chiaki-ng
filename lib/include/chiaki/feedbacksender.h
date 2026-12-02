// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef CHIAKI_FEEDBACKSENDER_H
#define CHIAKI_FEEDBACKSENDER_H

#include "controller.h"
#include "takion.h"
#include "thread.h"
#include "common.h"

#define CHIAKI_FEEDBACK_HISTORY_PACKET_BUF_SIZE 0x300
#define CHIAKI_FEEDBACK_HISTORY_PACKET_QUEUE_SIZE 0x40

#ifdef __cplusplus
extern "C" {
#endif

/** Local input-update to successful UDP submission, in microseconds. */
typedef struct chiaki_feedback_sender_latency_stats_t
{
	uint64_t count;
	uint64_t last_us;
	uint64_t last_sample_us; // monotonic send-completion time; zero until first sample
	uint64_t max_us;
	double average_us;
} ChiakiFeedbackSenderLatencyStats;

typedef struct chiaki_feedback_sender_stats_t
{
	ChiakiFeedbackSenderLatencyStats state;
	ChiakiFeedbackSenderLatencyStats history;
} ChiakiFeedbackSenderStats;

typedef struct chiaki_feedback_sender_t
{
	ChiakiLog *log;
	ChiakiTakion *takion;
	ChiakiThread thread;

	ChiakiSeqNum16 state_seq_num;

	// Sequence number the next history event takes; a packet carries the number of its newest event
	ChiakiSeqNum16 history_seq_num;
	ChiakiFeedbackHistoryBuffer history_buf;
	uint8_t history_packets[CHIAKI_FEEDBACK_HISTORY_PACKET_QUEUE_SIZE][CHIAKI_FEEDBACK_HISTORY_PACKET_BUF_SIZE];
	uint64_t history_packet_updated_us[CHIAKI_FEEDBACK_HISTORY_PACKET_QUEUE_SIZE];
	size_t history_packet_sizes[CHIAKI_FEEDBACK_HISTORY_PACKET_QUEUE_SIZE];
	uint8_t history_packet_event_counts[CHIAKI_FEEDBACK_HISTORY_PACKET_QUEUE_SIZE];
	ChiakiSeqNum16 history_packet_seq_nums[CHIAKI_FEEDBACK_HISTORY_PACKET_QUEUE_SIZE];
	size_t history_packet_begin;
	size_t history_packet_len;
	// Last history packet sent, repeated a few times while nothing new happens (see feedbacksender.c)
	uint8_t history_last_packet[CHIAKI_FEEDBACK_HISTORY_PACKET_BUF_SIZE];
	size_t history_last_size;
	uint8_t history_last_event_count;
	ChiakiSeqNum16 history_last_seq_num;
	uint64_t history_last_sent_ms;
	unsigned int history_tail_resends;

	bool should_stop;
	ChiakiControllerState controller_state_prev;
	ChiakiControllerState controller_state_history_prev;
	ChiakiControllerState controller_state;
	bool controller_state_changed;
	bool history_dirty;
	// Protected by state_mutex, like the controller state and history queue.
	uint64_t controller_state_updated_us;
	ChiakiFeedbackSenderStats stats;
	ChiakiMutex state_mutex;
	ChiakiCond state_cond;
} ChiakiFeedbackSender;

CHIAKI_EXPORT ChiakiErrorCode chiaki_feedback_sender_init(ChiakiFeedbackSender *feedback_sender, ChiakiTakion *takion);
CHIAKI_EXPORT void chiaki_feedback_sender_fini(ChiakiFeedbackSender *feedback_sender);
CHIAKI_EXPORT ChiakiErrorCode chiaki_feedback_sender_set_controller_state(ChiakiFeedbackSender *feedback_sender, ChiakiControllerState *state);

/**
 * Thread-safe snapshot, valid after successful init and before fini begins.
 * Samples cover set_controller_state entry (including lock/queue time) through
 * successful transport send return. They do not measure console receipt or response.
 * Counts are new-input packets, not input events: state updates may be coalesced,
 * and one update may generate several history packets. Failed sends, periodic
 * state keepalives and history tail repeats are excluded. Statistics are cumulative.
 */
CHIAKI_EXPORT ChiakiErrorCode chiaki_feedback_sender_get_stats(ChiakiFeedbackSender *feedback_sender, ChiakiFeedbackSenderStats *stats);

#ifdef __cplusplus
}
#endif

#endif // CHIAKI_FEEDBACKSENDER_H
