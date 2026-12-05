# QPDF 3.1 压缩方式验证报告

日期：2026-12-04（America/Los_Angeles，太平洋时间）。在 3.0 可选无损结构压缩之上，增加 PDF24 风格的图片降采样 / JPEG 重编码通道。默认仍为「不压缩」。

## 本版变更

- 提取界面将「轻度压缩」复选框改为「压缩方式」选择器：不压缩（默认）、轻度无损、标准 180 dpi · 质量 80、较小 150 dpi · 质量 75、最小/较模糊 100 dpi · 质量 60、自定义（DPI 72–600，质量 10–95）。
- 旧的 `SharedPreferences("ui")` 布尔值 `compress` 会迁移为「轻度无损」。级别、DPI、质量一并保存。有损档位显示「有损：扫描件文字会略变软」。忙碌时选择器与自定义输入框与修复开关一样禁用。
- 有损档位先按原方式抽出页面（保留流），再对符合条件的位图降采样并按设定质量重编码为 JPEG，然后做 3.0 的无损结构压缩，并删除各页 `/Thumb`、在便宜时对相同数据流去重。不放大图片；已达到或低于目标 DPI 则跳过；只有新流至少小 10% 才替换。源文件不被改写。若压缩结果不小于保留原始流的那份，则仍保存未压缩结构的那份。
- 支持 DeviceGray / DeviceRGB / ICCBased / CalRGB，以及 `[ /FlateDecode /DCTDecode ]` 链式 JPEG。跳过 CMYK、Indexed、1 位、ImageMask、JBIG2、CCITT、JPX 和颜色键 `/Mask` 数组。带 SMask 的图只重压底图。单次处理约 64 MB 以上的原始像素图会跳过。字体子集化和矢量栅格化不在范围内。
- 完成状态显示源文件与新文件体积，以及「已重压缩 N 张图片，跳过 M 张」；轻度无损在几乎无收益时仍保留 3.0 的说明。
- 包名 `cn.paperslice.qpdf` 与开发签名不变，版本号 3.1.0 / 31，可覆盖安装 2.0 / 2.1 / 2.2 / 3.0。
- Android arm64 的 libjpeg-turbo 已开启 NEON SIMD；主机端构建仍关闭 SIMD，不依赖 nasm。

## 本轮实际验证

- 主机端原生测试 `tools/test_native.py` 全部通过，205 项检查，无失败。含原有页码/加密/修复/大文件用例，以及：
  - 文本样例开启轻度无损后，MuPDF 像素级对比仍与源页一致，文本可检索。
  - 带未压缩 DeviceGray 图像流的样例，轻度无损后体积从 482,046 字节降到 4,893 字节，画面仍像素一致。
  - 3.1 图像通道夹具：RGB、灰度、链式 Flate+DCT 会重压缩并缩小；CMYK、Indexed、1 位、颜色键 `/Mask` 被跳过；SMask 只改底图、遮罩像素不变；旋转放置与同一图像两种尺寸（取最大 DPI）会正确重压；已低于目标 DPI 会跳过；重编码达不到小 10% 时保留原流。源文件哈希在提取前后不变，页数与文本层保留。
  - RGB / 灰度扫描夹具在 180 dpi · 质量 80 下，页面渲染 PSNR 分别为 41.02 dB 与 45.74 dB（均 ≥ 30 dB）。
- 300 MB（500 页选 40 页，约 0.07 秒）与约 1 GB（400 页选 34 页，约 0.18 秒）默认（不压缩）提取仍通过，输出只保留选中页图像。
- Gradle `testDebugUnitTest` 31 项全部通过（原有 27 项 + `CompressSettings` 预设、夹取、旧偏好迁移与读写 4 项）。`lintDebug` 通过，仅有既有风格/API 警告，无 error。
- 已用 NDK 27.2.12479018 执行 `python3 tools/build_native.py arm64-v8a`（`WITH_SIMD=ON`，libjpeg.a 含 NEON 符号），再 `./gradlew clean assembleDebug`，用 `development/debug.keystore` 签名。
- 没有 Android 真机或模拟器实测。

## 验证限制

主机测试在 Linux x86_64 上进行，原生子进程地址空间限制 256 MiB，不能代表手机性能或内存。有损压缩会让扫描件文字略变软，且不处理 CMYK / JBIG2 / CCITT / JPX 等格式。建议在真机确认：默认提取与 3.0 关闭压缩时一致；轻度无损行为与 3.0 勾选时一致；标准/较小/最小对扫描件能缩小并显示重压缩张数；自定义 DPI/质量可保存；取消任务仍可回到主界面。

2.2 及更早的验证记录见 `verification/2.2/`、`verification/2.1/`、`verification/2.0/`。3.0 主机结果见 `verification/3.0/`。本轮主机结果见 `verification/3.1/native-results.json`。
