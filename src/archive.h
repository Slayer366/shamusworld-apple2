#ifndef __ARCHIVE_H__
#define __ARCHIVE_H__

#include <string>
#include <vector>

bool IsArchiveFile(const char *filename);
bool ExtractArchiveImages(const char *filename, std::vector<std::string> &images);

#endif
