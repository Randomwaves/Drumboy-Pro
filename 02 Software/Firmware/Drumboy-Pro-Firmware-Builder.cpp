// Builds the SD-card update file for the Drumboy Pro bootloader (Drumboy-Pro-Boot-H723, format of commit 36f9cb2):
// [0..23] "RW_DRUMBOY_PRO_FIRMWARE ", [24..25] major, [26..27] minor, [28..31] payload size, [32..35] CRC-32 of
// the payload, [36..] payload. Run it in this folder next to Drumboy-Pro-App-H723.bin.
//
// Checks added 2026-12-04 (bootloader review, Drumboy-Pro-Boot-H723/Docs/review-2026-12-04.md): the payload is padded
// with 0xFF to whole 32-byte flash words (the bootloader drops the last 1-3 bytes of a length that is not a multiple
// of 4), it must stay below kMaxPayload (the bootloader erases nothing for a payload of 917,468 B or more), and the
// vector table must point into RAM / the application, so a wrong .bin is refused before it reaches a device.

#include <cstdio>
#include <cstring>

#include "../Drumboy-Pro-App-H723/Core/Library/Global/MelodicVersion.h"
#include <fstream>
#include <stdint.h>
#include <vector>

using namespace std;

const char sourceName[] = "Drumboy-Pro-App-H723.bin";
const char headerTitle[] = "RW_DRUMBOY_PRO_FIRMWARE ";      // 24 bytes, no terminator written
const uint32_t kFlashWord = 32;                              // STM32H723 flash programming unit
const uint32_t kAppAddress = 0x08020000;                     // application start (sector 1)
const uint32_t kMaxPayload = 917440;                         // multiple of 32 below 917,468 (bootloader erase limit)

static void crc_generateTable(uint32_t (&table)[256]) {
	uint32_t polynomial = 0xEDB88320;
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i;
		for (uint8_t j = 0; j < 8; j++) {
			if (c & 1) {
				c = polynomial ^ (c >> 1);
			} else {
				c >>= 1;
			}
		}
		table[i] = c;
	}
}

static uint32_t crc_update(uint32_t (&table)[256], uint32_t initial, const void* buf, uint32_t len) {
	uint32_t c = initial ^ 0xFFFFFFFF;
	const uint8_t* u = static_cast<const uint8_t*>(buf);
	for (uint32_t i = 0; i < len; ++i) {
		c = table[(c ^ u[i]) & 0xFF] ^ (c >> 8);
	}
	return c ^ 0xFFFFFFFF;
}

static uint32_t readWord(const vector<uint8_t>& data, uint32_t offset) {
	return data[offset] | (data[offset + 1] << 8) | (data[offset + 2] << 16) | ((uint32_t)data[offset + 3] << 24);
}

static void putWord(ofstream& target, uint32_t value, uint8_t bytes) {
	for (uint8_t i = 0; i < bytes; i++) target.put((char)((value >> (8 * i)) & 0xFF));
}

int main(int argc, char* argv[]) {
	unsigned versionMajor = 0, versionMinor = 0;
	char suffix = 0;
	if (sscanf(DRUMBOY_PACKAGE_VERSION, "%u.%u%c", &versionMajor, &versionMinor, &suffix) != 2 ||
	    versionMajor >= 10 || versionMinor >= 100) {
		fprintf(stderr, "error: invalid updater version %s\n", DRUMBOY_PACKAGE_VERSION);
		return 1;
	}
	char targetName[32];
	snprintf(targetName, sizeof(targetName), "Drumboy_Pro_Fw_%02u_%02u.bin", versionMajor, versionMinor);
	if (argc == 2 && strcmp(argv[1], "--package-info") == 0) {
		printf("%s %s %s\n", DRUMBOY_MELODIC_BUILD_DIRECTORY, targetName, DRUMBOY_PACKAGE_VERSION);
		return 0;
	}
	if (argc != 1) {
		fprintf(stderr, "usage: %s [--package-info]\n", argv[0]);
		return 1;
	}

	ifstream source(sourceName, ifstream::binary);
	if (!source) {
		fprintf(stderr, "error: %s not found\n", sourceName);
		return 1;
	}
	vector<uint8_t> payload((istreambuf_iterator<char>(source)), istreambuf_iterator<char>());
	const uint32_t binSize = (uint32_t)payload.size();

	if (binSize < 8) {
		fprintf(stderr, "error: %s is empty or too short\n", sourceName);
		return 1;
	}

	// vector table: initial stack pointer in DTCM or RAM_D1, reset handler (Thumb) inside the image
	const uint32_t stackPointer = readWord(payload, 0);
	const uint32_t resetVector = readWord(payload, 4);
	const bool stackOk = ((stackPointer > 0x20000000) && (stackPointer <= 0x20020000)) ||
	                     ((stackPointer > 0x24000000) && (stackPointer <= 0x24050000));
	const bool resetOk = (resetVector & 1) && (resetVector > kAppAddress) && (resetVector < kAppAddress + binSize);
	if (!stackOk || !resetOk) {
		fprintf(stderr, "error: vector table SP %08x / reset %08x does not fit an application at %08x\n",
		        stackPointer, resetVector, kAppAddress);
		return 1;
	}

	// pad to whole flash words (0xFF = erased flash); the size and CRC in the header cover the padding
	payload.resize((binSize + kFlashWord - 1) / kFlashWord * kFlashWord, 0xFF);
	const uint32_t payloadSize = (uint32_t)payload.size();
	if (payloadSize > kMaxPayload) {
		fprintf(stderr, "error: payload %u B is over the limit of %u B\n", payloadSize, kMaxPayload);
		return 1;
	}

	uint32_t crcTable[256];
	crc_generateTable(crcTable);
	const uint32_t crcValue = crc_update(crcTable, 0, payload.data(), payloadSize);

	ofstream target(targetName, ofstream::binary | ofstream::trunc);
	if (!target) {
		fprintf(stderr, "error: cannot write %s\n", targetName);
		return 1;
	}
	target.write(headerTitle, 24);
	putWord(target, versionMajor, 2);
	putWord(target, versionMinor, 2);
	putWord(target, payloadSize, 4);
	putWord(target, crcValue, 4);
	target.write((const char*)payload.data(), payloadSize);
	target.close();
	if (!target) {
		fprintf(stderr, "error: writing %s failed\n", targetName);
		return 1;
	}

	printf("%s: V%u.%02u, bin %u B, payload %u B (%.1f %% of 896 KB), CRC %08x\n", targetName, versionMajor, versionMinor,
	       binSize, payloadSize, payloadSize * 100.0 / 917504.0, crcValue);
	return 0;
}
