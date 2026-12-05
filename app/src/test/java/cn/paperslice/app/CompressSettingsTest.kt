package cn.paperslice.app

import android.app.Application
import android.content.Context
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], application = Application::class)
class CompressSettingsTest {
    @Test fun presetsMatchSpec() {
        assertEquals(CompressChoice(CompressSettings.NONE, 0, 180, 80), CompressSettings.resolve(CompressSettings.NONE))
        assertEquals(CompressChoice(CompressSettings.LOSSLESS, 1, 180, 80), CompressSettings.resolve(CompressSettings.LOSSLESS))
        assertEquals(CompressChoice(CompressSettings.STANDARD, 2, 180, 80), CompressSettings.resolve(CompressSettings.STANDARD))
        assertEquals(CompressChoice(CompressSettings.SMALLER, 2, 150, 75), CompressSettings.resolve(CompressSettings.SMALLER))
        assertEquals(CompressChoice(CompressSettings.SMALLEST, 2, 100, 60), CompressSettings.resolve(CompressSettings.SMALLEST))
        val custom = CompressSettings.resolve(CompressSettings.CUSTOM, 120, 50)
        assertEquals(CompressChoice(CompressSettings.CUSTOM, 2, 120, 50), custom)
        assertTrue(custom.isLossy)
        assertFalse(CompressSettings.resolve(CompressSettings.NONE).isLossy)
        assertFalse(CompressSettings.resolve(CompressSettings.LOSSLESS).isLossy)
    }

    @Test fun clampsCustomFields() {
        assertEquals(72, CompressSettings.clampDpi(10))
        assertEquals(600, CompressSettings.clampDpi(999))
        assertEquals(10, CompressSettings.clampQuality(1))
        assertEquals(95, CompressSettings.clampQuality(100))
        val low = CompressSettings.resolve(CompressSettings.CUSTOM, 10, 1)
        assertEquals(72, low.dpi)
        assertEquals(10, low.quality)
        val high = CompressSettings.resolve(CompressSettings.CUSTOM, 999, 100)
        assertEquals(600, high.dpi)
        assertEquals(95, high.quality)
    }

    @Test fun migratesLegacyCompressBoolean() {
        assertEquals(CompressSettings.NONE, CompressSettings.migrateLevel(false, null))
        assertEquals(CompressSettings.LOSSLESS, CompressSettings.migrateLevel(true, null))
        assertEquals(CompressSettings.STANDARD, CompressSettings.migrateLevel(true, CompressSettings.STANDARD))
        assertEquals(CompressSettings.NONE, CompressSettings.migrateLevel(true, CompressSettings.NONE))
    }

    @Test fun persistsAndMigratesPrefs() {
        val prefs = RuntimeEnvironment.getApplication().getSharedPreferences("ui", Context.MODE_PRIVATE)
        prefs.edit().clear().putBoolean("compress", true).commit()
        val migrated = CompressSettings.load(prefs)
        assertEquals(CompressSettings.LOSSLESS, migrated.level)
        assertEquals(1, migrated.kind)

        val choice = CompressSettings.resolve(CompressSettings.SMALLEST)
        CompressSettings.save(prefs, choice)
        val loaded = CompressSettings.load(prefs)
        assertEquals(choice, loaded)
        assertEquals(100, loaded.dpi)
        assertEquals(60, loaded.quality)

        CompressSettings.save(prefs, CompressSettings.resolve(CompressSettings.CUSTOM, 200, 70))
        val custom = CompressSettings.load(prefs)
        assertEquals(CompressSettings.CUSTOM, custom.level)
        assertEquals(200, custom.dpi)
        assertEquals(70, custom.quality)
    }
}
