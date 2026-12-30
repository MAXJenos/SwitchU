#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace switchu::pinyin {

// Return a null-terminated UTF-8 string of Hanzi candidates for an exact,
// lower-case, tone-less pinyin syllable (e.g. "you"), ordered by frequency.
// Returns nullptr when the syllable has no mapping.
const char* candidatesFor(const std::string& syllable);

struct Phrase {
    std::string_view text; // points into the static dictionary
    int consumed;
};
std::vector<Phrase> phrasesFor(const std::string& input);

// Return a newline-separated list of common words starting with the given
// Hanzi codepoint, ordered by frequency. Returns nullptr when none exist.
const char* associationsForChar(std::uint32_t firstCodepoint);

} // namespace switchu::pinyin
