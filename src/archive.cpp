// ZIP and GZIP disk-image extraction.

#include "archive.h"

#include <zip.h>
#include <zlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include "log.h"

namespace
{
static bool HasExtension(const std::string &name, const char *extension)
{
	size_t length = strlen(extension);
	if (name.size() < length) {
		return false;
	}

	for (size_t i = 0; i < length; ++i) {
		if (tolower((unsigned char)name[name.size() - length + i]) != extension[i]) {
			return false;
		}
	}

	return true;
}

static bool IsDiskImage(const std::string &name)
{
	return HasExtension(name, ".dsk") || HasExtension(name, ".do") ||
		HasExtension(name, ".po") || HasExtension(name, ".woz") ||
		HasExtension(name, ".bin") || HasExtension(name, ".nib") ||
		HasExtension(name, ".nb2") || HasExtension(name, ".2mg") ||
		HasExtension(name, ".2img") || HasExtension(name, ".hdv");
}

static std::string ParentDirectory(const std::string &path)
{
	size_t slash = path.find_last_of("/");
	if (slash == std::string::npos) {
		return ".";
	}

	if (slash == 0) {
		return path.substr(0, 1);
	}

	return path.substr(0, slash);
}

static std::string BaseName(const std::string &path)
{
	size_t slash = path.find_last_of("/");
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

static bool EnsureDirectory(const std::string &directory)
{
	struct stat st;

	if (lstat(directory.c_str(), &st) != 0) {
		if (mkdir(directory.c_str(), 0775) != 0 && errno != EEXIST) {
			WriteLog("WARNING: Could not create extraction directory (errno %d).\n", errno);
			return false;
		}
	}

	if (lstat(directory.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
		WriteLog("WARNING: Extraction path is not an accessible directory.\n");
		return false;
	}

	if ((st.st_mode & 0775) != 0775 &&
		(chmod(directory.c_str(), (st.st_mode & 07777) | 0775) != 0 ||
		 lstat(directory.c_str(), &st) != 0 || (st.st_mode & 0775) != 0775))
	{
		WriteLog("WARNING: Could not set extraction directory permissions to at least 775.\n");
	}

	return true;
}

static bool ArchiveHash(const std::string &archive, uint32_t &hash)
{
	FILE *file = fopen(archive.c_str(), "rb");
	if (!file) {
		return false;
	}

	hash = 2166136261u;
	unsigned char buffer[32768];
	size_t bytesRead;
	while ((bytesRead = fread(buffer, 1, sizeof(buffer), file)) > 0) {
		for (size_t i = 0; i < bytesRead; ++i) {
			hash ^= buffer[i];
			hash *= 16777619u;
		}
	}

	bool ok = !ferror(file);
	fclose(file);
	return ok;
}

static std::string ArchiveNamePrefix(const std::string &archive)
{
	std::string name = BaseName(archive);

	if (HasExtension(name, ".tar.gz")) {
		name.erase(name.size() - 7);
	} else if (HasExtension(name, ".tgz") || HasExtension(name, ".tar")) {
		name.erase(name.find_last_of('.'));
	} else if (HasExtension(name, ".zip") || HasExtension(name, ".gz")) {
		name.erase(name.find_last_of('.'));
	}

	if (IsDiskImage(name)) {
		name.erase(name.find_last_of('.'));
	}

	std::string prefix;
	for (size_t i = 0; i < name.size() && prefix.size() < 10; ++i) {
		unsigned char ch = (unsigned char)name[i];
		if (isalnum(ch)) {
			prefix += (char)tolower(ch);
		} else if ((ch == '-' || ch == '_') && !prefix.empty() &&
			(prefix[prefix.size() - 1] != '-' && prefix[prefix.size() - 1] != '_')) {
			prefix += (char)ch;
		}
	}

	while (!prefix.empty() && (prefix[prefix.size() - 1] == '-' || prefix[prefix.size() - 1] == '_')) {
		prefix.erase(prefix.size() - 1);
	}

	return prefix.empty() ? "archive" : prefix;
}

static std::string PrepareOutputDirectory(const std::string &archive)
{
	std::string root = ParentDirectory(archive) + "/.swunzipped";
	if (!EnsureDirectory(root)) {
		return "";
	}

	uint32_t hash = 0;
	char hashText[9];
	if (ArchiveHash(archive, hash)) {
		snprintf(hashText, sizeof(hashText), "%08x", (unsigned int)hash);
	} else {
		strcpy(hashText, "nohash");
		WriteLog("WARNING: Could not calculate archive hash for '%s'; using the nohash extraction directory.\n", BaseName(archive).c_str());
	}

	std::string directory = root + "/" + ArchiveNamePrefix(archive) + "-" + hashText;

	return EnsureDirectory(directory) ? directory : "";
}

static bool ExistingImage(const std::string &path)
{
	struct stat st;
	return lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// Validate the complete archive path, then flatten it to its filename.
static bool GetImageName(const char *entryName, std::string &imageName)
{
	if (!entryName || !*entryName) {
		return false;
	}

	std::string path(entryName);
	if (path[0] == '/') {
		return false;
	}

	size_t start = 0;
	while (start <= path.size()) {
		size_t end = path.find('/', start);
		std::string component = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
		if (component == "..") {
			return false;
		}

		if (end == std::string::npos) {
			break;
		}
		start = end + 1;
	}

	imageName = BaseName(path);

	return !imageName.empty() && imageName != "." && imageName != ".." && IsDiskImage(imageName);
}

static void AddImage(std::vector<std::string> &images, const std::string &path)
{
	for (size_t i = 0; i < images.size(); ++i)
		if (images[i] == path) {
			return;
		}
	images.push_back(path);
}

static std::string TemporaryPath(const std::string &directory, const std::string &imageName)
{
	uint32_t hash = 2166136261u;
	for (size_t i = 0; i < imageName.size(); ++i) {
		hash ^= (unsigned char)imageName[i];
		hash *= 16777619u;
	}

	char name[18];
	snprintf(name, sizeof(name), ".swtmp-%08x", (unsigned int)hash);
	return directory + "/" + name;
}

static bool ReplaceFile(const std::string &temporary, const std::string &destination)
{
	if (rename(temporary.c_str(), destination.c_str()) == 0) {
		return true;
	}

	remove(temporary.c_str());

	return false;
}

static bool ExtractZip(const std::string &archive, const std::string &directory, std::vector<std::string> &images)
{
	zip_t *zip = zip_open(archive.c_str(), ZIP_RDONLY, NULL);
	if (!zip) {
		return false;
	}

	bool allExtracted = true;
	zip_int64_t count = zip_get_num_entries(zip, 0);

	if (count < 0) {
		allExtracted = false;
	}

	for (zip_uint64_t i = 0; i < (zip_uint64_t)(count < 0 ? 0 : count); ++i) {
		const char *entryName = zip_get_name(zip, i, ZIP_FL_ENC_GUESS);
		std::string imageName;

		if (!GetImageName(entryName, imageName)) {
			continue;
		}

		std::string outputPath = directory + "/" + imageName;
		if (ExistingImage(outputPath)) {
			AddImage(images, outputPath);
			continue;
		}

		zip_file_t *entry = zip_fopen_index(zip, i, 0);

		if (!entry) {
			allExtracted = false;
			continue;
		}

		std::string temporary = TemporaryPath(directory, imageName);
		FILE *output = fopen(temporary.c_str(), "wb");
		if (!output) {
			zip_fclose(entry);
			allExtracted = false;
			continue;
		}

		unsigned char buffer[32768];
		bool ok = true;
		zip_int64_t bytesRead;
		while ((bytesRead = zip_fread(entry, buffer, sizeof(buffer))) > 0) {
			if (fwrite(buffer, 1, (size_t)bytesRead, output) != (size_t)bytesRead) {
				ok = false;
				break;
			}
		}
		if (bytesRead < 0 || zip_fclose(entry) != 0) {
			ok = false;
		}

		if (fclose(output) != 0) {
			ok = false;
		}

		if (!ok || !ReplaceFile(temporary, outputPath)) {
			remove(temporary.c_str());
			allExtracted = false;
			continue;
		}

		AddImage(images, outputPath);
	}

	if (zip_close(zip) != 0) {
		zip_discard(zip);
		allExtracted = false;
	}

	if (!allExtracted) {
		WriteLog("WARNING: One or more disk images in ZIP '%s' could not be processed.\n", BaseName(archive).c_str());
	}

	return true;
}

// tar handling
struct TarInput
{
	FILE *file;
	gzFile gzip;
};

static int ReadTar(TarInput &input, void *buffer, unsigned int size)
{
	if (input.gzip) {
		return gzread(input.gzip, buffer, size);
	}

	size_t count = fread(buffer, 1, size, input.file);
	if (count == 0 && ferror(input.file)) {
		return -1;
	}
	return (int)count;
}

static bool ReadTarExact(TarInput &input, void *buffer, size_t size, bool allowEof, bool &eof)
{
	unsigned char *bytes = (unsigned char *)buffer;
	size_t total = 0;
	eof = false;

	while (total < size) {
		int count = ReadTar(input, bytes + total, (unsigned int)(size - total));
		if (count < 0) {
			return false;
		}
		if (count == 0) {
			if (total == 0 && allowEof) {
				eof = true;
				return true;
			}
			return false;
		}
		total += (size_t)count;
	}

	return true;
}

static bool TarOctal(const unsigned char *field, size_t length, unsigned long long &value)
{
	size_t i = 0;
	while (i < length && (field[i] == ' ' || field[i] == '\0')) {
		++i;
	}

	value = 0;
	bool haveDigit = false;
	for (; i < length && field[i] != '\0' && field[i] != ' '; ++i) {
		if (field[i] < '0' || field[i] > '7') {
			return false;
		}
		if (value > (ULLONG_MAX - 7) / 8) {
			return false;
		}
		value = value * 8 + (unsigned long long)(field[i] - '0');
		haveDigit = true;
	}

	return haveDigit || value == 0;
}

static std::string TarField(const unsigned char *field, size_t length)
{
	size_t end = 0;
	while (end < length && field[end] != '\0') {
		++end;
	}
	return std::string((const char *)field, end);
}

static bool IsZeroTarBlock(const unsigned char *block)
{
	for (size_t i = 0; i < 512; ++i) {
		if (block[i] != 0) {
			return false;
		}
	}
	return true;
}

static bool CheckTarHeader(const unsigned char *header)
{
	unsigned long long expected;
	if (!TarOctal(header + 148, 8, expected)) {
		return false;
	}

	unsigned int checksum = 0;
	for (size_t i = 0; i < 512; ++i) {
		checksum += (i >= 148 && i < 156) ? (unsigned char)' ' : header[i];
	}
	return checksum == expected;
}

static bool CopyTarEntry(TarInput &input, FILE *output, unsigned long long size)
{
	unsigned char buffer[32768];
	bool ok = true;

	while (size > 0) {
		unsigned int chunk = size > sizeof(buffer) ? sizeof(buffer) : (unsigned int)size;
		bool eof = false;
		if (!ReadTarExact(input, buffer, chunk, false, eof)) {
			return false;
		}
		if (output && ok && fwrite(buffer, 1, chunk, output) != chunk) {
			ok = false;
		}
		size -= chunk;
	}

	return ok;
}

static bool SkipTarEntry(TarInput &input, unsigned long long size)
{
	return CopyTarEntry(input, NULL, size);
}

static bool ExtractTar(const std::string &archive, const std::string &directory,
	std::vector<std::string> &images, bool compressed)
{
	TarInput input;
	input.file = NULL;
	input.gzip = NULL;

	if (compressed) {
		input.gzip = gzopen(archive.c_str(), "rb");
		if (!input.gzip) {
			return false;
		}
	} else {
		input.file = fopen(archive.c_str(), "rb");
		if (!input.file) {
			return false;
		}
	}

	bool allExtracted = true;
	for (;;) {
		unsigned char header[512];
		bool eof = false;
		if (!ReadTarExact(input, header, sizeof(header), true, eof)) {
			allExtracted = false;
			break;
		}
		if (eof || IsZeroTarBlock(header)) {
			break;
		}
		if (!CheckTarHeader(header)) {
			allExtracted = false;
			break;
		}

		unsigned long long size;
		if (!TarOctal(header + 124, 12, size)) {
			allExtracted = false;
			break;
		}

		std::string entryName = TarField(header, 100);
		std::string prefix = TarField(header + 345, 155);
		if (!prefix.empty()) {
			entryName = prefix + "/" + entryName;
		}

		char type = (char)header[156];
		std::string imageName;
		bool isImage = (type == '\0' || type == '0') && GetImageName(entryName.c_str(), imageName);
		std::string outputPath;
		std::string temporary;
		FILE *output = NULL;

		if (isImage) {
			outputPath = directory + "/" + imageName;
			if (ExistingImage(outputPath)) {
				AddImage(images, outputPath);
				isImage = false;
			} else {
				temporary = TemporaryPath(directory, imageName);
				output = fopen(temporary.c_str(), "wb");
				if (!output) {
					allExtracted = false;
					isImage = false;
				}
			}
		}

		bool copied = isImage ? CopyTarEntry(input, output, size) : SkipTarEntry(input, size);
		if (output && fclose(output) != 0) {
			copied = false;
		}
		if (isImage) {
			if (copied && ReplaceFile(temporary, outputPath)) {
				AddImage(images, outputPath);
			} else {
				remove(temporary.c_str());
				allExtracted = false;
			}
		} else if (!copied) {
			allExtracted = false;
		}
		if (!copied) {
			break;
		}

		unsigned long long padding = (512 - (size % 512)) % 512;
		if (padding && !SkipTarEntry(input, padding)) {
			allExtracted = false;
			break;
		}
	}

	if (input.gzip) {
		if (gzclose(input.gzip) != Z_OK) {
			allExtracted = false;
		}
	} else if (fclose(input.file) != 0) {
		allExtracted = false;
	}

	if (!allExtracted) {
		WriteLog("WARNING: One or more disk images in TAR '%s' could not be processed.\n", BaseName(archive).c_str());
	}
	return true;
}
// end tar handling

static bool ValidGzipHeader(const std::string &archive)
{
	FILE *file = fopen(archive.c_str(), "rb");
	if (!file) {
		return false;
	}

	unsigned char header[3];
	bool valid = fread(header, 1, sizeof(header), file) == sizeof(header) &&
		header[0] == 0x1f && header[1] == 0x8b && header[2] == 8;
	fclose(file);

	return valid;
}

static std::string GzipOriginalName(const std::string &archive)
{
	FILE *file = fopen(archive.c_str(), "rb");

	if (!file) {
		return "";
	}

	unsigned char header[10];

	if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
		header[0] != 0x1f || header[1] != 0x8b || header[2] != 8) {
		fclose(file);
		return "";
	}

	if (header[3] & 4) {
		unsigned char length[2];
		if (fread(length, 1, 2, file) != 2) {
			fclose(file);
			return "";
		}
		unsigned int extra = (unsigned int)length[0] | ((unsigned int)length[1] << 8);
		if (fseek(file, (long)extra, SEEK_CUR) != 0) {
			fclose(file);
			return "";
		}
	}

	std::string name;
	if (header[3] & 8) {
		int ch;
		while ((ch = fgetc(file)) != EOF && ch != 0 && name.size() < 4096) {
			name += (char)ch;
		}
		if (ch != 0) {
			name.clear();
		}
	}

	fclose(file);

	return BaseName(name);
}

static bool ExtractGzip(const std::string &archive, const std::string &directory, std::vector<std::string> &images)
{
	std::string imageName = BaseName(archive);
	if (!HasExtension(imageName, ".gz") || !ValidGzipHeader(archive)) {
		return false;
	}

	imageName.erase(imageName.size() - 3);
	if (!IsDiskImage(imageName)) {
		imageName = GzipOriginalName(archive);
	}

	if (!IsDiskImage(imageName)) {
		return false;
	}

	std::string outputPath = directory + "/" + imageName;
	if (ExistingImage(outputPath)) {
		AddImage(images, outputPath);
		return true;
	}

	gzFile input = gzopen(archive.c_str(), "rb");
	if (!input) {
		return false;
	}

	std::string temporary = TemporaryPath(directory, imageName);
	FILE *output = fopen(temporary.c_str(), "wb");
	if (!output) {
		gzclose(input);
		return false;
	}

	unsigned char buffer[32768];
	bool ok = true;
	int bytesRead;
	while ((bytesRead = gzread(input, buffer, sizeof(buffer))) > 0) {
		if (fwrite(buffer, 1, (size_t)bytesRead, output) != (size_t)bytesRead) {
			ok = false;
			break;
		}
	}

	if (bytesRead < 0 || gzclose(input) != Z_OK) {
		ok = false;
	}

	if (fclose(output) != 0) {
		ok = false;
	}

	if (!ok || !ReplaceFile(temporary, outputPath)) {
		remove(temporary.c_str());
		return false;
	}

	AddImage(images, outputPath);

	return true;
}
} // namespace

bool IsArchiveFile(const char *filename)
{
	if (!filename) {
		return false;
	}

	std::string path(filename);

	return HasExtension(path, ".zip") || HasExtension(path, ".gz") ||
					HasExtension(path, ".tar") || HasExtension(path, ".tgz");
}

bool ExtractArchiveImages(const char *filename, std::vector<std::string> &images)
{
	if (!filename) {
		return false;
	}

	std::string archive(filename);
	std::string directory = PrepareOutputDirectory(archive);
	if (directory.empty()) {
		return false;
	}

	bool ok;
	if (HasExtension(archive, ".zip")) {
		ok = ExtractZip(archive, directory, images);
	} else if (HasExtension(archive, ".tar.gz") || HasExtension(archive, ".tgz")) {
		ok = ExtractTar(archive, directory, images, true);
	} else if (HasExtension(archive, ".tar")) {
		ok = ExtractTar(archive, directory, images, false);
	} else {  // .gz
		ok = ExtractGzip(archive, directory, images);
	}

	if (!ok) {
		WriteLog("WARNING: Could not process archive '%s'.\n", BaseName(archive).c_str());
	}

	return ok;
}
