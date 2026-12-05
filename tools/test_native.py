#!/usr/bin/env python3
"""Real QPDF core integration tests. Large fixtures are generated, not bundled."""
import pathlib, subprocess, time, json, resource, re, hashlib
import fitz
from reportlab.pdfgen import canvas
root = pathlib.Path(__file__).resolve().parents[1]
work = root/'test-work'; work.mkdir(exist_ok=True)
cli = root/'native-build/host/app/paperslice-cli'
qpdf = root/'native-build/host/app/qpdf/qpdf/qpdf'
checks = 0
results = []
def check(value, message):
    global checks
    assert value, message
    checks += 1
def cap(): resource.setrlimit(resource.RLIMIT_AS, (256*1024**2, 256*1024**2))
def run(args, success=True):
    start=time.monotonic()
    r=subprocess.run([str(x) for x in args], capture_output=True, text=True, preexec_fn=cap, timeout=180)
    check((r.returncode == 0) == success, r.stderr or r.stdout)
    return r, time.monotonic()-start
def shared_pdf(path, pages, width, height):
    offsets=[0]
    with path.open('wb') as f:
        f.write(b'%PDF-1.7\n%\xe2\xe3\xcf\xd3\n')
        def obj(n, content):
            assert n == len(offsets)
            offsets.append(f.tell()); f.write(f'{n} 0 obj\n'.encode()); f.write(content); f.write(b'\nendobj\n')
        obj(1,b'<< /Type /Catalog /Pages 2 0 R >>')
        kids=' '.join(f'{4+i*3} 0 R' for i in range(pages))
        obj(2,f'<< /Type /Pages /Count {pages} /Kids [{kids}] /Resources 3 0 R >>'.encode())
        resources=' '.join(f'/Im{i+1} {6+i*3} 0 R' for i in range(pages))
        obj(3,f'<< /XObject << {resources} >> >>'.encode())
        for i in range(pages):
            n=4+i*3
            obj(n,f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {width} {height}] /Contents {n+1} 0 R >>'.encode())
            content=f'q {width} 0 0 {height} 0 0 cm /Im{i+1} Do Q\n'.encode()
            obj(n+1,f'<< /Length {len(content)} >>\nstream\n'.encode()+content+b'endstream')
            # Unique pixel patterns distinguish page order and preserve large stream size.
            pattern=bytes((v+i*17)%256 for v in range(256))
            data=(pattern*((width*height+255)//256))[:width*height]
            obj(n+2,f'<< /Type /XObject /Subtype /Image /Width {width} /Height {height} /ColorSpace /DeviceGray /BitsPerComponent 8 /Length {len(data)} >>\nstream\n'.encode()+data+b'\nendstream')
        xref=f.tell(); f.write(f'xref\n0 {len(offsets)}\n0000000000 65535 f \n'.encode())
        for off in offsets[1:]: f.write(f'{off:010} 00000 n \n'.encode())
        f.write(f'trailer\n<< /Size {len(offsets)} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n'.encode())
def compare(source, output, pages):
    with fitz.open(source) as a, fitz.open(output) as b:
        check(len(b)==len(pages),'page count')
        for i,p in enumerate(pages):
            pa=a[p-1].get_pixmap(); pb=b[i].get_pixmap()
            check(pa.width==pb.width and pa.height==pb.height and pa.samples==pb.samples,f'render page {p}')

small=work/'small.pdf'
c=canvas.Canvas(str(small),pagesize=(300,400))
for n in range(1,9):
    c.drawString(30,350,f'PAGE {n} - PaperSlice QPDF')
    c.setFillColorRGB(n/10,0.3,0.5);c.rect(30,40,n*20,200,fill=1)
    c.linkURL('https://example.com', (30,330,240,360))
    c.showPage()
c.save()
out=work/'small-out.pdf'
run([cli,'extract',small,'1,3-5,8',out]);compare(small,out,[1,3,4,5,8])
with fitz.open(out) as doc:
    check('PAGE 3' in doc[1].get_text(),'searchable text')
    check(bool(doc[0].get_links()),'link annotation')
run([cli,'extract',small,'9',out],False)
damaged=work/'damaged.pdf'
damaged.write_bytes(re.sub(rb'startxref\n\d+',b'startxref\n1',small.read_bytes()))
run([cli,'count',damaged],False)
run([cli,'extract',damaged,'1-2',out,'','repair']);compare(small,out,[1,2])

encrypted=work/'encrypted.pdf'
run([qpdf,small,'--encrypt','user','owner','256','--modify=none','--',encrypted])
run([cli,'extract',encrypted,'1-2',out,'wrong'],False)
run([cli,'extract',encrypted,'1-2',out,'user'],False)
run([cli,'extract',encrypted,'1-2',out,'owner']);compare(small,out,[1,2])
unicode=work/'unicode.pdf'
run([qpdf,small,'--object-streams=generate','--encrypt','密码🔑','所有者🔐','256','--',unicode])
run([cli,'extract',unicode,'2,7',out,'密码🔑']);compare(small,out,[2,7])

# Optional lossless structural compression must stay pixel-identical.
out_c=work/'small-out-compress.pdf'
run([cli,'extract',small,'1,3-5,8',out_c,'','compress']);compare(small,out_c,[1,3,4,5,8])
with fitz.open(out_c) as doc:
    check('PAGE 3' in doc[1].get_text(),'searchable text after compress')

# Uncompressed raw image streams should shrink versus the default preserve path.
raw=work/'raw-images.pdf'
shared_pdf(raw,4,400,300)
out_p=work/'raw-preserve.pdf'
out_k=work/'raw-compress.pdf'
run([cli,'extract',raw,'1-4',out_p])
run([cli,'extract',raw,'1-4',out_k,'','compress'])
compare(raw,out_k,[1,2,3,4])
check(out_k.stat().st_size < out_p.stat().st_size,'compress shrinks uncompressed streams')
print(json.dumps(dict(sample='raw-images',input_bytes=raw.stat().st_size,
    preserve_bytes=out_p.stat().st_size,compress_bytes=out_k.stat().st_size)),flush=True)


# --- 3.1 image-pass fixtures (small so they stay under the 256 MiB address cap) ---
import math, zlib

def jpeg_samples(width, height, kind='rgb', quality=90):
    cs = {'rgb': fitz.csRGB, 'gray': fitz.csGRAY, 'cmyk': fitz.csCMYK}[kind]
    n = {'rgb': 3, 'gray': 1, 'cmyk': 4}[kind]
    buf = bytearray(width * height * n)
    for y in range(height):
        for x in range(width):
            i = (y * width + x) * n
            if n == 1:
                buf[i] = int(128 + 90 * math.sin(x / 22.0) + 25 * math.sin(y / 17.0)) & 255
            elif n == 3:
                buf[i] = int(128 + 70 * math.sin(x / 20.0) + 20 * math.sin(y / 15.0)) & 255
                buf[i + 1] = int(128 + 70 * math.sin(y / 18.0) + 20 * math.sin((x + y) / 25.0)) & 255
                buf[i + 2] = int(128 + 50 * math.sin((x + 2 * y) / 28.0)) & 255
            else:
                buf[i] = x & 255
                buf[i + 1] = y & 255
                buf[i + 2] = (x + y) & 255
                buf[i + 3] = 80
    pix = fitz.Pixmap(cs, width, height, bytes(buf), False)
    return pix.tobytes('jpeg', jpg_quality=quality)

class PdfWriter:
    def __init__(self):
        self.objects = [None]
    def add(self, body):
        self.objects.append(body if isinstance(body, (bytes, bytearray)) else body.encode('latin1'))
        return len(self.objects) - 1
    def stream(self, entries, data):
        if isinstance(data, str): data = data.encode('latin1')
        body = f'<< {entries} /Length {len(data)} >>\nstream\n'.encode('latin1') + data + b'\nendstream'
        return self.add(body)
    def write(self, path):
        offsets = [0]
        with path.open('wb') as f:
            f.write(b'%PDF-1.7\n%\xe2\xe3\xcf\xd3\n')
            for i in range(1, len(self.objects)):
                offsets.append(f.tell())
                f.write(f'{i} 0 obj\n'.encode() + self.objects[i] + b'\nendobj\n')
            xref = f.tell()
            f.write(f'xref\n0 {len(self.objects)}\n0000000000 65535 f \n'.encode())
            for off in offsets[1:]:
                f.write(f'{off:010} 00000 n \n'.encode())
            f.write(f'trailer\n<< /Size {len(self.objects)} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n'.encode())

def page_pdf(path, *, width=200, height=200, mediabox=(0, 0, 72, 72), contents=None, extra_objects=None, resources=None, rotate=0, extra_page=''):
    """Write a one- or few-page image PDF. extra_objects is a callable(writer)->resource extras."""
    w = PdfWriter()
    catalog = w.add(b'<< /Type /Catalog /Pages 2 0 R >>')
    # placeholders for pages tree; filled later
    assert catalog == 1
    pages_id = w.add(b'')  # 2
    image_ids = []
    if extra_objects:
        extra_objects(w, image_ids)
    pages = extra_page  # unused
    # default single image already added by extra_objects
    return w

def image_dict(w, width, height, data, *, color='/DeviceRGB', bpc=8, filt=None, extras=''):
    entries = f'/Type /XObject /Subtype /Image /Width {width} /Height {height} /ColorSpace {color} /BitsPerComponent {bpc} {extras}'
    if filt:
        entries += f' /Filter {filt}'
    return w.stream(entries, data)

def write_simple_pages(path, pagespecs, mediabox=(0, 0, 144, 144)):
    """pagespecs: list of dicts with contents (bytes), resources (str inside << >>), rotate optional."""
    w = PdfWriter()
    w.add('<< /Type /Catalog /Pages 2 0 R >>')
    kids_slot = w.add(b'')  # object 2 filled later
    page_ids = []
    for spec in pagespecs:
        content = spec['contents']
        if isinstance(content, str): content = content.encode('latin1')
        cid = w.stream('', content)
        rotate = spec.get('rotate', 0)
        res = spec['resources']
        mb = spec.get('mediabox', mediabox)
        page_ids.append(w.add(
            f'<< /Type /Page /Parent 2 0 R /MediaBox [{mb[0]} {mb[1]} {mb[2]} {mb[3]}] '
            f'/Rotate {rotate} /Resources << {res} >> /Contents {cid} 0 R >>'))
    kids = ' '.join(f'{n} 0 R' for n in page_ids)
    w.objects[2] = f'<< /Type /Pages /Count {len(page_ids)} /Kids [{kids}] >>'.encode()
    w.write(path)

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def parse_image_stats(stdout):
    m = re.search(r'recompressed=(\d+)\s+skipped=(\d+)', stdout)
    check(m, 'image stats present: ' + stdout)
    check('mode=images' in stdout and 'dpi=' in stdout and 'quality=' in stdout, 'cli prints mode/dpi/quality: ' + stdout)
    return int(m.group(1)), int(m.group(2))

def extract_images(src, sel, dst, dpi, quality):
    before = sha(src)
    r, _ = run([cli, 'extract', src, sel, dst, '', 'images', str(dpi), str(quality)])
    check(sha(src) == before, 'source file stays untouched')
    return parse_image_stats(r.stdout)

def pagecount(path):
    r, _ = run([cli, 'count', path])
    return int(r.stdout)

def psnr_min(src, dst, scale=1.5):
    with fitz.open(src) as a, fitz.open(dst) as b:
        check(len(a) == len(b), 'psnr page count')
        scores = []
        for i in range(len(a)):
            pa = a[i].get_pixmap(matrix=fitz.Matrix(scale, scale), colorspace=fitz.csRGB, alpha=False)
            pb = b[i].get_pixmap(matrix=fitz.Matrix(scale, scale), colorspace=fitz.csRGB, alpha=False)
            check(pa.width == pb.width and pa.height == pb.height, f'render size page {i}')
            acc = 0
            sa, sb = pa.samples, pb.samples
            for x, y in zip(sa, sb):
                d = x - y
                acc += d * d
            mse = acc / max(1, len(sa))
            scores.append(99.0 if mse == 0 else 10 * math.log10((255.0 * 255.0) / mse))
        return min(scores), scores

# RGB JPEG at 300 dpi on a 72x72 pt square (300 px).
rgb = work / 'img-rgb.pdf'
w = PdfWriter(); images = {}
def _add_rgb(writer, _ids=None):
    pass
jpeg_rgb = jpeg_samples(300, 300, 'rgb', 90)
pw = PdfWriter()
pw.add('<< /Type /Catalog /Pages 2 0 R >>')
pw.add(b'')
imid = image_dict(pw, 300, 300, jpeg_rgb, color='/DeviceRGB', filt='/DCTDecode')
cid = pw.stream('', 'BT /F1 8 Tf 2 8 Td (HELLO TEXT) Tj ET q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(rgb)
out_rgb = work / 'img-rgb-out.pdf'
rec, skp = extract_images(rgb, '1', out_rgb, 180, 80)
check(rec == 1 and skp == 0, f'rgb recompressed got rec={rec} skp={skp}')
check(out_rgb.stat().st_size < rgb.stat().st_size, 'rgb output smaller')
check(pagecount(out_rgb) == 1, 'rgb page count')
with fitz.open(out_rgb) as doc:
    check('HELLO TEXT' in doc[0].get_text(), 'text layer preserved after image pass')
psnr, _ = psnr_min(rgb, out_rgb)
check(psnr >= 30, f'PSNR {psnr:.2f} dB at 180/80 on RGB scan fixture')
print(json.dumps(dict(sample='img-rgb', psnr_db=round(psnr, 2), input_bytes=rgb.stat().st_size,
    output_bytes=out_rgb.stat().st_size)), flush=True)

# Gray JPEG
gray = work / 'img-gray.pdf'
gj = jpeg_samples(300, 300, 'gray', 90)
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 300, 300, gj, color='/DeviceGray', filt='/DCTDecode')
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(gray)
out_gray = work / 'img-gray-out.pdf'
rec, skp = extract_images(gray, '1', out_gray, 180, 80)
check(rec == 1 and skp == 0, f'gray rec={rec} skp={skp}')
psnr_g, _ = psnr_min(gray, out_gray)
check(psnr_g >= 30, f'gray PSNR {psnr_g:.2f}')

# Chained Flate + DCT
flt = work / 'img-flatedct.pdf'
wrapped = zlib.compress(jpeg_rgb, 9)
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 300, 300, wrapped, color='/DeviceRGB', filt='[/FlateDecode /DCTDecode]')
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(flt)
out_flt = work / 'img-flatedct-out.pdf'
rec, skp = extract_images(flt, '1', out_flt, 180, 80)
check(rec == 1 and skp == 0, f'flate+dct rec={rec} skp={skp}')
check(out_flt.stat().st_size < flt.stat().st_size, 'flate+dct shrinks')

# CMYK JPEG must be skipped
cmyk = work / 'img-cmyk.pdf'
cj = jpeg_samples(200, 200, 'cmyk', 90)
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 200, 200, cj, color='/DeviceCMYK', filt='/DCTDecode')
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(cmyk)
src_cmyk = sha(cmyk)
out_cmyk = work / 'img-cmyk-out.pdf'
rec, skp = extract_images(cmyk, '1', out_cmyk, 180, 80)
check(rec == 0 and skp == 1, f'cmyk skip rec={rec} skp={skp}')

