package cn.paperslice.app

import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files

/** Exercises the same Kotlin JNI adapter and C++ core shipped in the Android library. */
class PdfEngineTest {
    private fun fixture(name: String): File {
        val file = Files.createTempFile("paperslice-", ".pdf").toFile()
        javaClass.getResourceAsStream("/$name")!!.use { input -> file.outputStream().use { input.copyTo(it) } }
        file.deleteOnExit()
        return file
    }
    @Test fun nativeExtractionAndProgress() {
        val source = fixture("small.pdf")
        val result = File(source.parentFile, source.name + ".out.pdf")
        try {
            assertEquals(8, PdfEngine.count(source, "", false))
            val percents = mutableListOf<Int>()
            PdfEngine.extract(source, "", intArrayOf(1,3,4,5,8),8,result,false,CancelToken()) { percents.add(it) }
            assertEquals(5, PdfEngine.count(result, "", false))
            assertTrue(percents.isNotEmpty())
            assertEquals(100, percents.last())
            assertTrue(percents.zipWithNext().all { (a,b) -> a <= b })
            assertEquals(8, PdfEngine.count(source, "", false))
        } finally { source.delete(); result.delete() }
    }
    @Test fun unicodePasswordAndNativeException() {
        val source = fixture("unicode.pdf")
        val result = File(source.parentFile, source.name+".out.pdf")
        try {
            assertEquals(8, PdfEngine.count(source, "密码🔑", false))
            assertThrows(java.io.IOException::class.java) { PdfEngine.count(source,"错误🔒",false) }
            PdfEngine.extract(source,"密码🔑",intArrayOf(2,7),8,result,false,CancelToken()) {}
            assertEquals(2,PdfEngine.count(result,"",false))
        } finally { source.delete();result.delete() }
    }
    @Test fun callbackExceptionCrossesJniSafely() {
        val source=fixture("small.pdf")
        val result=File(source.parentFile,source.name+".out.pdf")
        try {
            assertThrows(TaskCancelled::class.java) {
                PdfEngine.extract(source,"",intArrayOf(1,2),8,result,false,CancelToken()) { throw TaskCancelled() }
            }
            assertEquals(8,PdfEngine.count(source,"",false))
        } finally {source.delete();result.delete()}
    }
    @Test fun rejectsChangedSourceAndUnsortedPages() {
        val source=fixture("small.pdf")
        val result=File(source.parentFile,source.name+".out.pdf")
        try {
            assertThrows(java.io.IOException::class.java) {
                PdfEngine.extract(source,"",intArrayOf(1),9,result,false,CancelToken()) {}
            }
            assertThrows(IllegalArgumentException::class.java) {
                PdfEngine.extract(source,"",intArrayOf(2,1),8,result,false,CancelToken()) {}
            }
        } finally {source.delete();result.delete()}
    }
    @Test fun losslessCompressKeepsPageCount() {
        val source = fixture("small.pdf")
        val result = File(source.parentFile, source.name + ".cmp.pdf")
        try {
            PdfEngine.extract(source, "", intArrayOf(1,3,4,5,8), 8, result, false, CancelToken(), true) {}
            assertEquals(5, PdfEngine.count(result, "", false))
            assertTrue(result.length() > 0)
        } finally { source.delete(); result.delete() }
    }
    @Test fun compressionReportsRealSavingsOnRawStreams() {
        val source = fixture("raw-streams.pdf")
        val plain = File(source.parentFile, source.name + ".plain.pdf")
        val packed = File(source.parentFile, source.name + ".packed.pdf")
        try {
            val off = PdfEngine.extractDetailed(source, "", intArrayOf(1,2,3,4), 4, plain, false, CancelToken(), false) {}
            assertEquals(0, off.compression)
            val on = PdfEngine.extractDetailed(source, "", intArrayOf(1,2,3,4), 4, packed, false, CancelToken(), true) {}
            assertEquals(1, on.compression)
            assertEquals(plain.length(), on.plainBytes)
            assertEquals(packed.length(), on.compressedBytes)
            assertTrue("compressed ${packed.length()} should be far below plain ${plain.length()}", packed.length() * 4 < plain.length())
            assertEquals(4, PdfEngine.count(packed, "", false))
            assertFalse(File(packed.path + ".prv").exists())
        } finally { source.delete(); plain.delete(); packed.delete() }
    }
    @Test fun compressionKeepsPlainWhenNoGain() {
        // A single tiny page cannot shrink; fallback must keep a valid file and report mode 2 or 1 consistently.
        val source = fixture("small.pdf")
        val out = File(source.parentFile, source.name + ".c.pdf")
        try {
            val r = PdfEngine.extractDetailed(source, "", intArrayOf(1), 8, out, false, CancelToken(), true) {}
            assertTrue(r.compression == 1 || r.compression == 2)
            assertEquals(1, PdfEngine.count(out, "", false))
            if (r.compression == 2) assertEquals(r.plainBytes, out.length()) else assertEquals(r.compressedBytes, out.length())
        } finally { source.delete(); out.delete() }
    }
}
