#include "images.hh"
#include <qpdf/Buffer.hh>
#include <qpdf/Pl_Buffer.hh>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/Constants.h>
#include <qpdf/QPDFMatrix.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <algorithm>
#include <cmath>
#include <csetjmp>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <jpeglib.h>

namespace {
constexpr long long kMaxRawBytes = 64LL * 1024 * 1024;

// QPDF 12 may store dictionary values as ot_reference wrappers. isArray()/isStream()
// follow those wrappers, but getArrayItem()/getDict() often do not. Resolve via the
// owning document so we always operate on the real object.
QPDFObjectHandle deref(QPDFObjectHandle obj) {
    if (!obj.isInitialized() || !obj.isIndirect()) return obj;
    if (auto* q = obj.getOwningQPDF()) {
        auto resolved = q->getObject(obj.getObjGen());
        if (resolved.isInitialized()) return resolved;
    }
    return obj;
}

QPDFObjectHandle skey(QPDFObjectHandle const& obj, char const* key) {
    auto o = deref(obj);
    if (o.isStream()) return o.getDict().getKey(key);
    return o.getKey(key);
}
bool shas(QPDFObjectHandle const& obj, char const* key) {
    auto o = deref(obj);
    if (o.isStream()) return o.getDict().hasKey(key);
    return o.hasKey(key);
}
void sreplace(QPDFObjectHandle& obj, char const* key, QPDFObjectHandle value) {
    auto o = deref(obj);
    if (o.isStream()) o.getDict().replaceKey(key, value);
    else o.replaceKey(key, value);
}


struct JpegError {
    jpeg_error_mgr pub{};
    jmp_buf jump{};
    char message[JMSG_LENGTH_MAX]{};
};

void jpeg_error_exit(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegError*>(cinfo->err);
    cinfo->err->format_message(cinfo, err->message);
    longjmp(err->jump, 1);
}

JpegError* set_jpeg_error(jpeg_common_struct* cinfo) {
    auto* err = new JpegError();
    cinfo->err = jpeg_std_error(&err->pub);
    err->pub.error_exit = jpeg_error_exit;
    return err;
}

std::vector<std::string> filter_names(QPDFObjectHandle const& image) {
    std::vector<std::string> names;
    auto filter = skey(image, "/Filter");
    if (filter.isName()) names.push_back(filter.getName());
    else if (filter.isArray()) {
        for (int i = 0; i < filter.getArrayNItems(); ++i) {
            auto item = filter.getArrayItem(i);
            if (item.isName()) names.push_back(item.getName());
        }
    }
    return names;
}

bool has_filter(std::vector<std::string> const& names, char const* want) {
    return std::find(names.begin(), names.end(), want) != names.end();
}

bool is_color_key_mask(QPDFObjectHandle const& image) {
    auto mask = skey(image, "/Mask");
    return mask.isArray();
}

// Returns components (1 or 3) or 0 if unsupported. ICCBased/CalRGB are supported
// and the original ColorSpace object is left untouched by the caller.
int supported_components(QPDFObjectHandle const& image) {
    auto cs = deref(skey(image, "/ColorSpace"));
    if (cs.isName()) {
        auto n = cs.getName();
        if (n == "/DeviceGray") return 1;
        if (n == "/DeviceRGB") return 3;
        return 0;
    }
    if (!cs.isArray() || cs.getArrayNItems() < 1 || !cs.getArrayItem(0).isName()) return 0;
    auto n = cs.getArrayItem(0).getName();
    if (n == "/CalRGB") return 3;
    if (n == "/ICCBased" && cs.getArrayNItems() >= 2) {
        auto profile = cs.getArrayItem(1);
        auto channels = skey(profile, "/N");
        if (channels.isInteger()) {
            auto v = channels.getIntValue();
            if (v == 1) return 1;
            if (v == 3) return 3;
        }
        auto alt = skey(profile, "/Alternate");
        if (alt.isNameAndEquals("/DeviceGray")) return 1;
        if (alt.isNameAndEquals("/DeviceRGB")) return 3;
    }
    return 0;
}

std::string skip_reason(QPDFObjectHandle const& image) {
    if (!image.isStream()) return "not-stream";
    if (skey(image, "/ImageMask").isBool() && skey(image, "/ImageMask").getBoolValue())
        return "imagemask";
    auto bpc = skey(image, "/BitsPerComponent");
    if (!bpc.isInteger() || bpc.getIntValue() != 8) return "bpc";
    if (is_color_key_mask(image)) return "colorkey";
    auto filters = filter_names(image);
    if (has_filter(filters, "/JBIG2Decode")) return "jbig2";
    if (has_filter(filters, "/CCITTFaxDecode")) return "ccitt";
    if (has_filter(filters, "/JPXDecode")) return "jpx";
    if (supported_components(image) == 0) return "colorspace";
    auto w = skey(image, "/Width");
    auto h = skey(image, "/Height");
    if (!w.isInteger() || !h.isInteger() || w.getIntValue() < 1 || h.getIntValue() < 1)
        return "size";
    int comp = supported_components(image);
    long long raw = 1LL * w.getIntValue() * h.getIntValue() * comp;
    if (raw > kMaxRawBytes) return "too-large";
    return {};
}

QPDFObjectHandle lookup_xobject(QPDFObjectHandle resources, std::string const& name) {
    resources = deref(resources);
    if (!resources.isDictionary()) return QPDFObjectHandle();
    auto xobj = deref(resources.getKey("/XObject"));
    if (!xobj.isDictionary() || !xobj.hasKey(name)) return QPDFObjectHandle();
    return deref(xobj.getKey(name));
}

QPDFObjectHandle resources_of(QPDFObjectHandle obj, QPDFObjectHandle fallback) {
    if (obj.isDictionary() && shas(obj, "/Resources") && skey(obj, "/Resources").isDictionary())
        return skey(obj, "/Resources");
    if (obj.isStream()) {
        auto res = skey(obj, "/Resources");
        if (res.isDictionary()) return res;
    }
    return fallback;
}

QPDFMatrix matrix_of_form(QPDFObjectHandle form, QPDFMatrix const& parent) {
    QPDFMatrix ctm = parent;
    auto m = skey(form, "/Matrix");
    if (m.isArray() && m.getArrayNItems() >= 6) {
        QPDFMatrix fm(
            m.getArrayItem(0).getNumericValue(), m.getArrayItem(1).getNumericValue(),
            m.getArrayItem(2).getNumericValue(), m.getArrayItem(3).getNumericValue(),
            m.getArrayItem(4).getNumericValue(), m.getArrayItem(5).getNumericValue());
        ctm.concat(fm);
    }
    return ctm;
}

void record_dpi(std::map<QPDFObjGen, double>& dpi, QPDFObjectHandle image, QPDFMatrix const& ctm) {
    if (!image.isStream()) return;
    auto w = skey(image, "/Width");
    auto h = skey(image, "/Height");
    if (!w.isInteger() || !h.isInteger()) return;
    double placed_w = std::hypot(ctm.a, ctm.b);
    double placed_h = std::hypot(ctm.c, ctm.d);
    if (placed_w < 0.01 || placed_h < 0.01) return;
    double sx = w.getIntValue() / (placed_w / 72.0);
    double sy = h.getIntValue() / (placed_h / 72.0);
    double value = std::max(sx, sy);
    auto og = image.getObjGen();
    auto it = dpi.find(og);
    if (it == dpi.end() || value > it->second) dpi[og] = value;
}

void walk_contents(QPDFObjectHandle owner, QPDFObjectHandle resources, QPDFMatrix ctm,
    bool is_page, std::map<QPDFObjGen, double>& dpi,
    std::set<std::pair<QPDFObjGen, std::string>>& visiting);

struct Walker : QPDFObjectHandle::ParserCallbacks {
    QPDFObjectHandle resources;
    QPDFMatrix ctm;
    std::vector<QPDFMatrix> stack;
    std::vector<QPDFObjectHandle> operands;
    std::map<QPDFObjGen, double>* dpi;
    std::set<std::pair<QPDFObjGen, std::string>>* visiting;
    void handleObject(QPDFObjectHandle obj) override {
        if (!obj.isOperator()) { operands.push_back(obj); return; }
        auto op = obj.getOperatorValue();
        if (op == "q") stack.push_back(ctm);
        else if (op == "Q") { if (!stack.empty()) { ctm = stack.back(); stack.pop_back(); } }
        else if (op == "cm" && operands.size() >= 6) {
            QPDFMatrix m(
                operands[0].getNumericValue(), operands[1].getNumericValue(),
                operands[2].getNumericValue(), operands[3].getNumericValue(),
                operands[4].getNumericValue(), operands[5].getNumericValue());
            ctm.concat(m);
        } else if (op == "Do" && !operands.empty() && operands.back().isName()) {
            auto name = operands.back().getName();
            auto x = lookup_xobject(resources, name);
            if (x.isStream() && skey(x, "/Subtype").isNameAndEquals("/Image")) {
                record_dpi(*dpi, x, ctm);
            } else if (x.isStream() && skey(x, "/Subtype").isNameAndEquals("/Form")) {
                auto key = std::make_pair(x.getObjGen(), QPDFMatrix(ctm).unparse());
                if (visiting->insert(key).second) {
                    walk_contents(x, resources_of(x, resources), matrix_of_form(x, ctm),
                        false, *dpi, *visiting);
                }
            }
        }
        operands.clear();
    }
    void handleEOF() override {}
};

void walk_contents(QPDFObjectHandle owner, QPDFObjectHandle resources, QPDFMatrix ctm,
    bool is_page, std::map<QPDFObjGen, double>& dpi,
    std::set<std::pair<QPDFObjGen, std::string>>& visiting) {
    Walker walker;
    walker.resources = resources;
    walker.ctm = ctm;
    walker.dpi = &dpi;
    walker.visiting = &visiting;
    try {
        if (is_page) owner.parsePageContents(&walker);
        else owner.parseAsContents(&walker);
    } catch (...) {
        throw;
    }
}

double fallback_dpi(QPDFObjectHandle page, QPDFObjectHandle image) {
    auto box = deref(QPDFPageObjectHelper(page).getAttribute("/MediaBox", true));
    if (!box.isArray() || box.getArrayNItems() < 4)
        box = deref(QPDFPageObjectHelper(page).getAttribute("/CropBox", true));
    if (!box.isArray() || box.getArrayNItems() < 4) return 0;
    double wpt = std::abs(box.getArrayItem(2).getNumericValue() - box.getArrayItem(0).getNumericValue());
    double hpt = std::abs(box.getArrayItem(3).getNumericValue() - box.getArrayItem(1).getNumericValue());
    auto w = skey(image, "/Width");
    auto h = skey(image, "/Height");
    if (!w.isInteger() || !h.isInteger() || wpt < 1 || hpt < 1) return 0;
    return std::max(w.getIntValue() / (wpt / 72.0), h.getIntValue() / (hpt / 72.0));
}

struct Raster {
    std::vector<unsigned char> pixels;
    int width = 0;
    int height = 0;
    int components = 0;
};

void area_average(Raster const& src, Raster& dst) {
    dst.pixels.assign(static_cast<size_t>(dst.width) * dst.height * dst.components, 0);
    if (dst.width <= 0 || dst.height <= 0) return;
    for (int y = 0; y < dst.height; ++y) {
        int y0 = y * src.height / dst.height;
        int y1 = std::max(y0 + 1, (y + 1) * src.height / dst.height);
        y1 = std::min(y1, src.height);
        for (int x = 0; x < dst.width; ++x) {
            int x0 = x * src.width / dst.width;
            int x1 = std::max(x0 + 1, (x + 1) * src.width / dst.width);
            x1 = std::min(x1, src.width);
            for (int c = 0; c < dst.components; ++c) {
                unsigned long sum = 0;
                int count = 0;
                for (int yy = y0; yy < y1; ++yy) {
                    auto* row = src.pixels.data() + (static_cast<size_t>(yy) * src.width + x0) * src.components + c;
                    for (int xx = x0; xx < x1; ++xx) {
                        sum += *row;
                        row += src.components;
                        ++count;
                    }
                }
                dst.pixels[(static_cast<size_t>(y) * dst.width + x) * dst.components + c] =
                    static_cast<unsigned char>(count ? (sum + count / 2) / count : 0);
            }
        }
    }
}

bool decode_jpeg(unsigned char const* data, size_t size, int want_w, int want_h, Raster& out) {
    jpeg_decompress_struct cinfo{};
    JpegError* err = set_jpeg_error(reinterpret_cast<jpeg_common_struct*>(&cinfo));
    if (setjmp(err->jump)) {
        std::string msg = err->message;
        jpeg_destroy_decompress(&cinfo);
        delete err;
        throw std::runtime_error(msg.empty() ? "JPEG 解码失败" : msg);
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, const_cast<unsigned char*>(data), static_cast<unsigned long>(size));
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        delete err;
        return false;
    }
    if (cinfo.num_components == 1) cinfo.out_color_space = JCS_GRAYSCALE;
    else cinfo.out_color_space = JCS_RGB;
    int denom = 1;
    for (int d : {8, 4, 2}) {
        if (static_cast<int>(cinfo.image_width / d) >= want_w
            && static_cast<int>(cinfo.image_height / d) >= want_h) denom = d;
    }
    cinfo.scale_num = 1;
    cinfo.scale_denom = denom;
    jpeg_start_decompress(&cinfo);
    out.width = static_cast<int>(cinfo.output_width);
    out.height = static_cast<int>(cinfo.output_height);
    out.components = static_cast<int>(cinfo.output_components);
    out.pixels.resize(static_cast<size_t>(out.width) * out.height * out.components);
    unsigned char* slot = out.pixels.data();
    int row = out.width * out.components;
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW rows[1] = { slot + static_cast<size_t>(cinfo.output_scanline) * row };
        jpeg_read_scanlines(&cinfo, rows, 1);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    delete err;
    return true;
}

