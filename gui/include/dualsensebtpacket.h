// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once
#include <array>
#include <cstdint>
#include <algorithm>
#include <cmath>

// Bluetooth waveform lane: 64 stereo frames at 3000 Hz, signed 8-bit PCM.
// Wire format: https://github.com/erhansavas/Handsong/blob/main/docs/PROTOCOL_NOTES.md
namespace DualSenseBT {
constexpr size_t Frames = 64;
using Samples = std::array<int16_t, Frames * 2>;
using Report = std::array<uint8_t, 142>;
inline Report Encode(const Samples &samples, uint8_t counter, uint8_t sequence)
{
	Report report{};
	report[0] = 0x32;
	report[1] = (sequence & 15) << 4;
	report[2] = 0x91;
	report[3] = 4;
	report[4] = 0x66;
	report[5] = report[6] = 64;
	report[7] = counter;
	report[8] = 0xd2;
	report[9] = 64;
	for(size_t i = 0; i < samples.size(); ++i)
		report[10 + i] = static_cast<uint8_t>(static_cast<int8_t>(std::clamp(
			static_cast<int>(std::lround(samples[i] / 256.0)), -128, 127)));
	uint32_t crc = 0xffffffff;
	auto feed = [&crc](uint8_t value) {
		crc ^= value;
		for(int i = 0; i < 8; ++i)
			crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
	};
	feed(0xa2);
	for(size_t i = 0; i < report.size() - 4; ++i)
		feed(report[i]);
	crc = ~crc;
	for(int i = 0; i < 4; ++i)
		report[138 + i] = static_cast<uint8_t>(crc >> (8 * i));
	return report;
}
}
