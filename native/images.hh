#pragma once
#include <functional>
#include <qpdf/QPDF.hh>

struct ImagePassStats {
    int recompressed = 0;
    int skipped = 0;
    int thumbs_removed = 0;
    int deduped = 0;
};

// Mutate pdf in place: downsample/re-encode eligible images, drop /Thumb, hash-dedupe
// identical streams. progress(done, total) is called frequently and must remain
// exception-safe so cancellation can propagate. Never upscales; skips images already
// at or below target_dpi; keeps a re-encode only when it is at least 10% smaller.
void compress_images(QPDF& pdf, int target_dpi, int jpeg_quality,
    std::function<void(int done, int total)> progress, ImagePassStats* stats = nullptr);