std::string encode_jpeg(Raster const& src, int quality) {
    jpeg_compress_struct cinfo{};
    JpegError* err = set_jpeg_error(reinterpret_cast<jpeg_common_struct*>(&cinfo));
    unsigned char* outbuf = nullptr;
    unsigned long outsize = 0;
    if (setjmp(err->jump)) {
        std::string msg = err->message;
        jpeg_destroy_compress(&cinfo);
        if (outbuf) std::free(outbuf);
        delete err;
        throw std::runtime_error(msg.empty() ? "JPEG 编码失败" : msg);
    }
    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo, &outbuf, &outsize);
    cinfo.image_width = src.width;
    cinfo.image_height = src.height;
    cinfo.input_components = src.components;
    cinfo.in_color_space = src.components == 1 ? JCS_GRAYSCALE : JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, quality, TRUE);
    jpeg_start_compress(&cinfo, TRUE);
    int row = src.width * src.components;
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW rows[1] = { const_cast<unsigned char*>(
            src.pixels.data() + static_cast<size_t>(cinfo.next_scanline) * row) };
        jpeg_write_scanlines(&cinfo, rows, 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    delete err;
    std::string result(reinterpret_cast<char*>(outbuf), reinterpret_cast<char*>(outbuf) + outsize);
    std::free(outbuf);
    return result;
}

