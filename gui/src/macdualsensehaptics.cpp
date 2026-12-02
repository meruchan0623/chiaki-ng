// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include <macdualsensehaptics.h>
#include <dualsensebtpacket.h>
#include <runtimelog.h>
#include <QRegularExpression>
#include <vector>
#include <cstring>
#include <chrono>

static QString DeviceString(IOHIDDeviceRef device, CFStringRef key)
{
	auto value = IOHIDDeviceGetProperty(device, key);
	if(!value || CFGetTypeID(value) != CFStringGetTypeID())
		return {};
	char text[256]{};
	if(!CFStringGetCString(static_cast<CFStringRef>(value), text, sizeof(text), kCFStringEncodingUTF8))
		return {};
	return QString::fromUtf8(text);
}

bool MacDualSenseHaptics::Start(const QString &serial, ChiakiLog *logger)
{
	if(Active())
		return true;
	Stop();
	log = logger;
	auto manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
	if(!manager)
		return false;
	int vendor = 0x054c;
	auto number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &vendor);
	const void *key = CFSTR(kIOHIDVendorIDKey), *value = number;
	auto matching = CFDictionaryCreate(kCFAllocatorDefault, &key, &value, 1,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	IOHIDManagerSetDeviceMatching(manager, matching);
	CFRelease(matching);
	CFRelease(number);
	auto devices = IOHIDManagerCopyDevices(manager);
	std::vector<IOHIDDeviceRef> candidates;
	auto normalized = [](QString s) { return s.toLower().remove(QRegularExpression("[^0-9a-f]")); };
	if(devices)
	{
		std::vector<const void *> values(CFSetGetCount(devices));
		CFSetGetValues(devices, values.data());
		for(auto entry : values)
		{
			auto candidate = static_cast<IOHIDDeviceRef>(const_cast<void *>(entry));
			int product = 0;
			auto product_ref = IOHIDDeviceGetProperty(candidate, CFSTR(kIOHIDProductIDKey));
			if(product_ref && CFGetTypeID(product_ref) == CFNumberGetTypeID())
				CFNumberGetValue(static_cast<CFNumberRef>(product_ref), kCFNumberIntType, &product);
			if((product != 0x0ce6 && product != 0x0df2) ||
				DeviceString(candidate, CFSTR(kIOHIDTransportKey)) != "Bluetooth")
				continue;
			if(!serial.isEmpty() && normalized(DeviceString(candidate, CFSTR(kIOHIDSerialNumberKey))) != normalized(serial))
				continue;
			candidates.push_back(candidate);
		}
		if(candidates.size() == 1)
			device = static_cast<IOHIDDeviceRef>(const_cast<void *>(CFRetain(candidates.front())));
		CFRelease(devices);
	}
	CFRelease(manager);
	if(!device)
		return false;
	auto result = IOHIDDeviceOpen(device, kIOHIDOptionsTypeNone);
	if(result != kIOReturnSuccess)
	{
		CHIAKI_LOGW(log, "Bluetooth haptics: could not open HID output (%d)", result);
		CFRelease(device);
		device = nullptr;
		return false;
	}
	active = true;
	thread = std::thread(&MacDualSenseHaptics::Run, this);
	CHIAKI_LOGI(log, "Bluetooth haptics: native PCM output opened (3000 Hz stereo, 64 frames/report)");
	return true;
}

void MacDualSenseHaptics::Stop()
{
	active = false;
	wake.notify_all();
	if(thread.joinable())
		thread.join();
	if(device)
	{
		IOHIDDeviceClose(device, kIOHIDOptionsTypeNone);
		CFRelease(device);
		device = nullptr;
	}
	std::lock_guard<std::mutex> lock(mutex);
	samples.clear();
}

bool MacDualSenseHaptics::Push(const uint8_t *pcm, size_t size, float gain)
{
	std::lock_guard<std::mutex> lock(mutex);
	if(!Active())
		return false;
	if(size % 4 || !std::isfinite(gain))
		return false;
	for(size_t i = 0; i < size; i += 2)
	{
		int16_t sample;
		memcpy(&sample, pcm + i, 2);
		samples.push_back(static_cast<int16_t>(std::clamp(sample * gain, -32768.0f, 32767.0f)));
	}
	// Drop whole stereo frames beyond 64 ms rather than playing stale feedback.
	const bool details = RuntimeLog::DetailsEnabled();
	while(samples.size() > 384)
	{
		samples.pop_front();
		samples.pop_front();
		if(details)
			++diagnostic_overflow_frames;
	}
	wake.notify_all();
	return true;
}

