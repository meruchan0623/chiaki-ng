// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.common

import android.content.Context
import com.metallic.chiaki.R

/** Localize native messages only when displaying them, preserving diagnostic output. */
fun Context.localizeNativeMessage(message: String): String = when(message)
{
    "Success" -> getString(R.string.chiaki_err_success)
    "Failed to parse host address" -> getString(R.string.chiaki_err_parse_addr)
    "Thread error" -> getString(R.string.chiaki_err_thread)
    "Memory error" -> getString(R.string.chiaki_err_memory)
    "Network error" -> getString(R.string.chiaki_err_network)
    "Connection Refused" -> getString(R.string.chiaki_err_connection_refused)
    "Host is down" -> getString(R.string.chiaki_err_host_down)
    "No route to host" -> getString(R.string.chiaki_err_host_unreach)
    "Disconnected" -> getString(R.string.chiaki_err_disconnected)
    "Invalid data" -> getString(R.string.chiaki_err_invalid_data)
    "Buffer too small" -> getString(R.string.chiaki_err_buf_too_small)
    "Mutex is locked" -> getString(R.string.chiaki_err_mutex_locked)
    "Canceled" -> getString(R.string.chiaki_err_canceled)
    "Timeout" -> getString(R.string.chiaki_err_timeout)
    "Invalid Response" -> getString(R.string.chiaki_err_invalid_response)
    "Invalid MAC" -> getString(R.string.chiaki_err_invalid_mac)
    "Uninitialized" -> getString(R.string.chiaki_err_uninitialized)
    "FEC failed" -> getString(R.string.chiaki_err_fec_failed)
    "Stopped" -> getString(R.string.chiaki_quit_reason_stopped)
    "Unknown Session Request Error" -> getString(R.string.chiaki_quit_reason_session_request_unknown)
    "Connection Refused in Session Request" -> getString(R.string.chiaki_quit_reason_session_request_connection_refused)
    "Remote Play on Console is already in use" -> getString(R.string.chiaki_quit_reason_session_request_rp_in_use)
    "Remote Play on Console has crashed" -> getString(R.string.chiaki_quit_reason_session_request_rp_crash)
    "RP-Version mismatch" -> getString(R.string.chiaki_quit_reason_session_request_rp_version_mismatch)
    "Unknown Ctrl Error" -> getString(R.string.chiaki_quit_reason_ctrl_unknown)
    "Connection Refused in Ctrl" -> getString(R.string.chiaki_quit_reason_ctrl_connection_refused)
    "Ctrl failed to connect" -> getString(R.string.chiaki_quit_reason_ctrl_connect_failed)
    "Unknown Error in Stream Connection" -> getString(R.string.chiaki_quit_reason_stream_connection_unknown)
    "Remote has disconnected from Stream Connection" -> getString(R.string.chiaki_quit_reason_stream_connection_remote_disconnected)
    "Remote has disconnected from Stream Connection the because Server shut down" -> getString(R.string.chiaki_quit_reason_stream_connection_remote_shutdown)
    "The Console Registration using PSN has failed" -> getString(R.string.chiaki_quit_reason_psn_regist_failed)
    "Unknown" -> getString(R.string.chiaki_unknown)
    else -> message
}