bool decode_raw(QPDFObjectHandle& image, int components, Raster& out) {
    auto buf = image.getStreamData(qpdf_dl_generalized);
    out.width = static_cast<int>(skey(image, "/Width").getIntValue());
    out.height = static_cast<int>(skey(image, "/Height").getIntValue());
    out.components = components;
    long long expect = 1LL * out.width * out.height * components;
    if (!buf || static_cast<long long>(buf->getSize()) != expect) return false;
    out.pixels.assign(buf->getBuffer(), buf->getBuffer() + buf->getSize());
    return true;
}

std::string fnv_hex(QPDFObjectHandle& stream) {
    uint64_t h = 14695981039346656037ULL;
    auto feed = [&](unsigned char const* p, size_t n) {
        for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ULL; }
    };
    auto dict = stream.getDict();
    if (dict.isDictionary()) {
        for (auto const& key : dict.getKeys()) {
            if (key == "/Length") continue;
            feed(reinterpret_cast<unsigned char const*>(key.data()), key.size());
            auto unparsed = dict.getKey(key).unparse();
            feed(reinterpret_cast<unsigned char const*>(unparsed.data()), unparsed.size());
        }
    }
    try {
        auto raw = stream.getRawStreamData();
        if (raw) feed(raw->getBuffer(), raw->getSize());
    } catch (...) {
        return {};
    }
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(h));
    return text;
}

