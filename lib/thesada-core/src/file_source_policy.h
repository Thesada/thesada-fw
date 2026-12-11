// thesada-fw - file_source_policy.h
// Maps the HTTP /api/file(s) source= selector onto a Shell path, so the route
// resolves its filesystem through Shell::resolveFS like the fs.* commands.
// Pure, host-tested.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdio.h>
#include <string.h>

enum FileSource { FILE_SOURCE_SD = 0, FILE_SOURCE_LITTLEFS, FILE_SOURCE_SCRIPTS };

// The mount prefix SDModule registers for either card bus.
#define FILE_SOURCE_SD_PREFIX "/sd"

// in: source= value, nullptr when absent. out: the source, sd unless named.
inline FileSource fileSourceParse(const char* src) {
  if (src && strcmp(src, "littlefs") == 0) return FILE_SOURCE_LITTLEFS;
  if (src && strcmp(src, "scripts") == 0) return FILE_SOURCE_SCRIPTS;
  return FILE_SOURCE_SD;
}

// in: source, a pathSafe path ("/" for a root listing), out buffer.
// out: false when out cannot hold it. out holds the path the Shell routes:
// sd under the /sd prefix, scripts under /scripts, littlefs as given.
inline bool fileSourceShellPath(FileSource s, const char* path, char* out, size_t cap) {
  if (!path || !out || cap == 0) return false;
  const char* pre = s == FILE_SOURCE_SD ? FILE_SOURCE_SD_PREFIX
                  : s == FILE_SOURCE_SCRIPTS ? "/scripts" : "";
  const bool root = *pre && strcmp(path, "/") == 0;
  const int n = root ? snprintf(out, cap, "%s", pre) : snprintf(out, cap, "%s%s", pre, path);
  return n >= 0 && (size_t)n < cap;
}

// in: source, whether resolveFS gave LittleFS. out: true when that fs serves
// the source. An sd path with no card mounted must not fall through to LittleFS.
inline bool fileSourceServed(FileSource s, bool resolvedLittleFS) {
  return s != FILE_SOURCE_SD || !resolvedLittleFS;
}
