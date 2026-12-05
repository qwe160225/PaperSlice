#pragma once
#include <string>
#include <functional>
// kind: 0 = off, 1 = lossless structure only, 2 = image downsample + JPEG + lossless write.
struct CompressOptions {
    int kind = 0;
    int dpi = 180;
    int quality = 80;
};
// mode: 0 = off, 1 = compressed output kept, 2 = no gain so the plain output was kept,
// 3 = compressed output kept but the plain comparison pass failed (sizes unknown).
struct ExtractStats {
    int mode = 0;
    long long compressed_size = -1;
    long long plain_size = -1;
    int images_recompressed = 0;
    int images_skipped = 0;
};
int page_count(std::string const& path, std::string const& password, bool repair);
bool extract_pages(std::string const& path, std::string const& password,
    std::string const& selection, std::string const& output, int expected,
    bool repair, CompressOptions const& options, std::function<void(int)> progress,
    ExtractStats* stats = nullptr);
