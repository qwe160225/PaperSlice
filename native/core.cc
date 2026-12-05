#include "core.hh"
#include "images.hh"
#include <qpdf/Constants.h>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFJob.hh>
#include <qpdf/QPDFLogger.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <sys/stat.h>
#include <vector>

namespace {
long long file_size(std::string const& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) throw std::runtime_error("无法读取输出文件大小");
    return static_cast<long long>(st.st_size);
}

bool run_extract_job(std::string const& path, std::string const& password,
    std::string const& selection, std::string const& output, bool repair,
    bool lossless, std::function<void(int)> progress) {
    std::vector<std::string> args = {"paperslice", "--empty", "--pages", path,
        "--password=" + password, selection, "--", "--remove-unreferenced-resources=yes"};
    if (lossless) {
        args.insert(args.end(), {"--compress-streams=y", "--decode-level=generalized",
            "--object-streams=generate", "--recompress-flate", "--compression-level=9"});
    } else {
        args.push_back("--stream-data=preserve");
    }
    args.insert(args.end(), {"--progress", output});
    if (!repair) args.insert(args.begin() + 1, "--suppress-recovery");
    std::vector<char const*> argv;
    for (auto const& arg: args) argv.push_back(arg.c_str());
    argv.push_back(nullptr);
    QPDFJob job;
    auto logger = QPDFLogger::create();
    logger->setInfo(logger->discard());
    logger->setWarn(logger->discard());
    logger->setError(logger->discard());
    job.setLogger(logger);
    job.initializeFromArgv(argv.data());
    job.registerProgressReporter(progress);
    job.run();
    if (job.getExitCode() != 0 && job.getExitCode() != 3)
        throw std::runtime_error("QPDF 未能完成提取");
    return job.hasWarnings();
}

void replace_file(std::string const& from, std::string const& to) {
    if (std::rename(from.c_str(), to.c_str()) != 0)
        throw std::runtime_error("无法完成文件保存");
}

int map_progress(int percent, int start, int end) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    return start + (end - start) * percent / 100;
}

void write_lossless(QPDF& pdf, std::string const& output, std::function<void(int)> progress) {
    Pl_Flate::setCompressionLevel(9);
    QPDFWriter writer(pdf, output.c_str());
    writer.setCompressStreams(true);
    writer.setDecodeLevel(qpdf_dl_generalized);
    writer.setRecompressFlate(true);
    writer.setObjectStreamMode(qpdf_o_generate);
    writer.registerProgressReporter(std::make_shared<QPDFWriter::FunctionProgressReporter>(progress));
    writer.write();
}
}

int page_count(std::string const& path, std::string const& password, bool repair) {
    QPDF pdf;
    pdf.setAttemptRecovery(repair);
    pdf.setSuppressWarnings(true);
    pdf.processFile(path.c_str(), password.c_str());
    return static_cast<int>(QPDFPageDocumentHelper(pdf).getAllPages().size());
}

bool extract_pages(std::string const& path, std::string const& password,
    std::string const& selection, std::string const& output, int expected,
    bool repair, CompressOptions const& options, std::function<void(int)> progress,
    ExtractStats* stats) {
    ExtractStats local;
    ExtractStats& info = stats ? *stats : local;
    info = ExtractStats();
    if (path == output) throw std::runtime_error("不得覆盖源文件");
    bool warnings = false;
    {
        QPDF source;
        source.setAttemptRecovery(repair);
        source.setSuppressWarnings(true);
        source.processFile(path.c_str(), password.c_str());
        if (static_cast<int>(QPDFPageDocumentHelper(source).getAllPages().size()) != expected)
            throw std::runtime_error("源文件已发生变化，请重新选择文件");
        if (!source.allowModifyAssembly() && !source.ownerPasswordMatched())
            throw std::runtime_error("此 PDF 不允许重组页面，请使用所有者密码");
        warnings = !source.getWarnings().empty();
    }
    if (options.kind <= 0) {
        bool job_warnings = run_extract_job(path, password, selection, output, repair, false, progress);
        return warnings || job_warnings;
    }

    std::string preserved = output + ".prv";
    std::string packed = output + ".img";
    struct Cleanup {
        std::string a, b;
        ~Cleanup() { std::remove(a.c_str()); std::remove(b.c_str()); }
    } cleanup{preserved, packed};

    // Stage 1: extract selected pages with streams preserved.
    bool preserve_warnings = run_extract_job(path, password, selection, preserved, repair, false,
        [&](int p){ progress(map_progress(p, 0, options.kind >= 2 ? 35 : 30)); });
    info.plain_size = file_size(preserved);

    auto keep_plain = [&](int mode) {
        replace_file(preserved, output);
        info.mode = mode;
        info.compressed_size = info.plain_size;
        return warnings || preserve_warnings;
    };

    if (options.kind == 1) {
        bool pack_warnings = false;
        try {
            pack_warnings = run_extract_job(path, password, selection, packed, repair, true,
                [&](int p){ progress(map_progress(p, 30, 100)); });
        } catch (std::exception const&) {
            progress(100);
            return keep_plain(3);
        }
        info.compressed_size = file_size(packed);
        if (info.plain_size <= info.compressed_size) return keep_plain(2);
        replace_file(packed, output);
        info.mode = 1;
        return warnings || pack_warnings;
    }

    // Stage 2: image pass on the preserved extract, then lossless structure write.
    ImagePassStats images;
    bool pack_warnings = false;
    try {
        QPDF pdf;
        pdf.setSuppressWarnings(true);
        pdf.processFile(preserved.c_str(), "");
        compress_images(pdf, options.dpi, options.quality,
            [&](int done, int total) {
                int pct = total <= 0 ? 85 : 35 + 50 * done / total;
                if (pct > 85) pct = 85;
                progress(pct);
            }, &images);
        QPDFPageDocumentHelper(pdf).removeUnreferencedResources();
        write_lossless(pdf, packed, [&](int p){ progress(map_progress(p, 85, 100)); });
        pack_warnings = !pdf.getWarnings().empty();
    } catch (std::exception const&) {
        progress(100);
        info.images_recompressed = images.recompressed;
        info.images_skipped = images.skipped;
        return keep_plain(3);
    }
    info.images_recompressed = images.recompressed;
    info.images_skipped = images.skipped;
    info.compressed_size = file_size(packed);
    if (info.plain_size <= info.compressed_size) return keep_plain(2);
    replace_file(packed, output);
    info.mode = 1;
    progress(100);
    return warnings || pack_warnings;
}
