#include <dualsensebtpacket.h>
#include <iostream>
#include <cstdlib>
static void require(bool condition, const char *name)
{
	if(!condition) { std::cerr << "FAIL: " << name << '\n'; std::exit(1); }
}
int main()
{
	DualSenseBT::Samples samples{};
	for(size_t i = 0; i < samples.size(); ++i)
		samples[i] = (static_cast<int>(i) - 64) * 256;
	auto report = DualSenseBT::Encode(samples, 6, 9);
	// Independent known wire fixture from Handsong test/fixtures/report_bytes.txt.
	require(report[0] == 0x32 && report[1] == 0x90 && report[2] == 0x91 && report[7] == 6, "header and counters");
	require(report[138] == 0x36 && report[139] == 0xb8 && report[140] == 0xa7 && report[141] == 0xdb, "known packet CRC");
	for(size_t i = 0; i < samples.size(); ++i)
		require(static_cast<int8_t>(report[10+i]) == static_cast<int>(i)-64, "signed stereo waveform order");
	samples.fill(0);
	samples[0] = 256; samples[2] = 4096; samples[4] = 16384;
	samples[6] = -32768; samples[8] = 32767;
	report = DualSenseBT::Encode(samples, 254, 31);
	require(report[1] == 0xf0 && report[7] == 254, "counter wrapping");
	require(report[10] == 1 && report[12] == 16 && report[14] == 64, "distinct light medium strong samples");
	require(static_cast<int8_t>(report[16]) == -128 && report[18] == 127, "full scale clipping");
	for(size_t i=1;i<samples.size();i+=2)
		require(report[10+i] == 0, "right channel isolation");
	std::cout << "PASS: native waveform format, CRC, stereo isolation, dynamic range and boundaries\n";
}
