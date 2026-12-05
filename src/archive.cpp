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

static unsigned long long HashString(const std::string &value)
{
	unsigned long long hash = 1469598103934665603ULL;
	for (size_t i = 0; i < value.size(); ++i) {
		hash ^= (unsigned char)value[i];
		hash *= 1099511628211ULL;
	}

	return hash;
}

static bool Fingerprint(const std::string &path, unsigned long long &hash)
{
	FILE *file = fopen(path.c_str(), "rb");
	if (!file) {
		return false;
	}

	hash = 1469598103934665603ULL;
	unsigned char buffer[16384];
	size_t count;

	while ((count = fread(buffer, 1, sizeof(buffer), file)) != 0)
		for (size_t i = 0; i < count; ++i) {
			hash ^= buffer[i];
			hash *= 1099511628211ULL;
		}

	bool ok = !ferror(file);
	fclose(file);

	return ok;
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

static int PathStat(const char *path, struct stat *st)
{
	return lstat(path, st);
}

static std::string PrepareOutputDirectory(const std::string &archive)
{
	std::string directory = ParentDirectory(archive) + "/.swunzipped";
	struct stat st;

	if (PathStat(directory.c_str(), &st) != 0) {
		if (mkdir(directory.c_str(), 0775) != 0 && errno != EEXIST) {
			WriteLog("WARNING: Could not create .swunzipped directory (errno %d).\n", errno);
			return "";
		}
	}

	if (PathStat(directory.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
		WriteLog("WARNING: .swunzipped is not an accessible directory.\n");
		return "";
	}

	if ((st.st_mode & 0775) != 0775 &&
		(chmod(directory.c_str(), (st.st_mode & 07777) | 0775) != 0 ||
		 PathStat(directory.c_str(), &st) != 0 || (st.st_mode & 0775) != 0775))
	{
		WriteLog("WARNING: Could not set .swunzipped permissions to at least 775.\n");
	}

	return directory;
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

static std::string MetadataPath(const std::string &directory, const char *prefix, const std::string &key)
{
	char name[48];
	snprintf(name, sizeof(name), ".%s-%016llX", prefix, HashString(key));

	return directory + "/" + name;
}

static bool ReadMetadata(const std::string &path, unsigned long long &value)
{
	FILE *file = fopen(path.c_str(), "r");
	if (!file) {
		return false;
	}

	char text[32] = {};
	bool ok = fgets(text, sizeof(text), file) != NULL;
	fclose(file);

	return ok && sscanf(text, "%16llx", &value) == 1;
}

static bool WriteMetadata(const std::string &path, unsigned long long value)
{
	FILE *file = fopen(path.c_str(), "w");
	if (!file) {
		return false;
	}

	bool ok = fprintf(file, "%016llX\n", value) > 0;
	if (fclose(file) != 0) {
		ok = false;
	}

	return ok;
}

static bool IsUnchangedArchive(const std::string &directory, const std::string &archive, unsigned long long fingerprint)
{
	unsigned long long saved;
	return ReadMetadata(MetadataPath(directory, "archive", archive), saved) && saved == fingerprint;
}

static bool ImageBelongsToArchive(const std::string &directory, const std::string &imageName, const std::string &archive)
{
	unsigned long long saved;
	return ReadMetadata(MetadataPath(directory, "owner", imageName), saved) && saved == HashString(archive);
}

static bool SaveImageOwner(const std::string &directory, const std::string &imageName, const std::string &archive)
{
	return WriteMetadata(MetadataPath(directory, "owner", imageName), HashString(archive));
}

static bool ReplaceFile(const std::string &temporary, const std::string &destination)
{
	if (rename(temporary.c_str(), destination.c_str()) == 0) {
		return true;
	}

	remove(temporary.c_str());

	return false;
}

static std::string TemporaryPath(const std::string &directory, const std::string &imageName)
{
	char name[40];
	snprintf(name, sizeof(name), ".swtmp-%016llX", HashString(imageName));
	return directory + "/" + name;
}

static bool PrepareImage(const std::string &directory, const std::string &archive,
	const std::string &imageName, bool unchanged, std::string &outputPath, bool &overwriting)
{
	outputPath = directory + "/" + imageName;
	struct stat st;
	bool exists = PathStat(outputPath.c_str(), &st) == 0 && S_ISREG(st.st_mode);
	bool owned = ImageBelongsToArchive(directory, imageName, archive);
	overwriting = exists && !owned;

	if (unchanged && owned && exists) {
		return false; // Already extracted; reuse it.
	}

	return true;
}

static void AddImage(std::vector<std::string> &images, const std::string &path)
{
	for (size_t i = 0; i < images.size(); ++i)
		if (images[i] == path) {
			return;
		}
	images.push_back(path);
}

static bool ExtractZip(const std::string &archive, const std::string &directory, std::vector<std::string> &images)
{
	zip_t *zip = zip_open(archive.c_str(), ZIP_RDONLY, NULL);
	if (!zip) {
		return false;
	}

	unsigned long long fingerprint = 0;
	bool haveFingerprint = Fingerprint(archive, fingerprint);
	bool unchanged = haveFingerprint && IsUnchangedArchive(directory, archive, fingerprint);
	bool allExtracted = haveFingerprint;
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

		std::string outputPath;
		bool overwriting = false;
		bool extract = PrepareImage(directory, archive, imageName, unchanged, outputPath, overwriting);

		if (!extract) {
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

		if (overwriting) {
			WriteLog("ARCHIVE: Overwrote '%s' in .swunzipped with the version from '%s'.\n", imageName.c_str(), BaseName(archive).c_str());
		}

		if (!SaveImageOwner(directory, imageName, archive)) {
			allExtracted = false;
		}

		AddImage(images, outputPath);
	}

	if (zip_close(zip) != 0) {
		zip_discard(zip);
		allExtracted = false;
	}

	if (allExtracted && haveFingerprint) {
		allExtracted = WriteMetadata(MetadataPath(directory, "archive", archive), fingerprint);
	}

	if (!allExtracted) {
		WriteLog("WARNING: One or more disk images in ZIP '%s' could not be processed.\n", BaseName(archive).c_str());
	}

	return true;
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
	if (!HasExtension(imageName, ".gz")) {
		return false;
	}

	imageName.erase(imageName.size() - 3);
	if (!IsDiskImage(imageName)) {
		imageName = GzipOriginalName(archive);
	}

	if (!IsDiskImage(imageName)) {
		return false;
	}

	unsigned long long fingerprint = 0;
	if (!Fingerprint(archive, fingerprint)) {
		return false;
	}

	bool unchanged = IsUnchangedArchive(directory, archive, fingerprint);
	std::string outputPath;
	bool overwriting = false;

	if (!PrepareImage(directory, archive, imageName, unchanged, outputPath, overwriting)) {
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

	if (overwriting) {
		WriteLog("ARCHIVE: Overwrote '%s' in .swunzipped with the version from '%s'.\n", imageName.c_str(), BaseName(archive).c_str());
	}

	if (!SaveImageOwner(directory, imageName, archive) || !WriteMetadata(MetadataPath(directory, "archive", archive), fingerprint)) {
		WriteLog("WARNING: Could not save GZIP extraction information for '%s'.\n", BaseName(archive).c_str());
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
	return HasExtension(path, ".zip") || HasExtension(path, ".gz");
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

	bool ok = HasExtension(archive, ".zip") ? ExtractZip(archive, directory, images) : ExtractGzip(archive, directory, images);
	if (!ok) {
		WriteLog("WARNING: Could not process archive '%s'.\n", BaseName(archive).c_str());
	}

	return ok;
}
