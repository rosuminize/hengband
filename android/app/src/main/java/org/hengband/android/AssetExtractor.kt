package org.hengband.android

import android.content.Context
import android.content.res.AssetManager
import java.io.File
import java.io.FileOutputStream

object AssetExtractor {
    private const val ASSET_ROOT = "hengband_lib"
    private const val VERSION_FILE = ".asset_version"
    private const val CURRENT_ASSET_VERSION = "3.0.2.7-beta-android-2"

    private val PRESERVE_EXISTING_DIRS = setOf("save", "save_backup", "user", "apex", "bone", "data")

    fun ensureLibExtracted(context: Context): File {
        val libDir = File(context.filesDir, "lib")
        val versionMarker = File(libDir, VERSION_FILE)
        val newsFile = File(libDir, "file/news_j.txt")

        if (versionMarker.exists() && newsFile.exists()) {
            val installed = runCatching { versionMarker.readText().trim() }.getOrDefault("")
            if (installed == CURRENT_ASSET_VERSION) {
                ensureWritableDirs(libDir)
                return libDir
            }
        }

        libDir.mkdirs()
        copyAssetTree(context.assets, ASSET_ROOT, libDir, relativeRoot = "")
        ensureWritableDirs(libDir)
        versionMarker.writeText(CURRENT_ASSET_VERSION)
        return libDir
    }

    private fun ensureWritableDirs(libDir: File) {
        for (dirName in PRESERVE_EXISTING_DIRS) {
            File(libDir, dirName).mkdirs()
        }
    }

    private fun copyAssetTree(
        assets: AssetManager,
        assetPath: String,
        targetDir: File,
        relativeRoot: String
    ) {
        val entries = assets.list(assetPath) ?: return
        if (entries.isEmpty()) {
            return
        }

        targetDir.mkdirs()
        for (entry in entries) {
            val childAssetPath = "$assetPath/$entry"
            val childRelative = if (relativeRoot.isEmpty()) entry else "$relativeRoot/$entry"
            val subEntries = assets.list(childAssetPath)
            val targetFile = File(targetDir, entry)

            if (!subEntries.isNullOrEmpty()) {
                copyAssetTree(assets, childAssetPath, targetFile, childRelative)
            } else {
                val topDir = childRelative.substringBefore('/')
                if (topDir in PRESERVE_EXISTING_DIRS && targetFile.exists()) {
                    continue
                }
                copySingleFile(assets, childAssetPath, targetFile)
            }
        }
    }

    private fun copySingleFile(assets: AssetManager, assetPath: String, outFile: File) {
        outFile.parentFile?.mkdirs()
        assets.open(assetPath).use { input ->
            FileOutputStream(outFile).use { output ->
                val buffer = ByteArray(16 * 1024)
                while (true) {
                    val read = input.read(buffer)
                    if (read <= 0) break
                    output.write(buffer, 0, read)
                }
            }
        }
    }
}
