package cn.paperslice.app

import java.io.File
import java.io.IOException
import java.util.concurrent.atomic.AtomicBoolean

class TaskCancelled : IOException("已取消")
class CancelToken {
    private val cancelled = AtomicBoolean(false)
    fun cancel() { cancelled.set(true) }
    fun check() { if (cancelled.get() || Thread.currentThread().isInterrupted) throw TaskCancelled() }
    fun isCancelled() = cancelled.get()
}
fun interface NativeProgress { fun update(percent: Int) }
/** [compression]: 0 = off, 1 = compressed output kept, 2 = no gain so plain output kept, 3 = compressed kept, comparison failed. */
data class ExtractResult(val warnings: Boolean, val compression: Int, val compressedBytes: Long, val plainBytes: Long,
    val imagesRecompressed: Int = 0, val imagesSkipped: Int = 0)

/** Loaded in the :pdf worker or on-demand :preview process. Arguments are standard UTF-8. */
object PdfEngine {
    init { System.loadLibrary("paperslice") }
    private external fun countNative(path: ByteArray, password: ByteArray, repair: Boolean): Int
    private external fun extractNative(path: ByteArray, password: ByteArray, selection: ByteArray,
        output: ByteArray, expected: Int, repair: Boolean, compressKind: Int, dpi: Int, quality: Int,
        progress: NativeProgress): LongArray?
    fun count(file: File, password: String, repair: Boolean): Int =
        countNative(file.absolutePath.toByteArray(Charsets.UTF_8), password.toByteArray(Charsets.UTF_8), repair)
    fun extract(file: File, password: String, pages: IntArray, expected: Int, output: File,
                repair: Boolean, token: CancelToken, compress: Boolean = false, progress: (Int) -> Unit): Boolean =
        extractDetailed(file, password, pages, expected, output, repair, token,
            if (compress) CompressSettings.resolve(CompressSettings.LOSSLESS) else CompressSettings.resolve(CompressSettings.NONE),
            progress).warnings
    fun extractDetailed(file: File, password: String, pages: IntArray, expected: Int, output: File,
                repair: Boolean, token: CancelToken, compress: Boolean, progress: (Int) -> Unit): ExtractResult =
        extractDetailed(file, password, pages, expected, output, repair, token,
            if (compress) CompressSettings.resolve(CompressSettings.LOSSLESS) else CompressSettings.resolve(CompressSettings.NONE),
            progress)
    fun extractDetailed(file: File, password: String, pages: IntArray, expected: Int, output: File,
                repair: Boolean, token: CancelToken, choice: CompressChoice, progress: (Int) -> Unit): ExtractResult {
        require(pages.isNotEmpty() && pages.all { it in 1..expected } && pages.toList() == pages.distinct().sorted()) {
            "页码必须在范围内、按原顺序且不能重复"
        }
        val ranges = mutableListOf<String>()
        var i = 0
        while (i < pages.size) {
            val first = pages[i]
            var last = first
            while (++i < pages.size && pages[i] == last + 1) last = pages[i]
            ranges.add(if (first == last) "$first" else "$first-$last")
        }
        token.check()
        val r = extractNative(file.absolutePath.toByteArray(Charsets.UTF_8), password.toByteArray(Charsets.UTF_8),
            ranges.joinToString(",").toByteArray(Charsets.UTF_8), output.absolutePath.toByteArray(Charsets.UTF_8),
            expected, repair, choice.kind, choice.dpi, choice.quality, NativeProgress { token.check(); progress(it) })
            ?: throw IOException("原生引擎提取失败")
        return ExtractResult(r[0] != 0L, r[1].toInt(), r[2], r[3],
            if (r.size > 4) r[4].toInt() else 0, if (r.size > 5) r[5].toInt() else 0)
    }
}