# Indexed 8-bit must be skipped
idx = work / 'img-indexed.pdf'
# 80x80, 2-color indexed palette
idata = bytes((1 if (x + y) % 2 else 0) for y in range(80) for x in range(80))
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 80, 80, idata, color='[/Indexed /DeviceRGB 1 <00ff00ff0000>]', bpc=8)
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(idx)
out_idx = work / 'img-indexed-out.pdf'
rec, skp = extract_images(idx, '1', out_idx, 72, 80)
check(rec == 0 and skp == 1, f'indexed skip rec={rec} skp={skp}')

# 1-bit image skipped
bit = work / 'img-1bit.pdf'
row = (80 + 7) // 8
bdata = bytes(0b10101010 for _ in range(80 * row))
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 80, 80, bdata, color='/DeviceGray', bpc=1)
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(bit)
out_bit = work / 'img-1bit-out.pdf'
rec, skp = extract_images(bit, '1', out_bit, 72, 80)
check(rec == 0 and skp == 1, f'1-bit skip rec={rec} skp={skp}')

# SMask: recompress the base, leave the mask stream bytes alone
sm = work / 'img-smask.pdf'
mask = bytes((x * 2 + y) & 255 for y in range(300) for x in range(300))
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
mid = image_dict(pw, 300, 300, mask, color='/DeviceGray', bpc=8)
imid = image_dict(pw, 300, 300, jpeg_rgb, color='/DeviceRGB', filt='/DCTDecode', extras=f'/SMask {mid} 0 R')
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(sm)
out_sm = work / 'img-smask-out.pdf'
rec, skp = extract_images(sm, '1', out_sm, 180, 80)
check(rec == 1, f'smask base rec={rec} skp={skp}')
def smask_pixels(path):
    with fitz.open(path) as doc:
        for xref in range(1, doc.xref_length()):
            if doc.xref_get_key(xref, 'Subtype') != ('name', '/Image'):
                continue
            if doc.xref_get_key(xref, 'SMask')[0] == 'xref':
                mask_xref = int(doc.xref_get_key(xref, 'SMask')[1].split()[0])
                pix = fitz.Pixmap(doc, mask_xref)
                return pix.width, pix.height, bytes(pix.samples)
    raise AssertionError('no SMask in ' + str(path))