void remove_thumbs(QPDF& pdf, ImagePassStats& stats) {
    for (auto& page : QPDFPageDocumentHelper(pdf).getAllPages()) {
        auto handle = page.getObjectHandle();
        if (handle.hasKey("/Thumb")) { handle.removeKey("/Thumb"); ++stats.thumbs_removed; }
    }
}

void dedupe_streams(QPDF& pdf, ImagePassStats& stats) {
    std::map<std::string, QPDFObjectHandle> canon;
    auto consider = [&](QPDFObjectHandle dict) {
        if (!dict.isDictionary()) return;
        for (auto const& key : dict.getKeys()) {
            auto value = dict.getKey(key);
            if (!value.isStream()) continue;
            try {
                auto raw = value.getRawStreamData();
                if (!raw || raw->getSize() < 1024) continue;
            } catch (...) { continue; }
            auto digest = fnv_hex(value);
            if (digest.empty()) continue;
            auto it = canon.find(digest);
            if (it != canon.end() && it->second.getObjGen() != value.getObjGen()) {
                dict.replaceKey(key, it->second);
                ++stats.deduped;
            } else if (it == canon.end()) {
                canon.emplace(digest, value);
            }
        }
    };
    std::function<void(QPDFObjectHandle)> walk_form = [&](QPDFObjectHandle obj) {
        auto res = resources_of(obj, QPDFObjectHandle());
        if (res.isDictionary() && res.hasKey("/XObject")) consider(res.getKey("/XObject"));
        auto xobj = res.isDictionary() ? res.getKey("/XObject") : QPDFObjectHandle();
        if (!xobj.isDictionary()) return;
        for (auto const& key : xobj.getKeys()) {
            auto child = xobj.getKey(key);
            if (child.isStream() && skey(child, "/Subtype").isNameAndEquals("/Form"))
                walk_form(child);
        }
    };
    for (auto& page : QPDFPageDocumentHelper(pdf).getAllPages()) {
        auto res = page.getAttribute("/Resources", true);
        if (res.isDictionary() && res.hasKey("/XObject")) consider(res.getKey("/XObject"));
        walk_form(page.getObjectHandle());
    }
}

