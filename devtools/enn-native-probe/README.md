# ENN native diagnostic (not an FSR4 backend)

Standalone app for ordinary Android application UIDs. No root or system/vendor modifications. No Samsung vendor libraries or models are bundled. This experiment does not change the production nx2androidX runtime.

The ABI declarations are based on upstream ExecuTorch and LiteRT Samsung runtime interfaces; compatibility with Exynos 2400 is unverified. The probe uses the firmware's installed 2x NNC model or an authorized user-selected NNC, synthetic zero input, 30 synchronous executions, and output checksums. It cannot establish physical NPU residency or image quality.

Build: JDK 17, Gradle 8.7, SDK 35, NDK 27.0.12077973, CMake 3.22.1. From this directory: gradle :app:assembleDebug. Host tests: bash tests/run.sh.

Install the debug APK. Open ENN Native Probe and select Test installed 2x model. Collect with adb shell run-as org.nx2a.ennprobe cat files/enn-probe.txt and adb logcat -d -s EnnNativeProbe. If native execution succeeds, correlate with independent accelerator diagnostics. No root required by the app. Do not weaken SELinux or change vendor libraries.