void MacDualSenseHaptics::Run()
{
	using Clock = std::chrono::steady_clock;
	constexpr auto period = std::chrono::nanoseconds(64000000000LL / 3000);
	uint8_t counter = 0, sequence = 0;
	uint64_t sent = 0;
	bool collecting = false;
	auto window_start = Clock::now();
	auto previous_packet = window_start;
	bool have_previous_packet = false;
	uint64_t window_sent = 0, interval_count = 0, underrun_frames = 0;
	double interval_sum_ms = 0, interval_max_ms = 0;
	auto deadline = Clock::now();
	// Accumulate the first full block so the 30-frame network packets stay continuous.
	{
		std::unique_lock<std::mutex> lock(mutex);
		wake.wait(lock, [this] { return !Active() || samples.size() >= 128; });
	}
	deadline = Clock::now();
	while(Active())
	{
		const bool details = RuntimeLog::DetailsEnabled();
		const auto packet_time = details ? Clock::now() : Clock::time_point{};
		if(details && !collecting)
		{
			window_start = packet_time;
			window_sent = interval_count = underrun_frames = 0;
			interval_sum_ms = interval_max_ms = 0;
			have_previous_packet = false;
			std::lock_guard<std::mutex> lock(mutex);
			diagnostic_overflow_frames = 0;
		}
		DualSenseBT::Samples block{};
		size_t pending_bytes = 0;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if(details && samples.size() < block.size())
				underrun_frames += (block.size() - samples.size()) / 2;
			for(size_t i = 0; i < block.size() && !samples.empty(); ++i)
			{
				block[i] = samples.front();
				samples.pop_front();
			}
			if(details)
				pending_bytes = samples.size() * sizeof(int16_t);
		}
		auto report = DualSenseBT::Encode(block, counter, sequence++);
		counter += 2;
		if(details && !collecting)
			RuntimeLog::Event(QStringLiteral("bluetooth_pcm_output"), {
				{QStringLiteral("report_id"), report[0]},
				{QStringLiteral("control_header"), report[2]},
				{QStringLiteral("control_mode"), report[3]},
				{QStringLiteral("control_flags"), report[4]},
				{QStringLiteral("pcm_mode"), report[8]}});
		collecting = details;
		// Measure HID call start spacing; success only means the OS accepted the write.
		if(details)
		{
			const auto write_start = Clock::now();
			if(have_previous_packet)
			{
				const double interval_ms = std::chrono::duration<double, std::milli>(write_start - previous_packet).count();
				interval_sum_ms += interval_ms;
				interval_max_ms = std::max(interval_max_ms, interval_ms);
				++interval_count;
			}
			previous_packet = write_start;
			have_previous_packet = true;
		}
		auto result = IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, report[0], report.data(), report.size());
		if(details)
		{
			if(result == kIOReturnSuccess)
				++window_sent;
			else
				RuntimeLog::Event(QStringLiteral("bluetooth_pcm_write_failed"), {
					{QStringLiteral("hid_result"), static_cast<int>(result)}});
			const auto now = Clock::now();
			const double elapsed_ms = std::chrono::duration<double, std::milli>(now - window_start).count();
			if(elapsed_ms >= 1000)
			{
				uint64_t overflow_frames;
				{
					std::lock_guard<std::mutex> lock(mutex);
					overflow_frames = diagnostic_overflow_frames;
					diagnostic_overflow_frames = 0;
				}
				RuntimeLog::Event(QStringLiteral("bluetooth_pcm_stats"), {
					{QStringLiteral("elapsed_ms"), elapsed_ms},
					{QStringLiteral("sent"), static_cast<double>(window_sent)},
					{QStringLiteral("reports_per_second"), window_sent * 1000.0 / elapsed_ms},
					{QStringLiteral("packet_interval_count"), static_cast<double>(interval_count)},
					{QStringLiteral("packet_interval_mean_ms"), interval_count ? interval_sum_ms / interval_count : 0},
					{QStringLiteral("packet_interval_max_ms"), interval_max_ms},
					{QStringLiteral("write_failures"), result == kIOReturnSuccess ? 0 : 1},
					// Queue snapshot after filling this report, before the HID write.
					{QStringLiteral("pending_pcm_bytes"), static_cast<double>(pending_bytes)},
					{QStringLiteral("overflow_frames"), static_cast<double>(overflow_frames)},
					{QStringLiteral("underrun_frames"), static_cast<double>(underrun_frames)}});
				window_start = now;
				window_sent = interval_count = underrun_frames = 0;
				interval_sum_ms = interval_max_ms = 0;
			}
		}
		if(result != kIOReturnSuccess)
		{
			CHIAKI_LOGE(log, "Bluetooth haptics: HID write failed (%d), reverting to rumble", result);
			active = false;
			break;
		}
		if(++sent == 1 || sent % 235 == 0)
			CHIAKI_LOGI(log, "Bluetooth haptics: PCM reports sent=%llu", static_cast<unsigned long long>(sent));
		deadline += period;
		if(Clock::now() > deadline + period)
			deadline = Clock::now(); // never burst stale reports after a stall
		std::unique_lock<std::mutex> lock(mutex);
		wake.wait_until(lock, deadline, [this] { return !Active(); });
	}
	// A final silent block releases the actuators without changing trigger effects.
	auto silence = DualSenseBT::Encode({}, counter, sequence);
	IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, silence[0], silence.data(), silence.size());
}
