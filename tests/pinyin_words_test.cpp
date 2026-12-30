#include "settings/PinyinData.hpp"
#include <cassert>
#include <string_view>

int main() {
    using namespace switchu::pinyin;
    auto first = [](const char* input, std::string_view word, int consumed) {
        const auto phrases = phrasesFor(input);
        assert(!phrases.empty() && phrases[0].text == word && phrases[0].consumed == consumed);
    };
    first("youxi", "游戏", 5);
    first("youxiji", "游戏机", 7);
    first("zhongguo", "中国", 8);
    first("wenjianjia", "文件夹", 10);
    first("nihaoshijie", "你好", 5);
    first("wjj", "文件夹", 3);
    assert(phrasesFor("you").empty());
    assert(phrasesFor("z").empty());
    assert(phrasesFor(std::string(33, 'x')).empty());
    bool found = false;
    for (const auto& p : phrasesFor("youyong")) found |= p.text == "游泳";
    assert(found);
}
