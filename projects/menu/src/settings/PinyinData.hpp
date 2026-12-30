#pragma once

#include <string>

namespace switchu::pinyin {

// Return a null-terminated UTF-8 string of Hanzi candidates for an exact,
// lower-case, tone-less pinyin syllable (e.g. "you"), ordered by frequency.
// Returns nullptr when the syllable has no mapping.
const char* candidatesFor(const std::string& syllable);

} // namespace switchu::pinyin
