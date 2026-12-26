#include "core/ConfigCleanup.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace switchu::config {
namespace {

constexpr const char* kRoot = "sdmc:/config/SwitchU";
constexpr const char* kReadmeName = "目录说明.txt";

bool endsWith(const std::string& s, const char* suffix) {
    const std::string suf(suffix);
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

bool startsWith(const std::string& s, const char* prefix) {
    const std::string pre(prefix);
    return s.size() >= pre.size() && s.compare(0, pre.size(), pre) == 0;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool shouldRemove(const std::string& name) {
    const std::string lo = lower(name);
    // Never touch user configuration or the readme.
    if (name == kReadmeName || lo == "http_proxy.txt") return false;
    // Log files (menu/daemon/manager current + rotated archives, old log*.txt).
    if (endsWith(lo, ".log")) return true;
    if (startsWith(lo, "log") && endsWith(lo, ".txt")) return true;
    // Temp / backup files left by atomic saves.
    if (endsWith(lo, ".tmp") || endsWith(lo, ".bak")) return true;
    // Obsolete debug / soak / old-plugin markers.
    static const char* kObsolete[] = {
        "last_gfx_fail.txt", "home_settle_ms", "ft_capture_remount.txt",
        "ft_viewer_reclaim", "ft_light_force", "ft_headroom_ready",
        "mem_inventory", "leave_frame.bin", "manager-relaunch-needed",
        "mtp_enable",
    };
    for (const char* o : kObsolete) {
        if (lo == o) return true;
    }
    if (startsWith(lo, "mem_inventory")) return true;
    return false;
}

void writeReadmeIfMissing() {
    const std::string path = std::string(kRoot) + "/" + kReadmeName;
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) return;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out <<
        "SwitchU 配置目录说明\n"
        "====================\n"
        "\n"
        "【图片与图片设置】全部在 steamgriddb 文件夹里，每个游戏一个子文件夹：\n"
        "  steamgriddb/<游戏16位TitleID>/\n"
        "    icon.img        图标\n"
        "    poster.img      海报\n"
        "    gridwide.img    宽海报\n"
        "    hero.img        头图\n"
        "    logo.img        标志\n"
        "    slot_<列>x<行>.img  自定义格子尺寸（如 slot_4x2.img）的图片\n"
        "    gridsquare.img  方形封面 / 自定义方形图片\n"
        "    rail.img        侧边栏图片\n"
        "    metadata.json   该游戏的图片选择、裁剪位置、缩放等图片设置\n"
        "    *.rgba-cache    图片解码缓存（自动生成，可安全删除，会重新生成）\n"
        "\n"
        "【其它文件/文件夹】\n"
        "  layout.json         桌面布局：图标位置、大小、桌面行列数\n"
        "  folders.json        文件夹以及里面包含的游戏\n"
        "  settings.json       基本设置；config.json 主题/外观等设置\n"
        "  applist.bin         已安装游戏列表缓存（自动生成）\n"
        "  control_cache/      游戏名称与原始图标缓存（自动生成，可删）\n"
        "  steamgriddb/        所有游戏图片与图片设置（见上）\n"
        "  themes/ widgets/    主题和桌面小组件\n"
        "  folder_peeks/ customize/ icon_pack_previews/ community_preview_cache/ cache/\n"
        "                      各类预览与下载缓存（可删，会自动重建）\n"
        "  gifts.json gift.img gift.json  礼物包装设置与自定义图片\n"
        "  mtp_on              设置里开启了后台 MTP 时存在；关闭 MTP 会删除\n"
        "  http_proxy.txt      可选 HTTP 代理，一行地址，例如 http://192.168.1.10:7890\n"
        "  mtp_on / 本说明文件 之外不需要手动修改，日志和临时文件已自动清理。\n";
}

} // namespace

void runConfigCleanup() {
    std::error_code ec;
    std::filesystem::create_directories(kRoot, ec);
    std::error_code dec;
    for (std::filesystem::directory_iterator it(kRoot, dec), end; !dec && it != end; it.increment(dec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        const std::string name = it->path().filename().string();
        if (!shouldRemove(name)) continue;
        std::error_code rec;
        std::filesystem::remove(it->path(), rec);
    }
    // Widgets temp file.
    std::error_code wec;
    std::filesystem::remove(std::string(kRoot) + "/widgets/widgets.tmp", wec);
    writeReadmeIfMissing();
}

} // namespace switchu::config
