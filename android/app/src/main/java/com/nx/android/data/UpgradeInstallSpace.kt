package com.nx.android.data

/** Advisory lower-bound comparison only; Android retains final install admission. */
internal data class UpgradeInstallSpace private constructor(
    val apkBytes: Long,
    val allocatableBytes: Long,
    val installedVolume: Boolean,
) {
    val low: Boolean get() = allocatableBytes < apkBytes

    companion object {
        fun evaluate(apkBytes: Long, allocatableBytes: Long?, installedVolume: Boolean): UpgradeInstallSpace? {
            if (apkBytes <= 0 || allocatableBytes == null || allocatableBytes < 0) return null
            return UpgradeInstallSpace(apkBytes, allocatableBytes, installedVolume)
        }
    }
}
