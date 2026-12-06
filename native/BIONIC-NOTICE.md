# Android system library notice

`fetch-bionic.ps1` downloads the `android/sdk23/lib64` runtime libraries bundled in
[`com.github.zhkl0228:unidbg-android:0.9.9`](https://central.sonatype.com/artifact/com.github.zhkl0228/unidbg-android/0.9.9)
and places them in the ignored `rootfs/system/lib64` directory. The archive is verified by SHA-1
before extraction. The project describes itself as Apache-2.0 licensed; the bundled Android
system libraries originate from Android Open Source Project images and retain their upstream
licenses. See the [Android Open Source Project](https://source.android.com/docs/setup/about/licenses)
and each library's upstream project for its applicable license and notices.

These are Android 6.0 / API 23 arm64 libraries. They are a compatibility bootstrap for the
experimental loader, not a substitute for the system image matching the APK's target Android
version.
