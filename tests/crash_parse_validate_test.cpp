/**
 * Regression test for crashparse::Validate().
 *
 * MINIDUMP_DIRECTORY stores a location as { DataSize, Rva }. Validate() once
 * read those two fields in the opposite order. The range check still happened
 * to add up, but the thread-list probe sought to DataSize instead of Rva. This
 * test pins the wire layout with a dump shaped like the one that exposed it:
 * a 14-thread list of 676 bytes at offset 192, whose eleventh thread id
 * (4098159) sits at offset 676.
 *
 * Link with crash_parse.cpp and breakpad's processor library (the same one the
 * extension uses), then run. Files are written to the system temp directory.
 */

#include "crash_parse.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void PutUInt32(std::vector<unsigned char> &image, size_t offset, uint32_t value)
{
	image[offset + 0] = static_cast<unsigned char>(value & 0xff);
	image[offset + 1] = static_cast<unsigned char>((value >> 8) & 0xff);
	image[offset + 2] = static_cast<unsigned char>((value >> 16) & 0xff);
	image[offset + 3] = static_cast<unsigned char>((value >> 24) & 0xff);
}

std::vector<unsigned char> MakeImage(size_t size)
{
	std::vector<unsigned char> image(size, 0);
	image[0] = 'M';
	image[1] = 'D';
	image[2] = 'M';
	image[3] = 'P';
	PutUInt32(image, 4, 0x0000a793); // MINIDUMP_VERSION
	return image;
}

void SetHeader(std::vector<unsigned char> &image, uint32_t streamCount, uint32_t directoryRva)
{
	PutUInt32(image, 8, streamCount);
	PutUInt32(image, 12, directoryRva);
}

// Writes one MINIDUMP_DIRECTORY entry: StreamType, DataSize, Rva.
void SetDirectoryEntry(std::vector<unsigned char> &image, size_t index,
	uint32_t type, uint32_t dataSize, uint32_t rva)
{
	size_t offset = 32 + index * 12;
	PutUInt32(image, offset + 0, type);
	PutUInt32(image, offset + 4, dataSize);
	PutUInt32(image, offset + 8, rva);
}

std::string WriteTempFile(const char *name, const std::vector<unsigned char> &image)
{
	std::string path = "accelerator-validate-";
	path += name;
	path += ".dmp";
	std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
	if (!out.write(reinterpret_cast<const char *>(image.data()),
			static_cast<std::streamsize>(image.size()))) {
		std::fprintf(stderr, "could not write %s\n", path.c_str());
		++gFailures;
	}
	return path;
}

void Check(const char *name, bool condition, const char *detail)
{
	if (condition) {
		std::printf("PASS  %s\n", name);
	} else {
		std::printf("FAIL  %s: %s\n", name, detail);
		++gFailures;
	}
}

std::string ValidateFile(const std::string &path, bool *accepted)
{
	char reason[256];
	reason[0] = '\0';
	*accepted = crashparse::Validate(path.c_str(), reason, sizeof(reason));
	return reason;
}

} // namespace

int main()
{
	const uint32_t kThreadListStream = 3;
	const uint32_t kModuleListStream = 4;

	// The shape reported against Accelerator: thread list DataSize 676, RVA 192.
	// Four bytes of thread count followed by fourteen 48-byte threads puts the
	// eleventh thread's id at 192 + 4 + 10 * 48 = 676.
	std::vector<unsigned char> feedback = MakeImage(2048);
	SetHeader(feedback, 2, 32);
	SetDirectoryEntry(feedback, 0, kThreadListStream, 676, 192);
	SetDirectoryEntry(feedback, 1, kModuleListStream, 64, 1024);
	PutUInt32(feedback, 192, 14);
	PutUInt32(feedback, 196 + 10 * 48, 4098159);

	std::string path = WriteTempFile("feedback-layout", feedback);
	bool accepted = false;
	std::string reason = ValidateFile(path, &accepted);
	Check("accepts thread list addressed by Rva, not DataSize", accepted, reason.c_str());
	std::remove(path.c_str());

	// The probe must still reject a thread list whose real first field is an
	// implausible count. Otherwise the test above would pass by never checking.
	std::vector<unsigned char> implausible = feedback;
	PutUInt32(implausible, 192, 4098159);
	PutUInt32(implausible, 676, 14);
	path = WriteTempFile("implausible-count", implausible);
	reason = ValidateFile(path, &accepted);
	Check("rejects an implausible thread count at the Rva",
		!accepted && reason.find("4098159") != std::string::npos, reason.c_str());
	std::remove(path.c_str());

	// Layouts where DataSize and Rva are far apart used to seek to DataSize.
	std::vector<unsigned char> farApart = MakeImage(2048);
	SetHeader(farApart, 2, 32);
	SetDirectoryEntry(farApart, 0, kThreadListStream, 676, 1024);
	SetDirectoryEntry(farApart, 1, kModuleListStream, 64, 192);
	PutUInt32(farApart, 676, 4098159); // garbage where DataSize points, not Rva
	PutUInt32(farApart, 1024, 3);
	path = WriteTempFile("far-apart", farApart);
	reason = ValidateFile(path, &accepted);
	Check("accepts a thread list whose Rva comes after its DataSize",
		accepted, reason.c_str());
	std::remove(path.c_str());

	// A stream whose real RVA plus DataSize runs past EOF is still refused.
	std::vector<unsigned char> pastEnd = feedback;
	SetDirectoryEntry(pastEnd, 1, kModuleListStream, 64, 2040);
	path = WriteTempFile("past-end", pastEnd);
	reason = ValidateFile(path, &accepted);
	Check("rejects a stream that runs past the end of the file",
		!accepted && reason.find("outside the file") != std::string::npos, reason.c_str());
	std::remove(path.c_str());

	std::vector<unsigned char> badMagic = feedback;
	badMagic[0] = 'X';
	path = WriteTempFile("bad-magic", badMagic);
	reason = ValidateFile(path, &accepted);
	Check("rejects a missing MDMP signature",
		!accepted && reason.find("signature") != std::string::npos, reason.c_str());
	std::remove(path.c_str());

	std::vector<unsigned char> shortFile = MakeImage(16);
	path = WriteTempFile("short", shortFile);
	reason = ValidateFile(path, &accepted);
	Check("rejects a file shorter than the header",
		!accepted && reason.find("too short") != std::string::npos, reason.c_str());
	std::remove(path.c_str());

	if (gFailures) {
		std::printf("%d check(s) failed\n", gFailures);
		return 1;
	}
	std::printf("all checks passed\n");
	return 0;
}