sw, sh, sp = smask_pixels(sm)
dw, dh, dp = smask_pixels(out_sm)
check((sw, sh, sp) == (dw, dh, dp) and sp == mask, 'SMask pixels and size unchanged')

# Color-key /Mask array skip
ck = work / 'img-colorkey.pdf'
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 300, 300, jpeg_rgb, color='/DeviceRGB', filt='/DCTDecode', extras='/Mask [0 0 0 0 0 0]')
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(ck)
out_ck = work / 'img-colorkey-out.pdf'
rec, skp = extract_images(ck, '1', out_ck, 180, 80)
check(rec == 0 and skp == 1, f'colorkey skip rec={rec} skp={skp}')

# Rotated placement (90° cm) still measures 300 dpi and recompresses; page /Rotate 90 is a no-op for this measurement
rot = work / 'img-rotated.pdf'
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 300, 300, jpeg_rgb, color='/DeviceRGB', filt='/DCTDecode')
# 90°: [0 72 -72 0 72 0] places 72x72 points
cid = pw.stream('', 'q 0 72 -72 0 72 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Rotate 90 /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(rot)
out_rot = work / 'img-rotated-out.pdf'
rec, skp = extract_images(rot, '1', out_rot, 180, 80)
check(rec == 1 and skp == 0, f'rotated rec={rec} skp={skp}')

# Same image reused at two sizes: 300 dpi and 150 dpi. MAX DPI is 300, so it should recompress once.
reuse = work / 'img-reused.pdf'
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 300, 300, jpeg_rgb, color='/DeviceRGB', filt='/DCTDecode')
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q q 144 0 0 144 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 144 144] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(reuse)
out_reuse = work / 'img-reused-out.pdf'
rec, skp = extract_images(reuse, '1', out_reuse, 180, 80)
check(rec == 1 and skp == 0, f'reused max-dpi rec={rec} skp={skp}')