std::map<QPDFObjGen, double> measure_dpi(QPDF& pdf) {
    std::map<QPDFObjGen, double> dpi;
    std::set<std::pair<QPDFObjGen, std::string>> visiting;
    for (auto& page : QPDFPageDocumentHelper(pdf).getAllPages()) {
        auto handle = page.getObjectHandle();
        auto res = page.getAttribute("/Resources", true);
        try {
            walk_contents(handle, res, QPDFMatrix(), true, dpi, visiting);
        } catch (...) {
            // Fall back to pixel vs page size for images on this page.
            page.forEachImage(true, [&](QPDFObjectHandle& image, QPDFObjectHandle&, std::string const&) {
                double value = fallback_dpi(handle, image);
                auto og = image.getObjGen();
                auto it = dpi.find(og);
                if (value > 0 && (it == dpi.end() || value > it->second)) dpi[og] = value;
            });
        }
    }
    return dpi;
}

struct ImageRef {
    QPDFObjectHandle image;
    QPDFObjectHandle page;
};

std::vector<ImageRef> collect_images(QPDF& pdf) {
    std::vector<ImageRef> images;
    std::set<QPDFObjGen> seen;
    for (auto& page : QPDFPageDocumentHelper(pdf).getAllPages()) {
        auto handle = page.getObjectHandle();
        page.forEachImage(true, [&](QPDFObjectHandle& image, QPDFObjectHandle&, std::string const&) {
            auto og = image.getObjGen();
            if (seen.insert(og).second) images.push_back({image, handle});
        });
    }
    return images;
}

bool has_jpeg_soi(Buffer const& buf) {
    return buf.getSize() >= 2 && buf.getBuffer()[0] == 0xFF && buf.getBuffer()[1] == 0xD8;
}

// QPDF's getStreamData(qpdf_dl_generalized) refuses the whole chain if any later
// filter is specialized (DCT). Peel generalized filters ourselves to reach the JPEG.
std::shared_ptr<Buffer> apply_flate(std::shared_ptr<Buffer> in) {
    if (!in || in->getSize() == 0) return {};
    Pl_Buffer out("inflate-buf");
    Pl_Flate flate("inflate", &out, Pl_Flate::a_inflate);
    flate.write(in->getBuffer(), in->getSize());
    flate.finish();
    return out.getBufferSharedPointer();
}

std::shared_ptr<Buffer> jpeg_payload(QPDFObjectHandle& image) {
    auto data = image.getRawStreamData();
    if (!data || data->getSize() < 4) return {};
    if (has_jpeg_soi(*data)) return data;
    for (auto const& filter : filter_names(image)) {
        if (filter == "/DCTDecode") break;
        if (filter == "/FlateDecode") {
            try { data = apply_flate(data); }
            catch (std::exception const&) { return {}; }
            if (!data) return {};
            continue;
        }
        return {};
    }
    return data;
}

