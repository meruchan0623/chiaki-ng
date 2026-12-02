// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once
#include <QString>
#include <chiaki/log.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <IOKit/hid/IOHIDManager.h>

class MacDualSenseHaptics
{
public:
	~MacDualSenseHaptics() { Stop(); }
	bool Start(const QString &serial, ChiakiLog *log);
	void Stop();
	bool Active() const { return active.load(); }
	bool Push(const uint8_t *pcm, size_t size, float gain);
private:
	void Run();
	IOHIDDeviceRef device = nullptr;
	ChiakiLog *log = nullptr;
	std::atomic<bool> active{false};
	std::thread thread;
	std::mutex mutex;
	std::condition_variable wake;
	std::deque<int16_t> samples;
	// Diagnostic counters are protected by mutex and only collected on demand.
	uint64_t diagnostic_overflow_frames = 0;
};