# Already at or below target DPI: 80x80 px on 72 pt is 80 dpi, target 180 -> skip
low = work / 'img-lowdpi.pdf'
smallj = jpeg_samples(80, 80, 'rgb', 90)
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 80, 80, smallj, color='/DeviceRGB', filt='/DCTDecode')
cid = pw.stream('', 'q 72 0 0 72 0 0 cm /Im0 Do Q\n')
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(low)
out_low = work / 'img-lowdpi-out.pdf'
rec, skp = extract_images(low, '1', out_low, 180, 80)
check(rec == 0 and skp == 1, f'below-target skip rec={rec} skp={skp}')

# Re-encode would not be 10% smaller: solid-color JPEG is already tiny; keep original stream.
solid = work / 'img-solid.pdf'
solid_buf = bytes([200, 180, 160]) * (200 * 200)
pix = fitz.Pixmap(fitz.csRGB, 200, 200, solid_buf, False)
solid_jpeg = pix.tobytes('jpeg', jpg_quality=90)
pw = PdfWriter(); pw.add('<< /Type /Catalog /Pages 2 0 R >>'); pw.add(b'')
imid = image_dict(pw, 200, 200, solid_jpeg, color='/DeviceRGB', filt='/DCTDecode')
cid = pw.stream('', 'q 48 0 0 48 0 0 cm /Im0 Do Q\n')  # 200 px / (48/72) = 300 dpi
pid = pw.add(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << /XObject << /Im0 {imid} 0 R >> >> /Contents {cid} 0 R >>')
pw.objects[2] = f'<< /Type /Pages /Count 1 /Kids [{pid} 0 R] >>'.encode()
pw.write(solid)
out_solid = work / 'img-solid-out.pdf'
rec, skp = extract_images(solid, '1', out_solid, 280, 95)
check(rec == 0 and skp == 1, f're-encode-not-smaller kept original rec={rec} skp={skp}')

print(json.dumps(dict(sample='image-pass-fixtures', rgb_psnr_db=round(psnr, 2), gray_psnr_db=round(psnr_g, 2))), flush=True)

for name,total,w,h,selection,pages in [
    ('300MB',500,1000,600,'1-40',list(range(1,41))),
    ('1GB',400,1000,2500,'1-10,101-110,201-210,397-400',list(range(1,11))+list(range(101,111))+list(range(201,211))+list(range(397,401)))]:
    src=work/(name+'.pdf');dst=work/(name+'-out.pdf')
    shared_pdf(src,total,w,h)
    r,counttime=run([cli,'count',src]);check(int(r.stdout)==total,'source page count')
    r,elapsed=run([cli,'extract',src,selection,dst])
    compare(src,dst,pages)
    with fitz.open(dst) as doc:
        images=sum(doc.xref_get_key(i,'Subtype')==('name','/Image') for i in range(1,doc.xref_length()))
    check(images==len(pages),'unused images removed')
    check(dst.stat().st_size<src.stat().st_size*0.15,'file shrinks')
    results.append(dict(sample=name,source_pages=total,selected_pages=len(pages),input_bytes=src.stat().st_size,
        output_bytes=dst.stat().st_size,retained_images=images,count_seconds=round(counttime,4),extract_seconds=round(elapsed,4)))
    print(json.dumps(results[-1]),flush=True)
    check(int(run([cli,'count',src])[0].stdout)==total,'source intact')

report=dict(checks_passed=checks,native_address_space_limit_mib=256,platform='Linux x86_64; NOT Android phone',results=results)
(root/'verification').mkdir(exist_ok=True)
(root/'verification/native-results.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report),flush=True)