bool recompress_one(ImageRef& ref, double effective_dpi, int target_dpi, int quality,
    std::function<void(int, int)> const& progress, int index, int total) {
    auto& image = ref.image;
    if (effective_dpi <= 0) effective_dpi = fallback_dpi(ref.page, image);
    if (effective_dpi <= target_dpi) return false;
    int src_w = static_cast<int>(skey(image, "/Width").getIntValue());
    int src_h = static_cast<int>(skey(image, "/Height").getIntValue());
    int components = supported_components(image);
    double scale = static_cast<double>(target_dpi) / effective_dpi;
    if (scale > 1.0) scale = 1.0;
    int dst_w = std::max(1, static_cast<int>(std::lround(src_w * scale)));
    int dst_h = std::max(1, static_cast<int>(std::lround(src_h * scale)));
    if (dst_w > src_w) dst_w = src_w;
    if (dst_h > src_h) dst_h = src_h;
    progress(index, total);
    Raster decoded;
    auto filters = filter_names(image);
    if (has_filter(filters, "/DCTDecode")) {
        auto buf = jpeg_payload(image);
        if (!buf || buf->getSize() < 4) return false;
        if (!decode_jpeg(buf->getBuffer(), buf->getSize(), dst_w, dst_h, decoded)) return false;
    } else {
        if (!decode_raw(image, components, decoded)) return false;
    }
    progress(index, total);
    Raster ready;
    ready.components = decoded.components;
    if (decoded.width != dst_w || decoded.height != dst_h) {
        ready.width = dst_w;
        ready.height = dst_h;
        area_average(decoded, ready);
        decoded.pixels.clear();
        decoded.pixels.shrink_to_fit();
    } else {
        ready = std::move(decoded);
    }
    progress(index, total);
    auto encoded = encode_jpeg(ready, quality);
    long long old_size = 0;
    try {
        auto raw = image.getRawStreamData();
        old_size = raw ? static_cast<long long>(raw->getSize()) : 0;
    } catch (...) {
        auto len = skey(image, "/Length");
        old_size = len.isInteger() ? len.getIntValue() : 0;
    }
    if (old_size <= 0 || static_cast<long long>(encoded.size()) * 10 > old_size * 9) return false;
    image.replaceStreamData(encoded, QPDFObjectHandle::newName("/DCTDecode"), QPDFObjectHandle::newNull());
    sreplace(image, "/Width", QPDFObjectHandle::newInteger(ready.width));
    sreplace(image, "/Height", QPDFObjectHandle::newInteger(ready.height));
    sreplace(image, "/BitsPerComponent", QPDFObjectHandle::newInteger(8));
    return true;
}
} // namespace

void compress_images(QPDF& pdf, int target_dpi, int jpeg_quality,
    std::function<void(int done, int total)> progress, ImagePassStats* stats) {
    ImagePassStats local;
    ImagePassStats& info = stats ? *stats : local;
    if (target_dpi < 72) target_dpi = 72;
    if (target_dpi > 600) target_dpi = 600;
    if (jpeg_quality < 10) jpeg_quality = 10;
    if (jpeg_quality > 95) jpeg_quality = 95;
    auto report = progress ? progress : [](int, int) {};
    remove_thumbs(pdf, info);
    report(0, 1);
    auto dpi = measure_dpi(pdf);
    auto images = collect_images(pdf);
    int total = std::max(1, static_cast<int>(images.size()));
    int index = 0;
    for (auto& ref : images) {
        ++index;
        report(index - 1, total);
        auto reason = skip_reason(ref.image);
        if (!reason.empty()) { ++info.skipped; continue; }
        double effective = 0;
        auto it = dpi.find(ref.image.getObjGen());
        if (it != dpi.end()) effective = it->second;
        bool changed = false;
        try {
            changed = recompress_one(ref, effective, target_dpi, jpeg_quality, report, index, total);
        } catch (std::exception const&) {
            ++info.skipped;
            continue;
        }
        if (changed) ++info.recompressed;
        else ++info.skipped;
    }
    dedupe_streams(pdf, info);
    report(total, total);
}
