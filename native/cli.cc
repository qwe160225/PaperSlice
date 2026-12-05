#include "core.hh"
#include <iostream>
int main(int argc, char** argv) {
    try {
        if (argc < 3) return 2;
        std::string pass = argc > 5 ? argv[5] : "";
        bool repair = false;
        CompressOptions options;
        if (std::string(argv[1]) == "count") {
            pass = argc > 3 ? argv[3] : "";
            repair = argc > 4 && std::string(argv[4]) == "repair";
            std::cout << page_count(argv[2], pass, repair) << '\n';
            return 0;
        }
        if (argc < 5) return 2;
        for (int i = 6; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "repair") repair = true;
            else if (arg == "compress") options.kind = 1;
            else if (arg == "images") {
                options.kind = 2;
                if (i + 1 < argc) options.dpi = std::stoi(argv[++i]);
                if (i + 1 < argc) options.quality = std::stoi(argv[++i]);
            }
        }
        ExtractStats stats;
        bool warning = extract_pages(argv[2], pass, argv[3], argv[4],
            page_count(argv[2], pass, repair), repair, options, [](int){}, &stats);
        std::cout << (warning ? "warning" : "ok");
        if (options.kind > 0) {
            std::cout << " mode=" << (options.kind >= 2 ? "images" : "lossless");
            if (options.kind >= 2)
                std::cout << " dpi=" << options.dpi << " quality=" << options.quality;
            std::cout << " kept=" << stats.mode
                << " compressed=" << stats.compressed_size
                << " plain=" << stats.plain_size;
            if (options.kind >= 2)
                std::cout << " recompressed=" << stats.images_recompressed
                    << " skipped=" << stats.images_skipped;
        }
        std::cout << '\n';
        return 0;
    } catch (std::exception const& e) { std::cerr << e.what() << '\n'; return 2; }
}
