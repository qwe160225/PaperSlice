package cn.paperslice.app

import android.content.SharedPreferences

/** Resolved compression passed to the native engine. kind: 0 none, 1 lossless, 2 images. */
data class CompressChoice(val level: String, val kind: Int, val dpi: Int, val quality: Int) {
    val isLossy: Boolean get() = kind >= 2
}

object CompressSettings {
    const val NONE = "none"
    const val LOSSLESS = "lossless"
    const val STANDARD = "standard"
    const val SMALLER = "smaller"
    const val SMALLEST = "smallest"
    const val CUSTOM = "custom"

    fun migrateLevel(hadLegacyCompress: Boolean, storedLevel: String?): String {
        if (!storedLevel.isNullOrBlank()) return storedLevel
        return if (hadLegacyCompress) LOSSLESS else NONE
    }

    fun clampDpi(value: Int) = value.coerceIn(72, 600)
    fun clampQuality(value: Int) = value.coerceIn(10, 95)

    fun resolve(level: String, customDpi: Int = 180, customQuality: Int = 80): CompressChoice {
        val known = when (level) {
            LOSSLESS -> CompressChoice(LOSSLESS, 1, 180, 80)
            STANDARD -> CompressChoice(STANDARD, 2, 180, 80)
            SMALLER -> CompressChoice(SMALLER, 2, 150, 75)
            SMALLEST -> CompressChoice(SMALLEST, 2, 100, 60)
            CUSTOM -> CompressChoice(CUSTOM, 2, clampDpi(customDpi), clampQuality(customQuality))
            else -> CompressChoice(NONE, 0, 180, 80)
        }
        return known
    }

    fun load(prefs: SharedPreferences): CompressChoice {
        val level = migrateLevel(prefs.getBoolean("compress", false), prefs.getString("compress_level", null))
        return resolve(level, prefs.getInt("compress_dpi", 180), prefs.getInt("compress_quality", 80))
    }

    fun save(prefs: SharedPreferences, choice: CompressChoice) {
        prefs.edit()
            .putString("compress_level", choice.level)
            .putInt("compress_dpi", choice.dpi)
            .putInt("compress_quality", choice.quality)
            .putBoolean("compress", choice.kind > 0)
            .apply()
    }
}
