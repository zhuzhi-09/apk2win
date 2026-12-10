# 莠､謗･隸ｴ譏趣ｼ・026-12-09・・

扈呎磁謇狗噪 agent・壼・隸ｻ README.md・域楔譫・∫畑豕輔∬ｷｯ郤ｿ蝗ｾ・会ｼ悟・隸ｻ譛ｬ譁・ｻｶ縲ら畑荳ｭ譁・屓螟咲畑謌ｷ・帶ｯ丈ｸｪ驥檎ｨ狗｢第署莠､荳谺｡・帛惠蜷磯ら噪譽譟･轤ｹ謠宣・逕ｨ謌ｷ蜴狗ｼｩ荳贋ｸ区枚縲よｯ乗擅謾ｹ蜉ｨ隶ｰ蠖墓忰蟆ｾ逕ｨ・・oubao-dsf4.1・臥ｽｲ蜷阪・

## 逶ｮ譬・

荳咲畑陌壽供蛹厄ｼ悟惠 Windows 荳顔峩謗･霑占｡・Android APK縲ょ・謾ｯ謖・arm64-v8a・梧怙扈亥ｰｽ驥鞘應ｻ荵・APK 驛ｽ閭ｽ霍鯛晢ｼ御ｸ豁･豁･譚･縲・

## 邇ｰ迥ｶ

| 驥檎ｨ狗｢・| 迥ｶ諤・|
|---|---|
| M1 郤ｯ Java APK 貂ｲ譟・| 螳梧・ |
| M2 螟・Activity縲∬ｾ灘・豕輔∝ｯｹ隸晄｡・：-Droid Editor | 螳梧・ |
| 陌壽供 Android 蟄伜お・・ootfs 逕ｨ `subst` 譏蟆・ｸｺ逶倡ｬｦ・峨∵ｧ閭ｽ莨伜喧縲∝ｺ皮畑邂｡逅・勣 | 螳梧・ |
| M3.1 Rust 蜴溽函螻ゑｼ哘LF 蜉霓ｽ縲ゞnicorn 蜷守ｫｯ縲∵ｨ｡諡・JNIEnv縲〕ibc HLE・・ommit 1ee46a0・・| 螳梧・ |
| M3.2 dynarmic JIT 蜷守ｫｯ・瑚ｮｾ荳ｺ鮟倩ｮ､ | 螳梧・・域悽谺｡謠蝉ｺ､・・|
| M3.3a Linux syscall 蝓ｺ遑・啻svc #0`縲∝諺蜷・`mmap`縲～brk`縲∝渕遑霑帷ｨ・譌ｶ髓滓衍隸｢ | 螳梧・・・ommit 0e2bab3・・|
| M3.3b CPU 蜿ｯ隗｣髯､譏蟆・ｼ鍬inux `munmap` | 螳梧・・・ommit 79ffa5c・・|
| M3.3c CPU 謖蛾｡ｵ譚・剞・鍬inux `mprotect` | 螳梧・・・ommit 08e492a・・|
| M3.3d rootfs 譁・ｻｶ syscall・啻openat/read/write/close/lseek/ftruncate` | 螳梧・・・ommit babc2e0・・|
| M3.3e 遘∵怏譁・ｻｶ `mmap`・形fstat/newfstatat` | 螳梧・・・ommit 256d8da・・|
| M3.3f1 API 23 bionic 隸暮ｪ悟ｺ謎ｸ・system/lib64 萓晁ｵ匁衍謇ｾ | 螳梧・・亥ｰ壽悴遶ｯ蛻ｰ遶ｯ鬪瑚ｯ・ｼ・|
| M3.3f2 bionic 螳樣刔蜉霓ｽ荳・Native smoke test | 螳梧・・・ellojni 逧・bionic 蜉霓ｽ縲゛NI 蟄礼ｬｦ荳ｲ荳・fib(30) 鬪瑚ｯ・夊ｿ・ｼ嫖oubao-dsf4.1・・|
| M3.3g 螟夂ｺｿ遞・CPU/霑占｡梧慮謾ｯ謖・| 譛ｪ蠑蟋・|
| M3.4 蠏悟･苓ｰ・畑・亥次逕溪・Java竊貞次逕滂ｼ・| 譛ｪ蠑蟋・|
| M3.5 霍鷹壻ｸ荳ｪ蟶ｦ .so 逧・F-Droid 蠎皮畑 | 霑幄｡御ｸｭ・・potris 鬥門ｸｧ 4.7s・梧ｸｸ謌冗判髱｢蠕・M4 逧・GLES・娥eshtastic 鬥門ｸｧ 6.3s・瑚ｧ・M3.17・・|
| M4 蝗ｾ蠖｢・哦LES 竊・ANGLE 竊・D3D11・・indows 蜴溽函霍ｯ郤ｿ・檎畑謌ｷ蟾ｲ隶､蜿ｯ・・| 譛ｪ蠑蟋・|

M3.2 逧・ｻ捺棡・啻fib(30)` 蝨ｨ dynarmic 荳顔ｺｦ 8 ms・袈nicorn 郤ｦ 250 ms・檎悄譛ｺ郤ｦ 5 ms縲Ｉellojni 蝨ｨ蠎皮畑驥悟屁鬘ｹ隹・畑驛ｽ豁｣遑ｮ・域穐蝗ｾ鬪瑚ｯ∬ｿ・ｼ峨・

## 蜴溽函螻りｦ∫せ・・ative/・・

- `cpu.rs`・啻Cpu` trait・嫣new_cpu()` 鮟倩ｮ､ dynarmic・形APK2WIN_CPU=unicorn` 蛻・困縲・
- `dynarmic_cpu.rs` + `dynarmic/shim.cpp`・・
  - 螳｢謌ｷ蜀・ｭ俶弍荳蝮・4 GiB 菫晉蕗蛹ｺ・悟ｮ｢謌ｷ蝨ｰ蝮 A 蟇ｹ蠎泌ｮｿ荳ｻ base + A縲る｡ｵ陦ｨ逕ｨ扈晏ｯｹ蛛冗ｧｻ・瑚ｯｻ蜀吝・閨泌惠 JIT 莉｣遐・㈹縲・
  - 譛ｪ譏蟆・・霍ｨ鬘ｵ隶ｿ髣ｮ襍ｰ蝗櫁ｰ・ｼ悟屓隹・冠髞吝ｹｶ蛛懈惻縲・
  - `svc` 隶ｩ JIT 蛛應ｸ具ｼ悟屓蛻ｰ Rust 螟・炊髯ｷ蜈･・梧園莉･螟・炊蜃ｽ謨ｰ驥悟庄莉･蜀肴ｬ｡隹・畑螳｢謌ｷ莉｣遐・ｼ亥ｵ悟･・run・峨・
  - `run()` 驕・芦 `until` 蝨ｰ蝮荳顔噪 svc 蟆ｱ扈捺據・幄ｿ占｡梧慮蝨ｨ `RET_ADDR` 謾ｾ莠・`svc #2`縲・
  - 螳ｿ荳ｻ蜀吝・蟾ｲ鄙ｻ隸題ｿ・ｻ｣遐∫噪鬘ｵ譌ｶ・御ｼ壻ｽｿ隸･闌・峩逧・JIT 郛灘ｭ伜､ｱ謨医・
  - 髯仙宛・壼宵謾ｯ謖・32 菴榊ｮ｢謌ｷ蝨ｰ蝮遨ｺ髣ｴ・帛宵譛・1 荳ｪ螟・炊蝎ｨ逧・峡蜊逶題ｧ・勣縲らｺｿ遞矩怙隕∵ｯ丈ｸｪ郤ｿ遞倶ｸ荳ｪ Jit・御ｸ・processor_id 荳榊酔縲・
- Cargo features・啻dynarmic`縲～unicorn`・・PL・会ｼ碁ｻ倩ｮ､驛ｽ蠑縲Ａ--no-default-features --features dynarmic` 譫・ｻｺ蜃ｺ逧・DLL 荳榊性 GPL 莉｣遐√・
- 霑占｡梧慮蟶・ｱ・・

  | 蛹ｺ蝓・| 蝨ｰ蝮 |
  |---|---|
  | 譯ｩ | 0x1000_0000 |
  | 謨ｰ謐ｮ | 0x1010_0000 |
  | 蝣・| 0x2000_0000窶・x4000_0000 |
  | 蠎・| 0x4000_0000 襍ｷ |
  | 譬磯｡ｶ | 0x8000_0000 |

- Java 萓ｧ・・
  - `NativeRewriter` 謚・native 譁ｹ豕募柱 `System.loadLibrary` 謾ｹ蜀吩ｸｺ隹・畑 `apk2win.runtime.NativeBridge`縲・
  - `AppRegistry` 螳芽｣・慮謚・`.so` 隗｣蜴句芦 `/data/app/<pkg>/lib/arm64`縲・

## 譫・ｻｺ荳取ｵ玖ｯ・

``powershell
.\native\build.ps1                       # release 譫・ｻｺ a2w_native.dll
.\native\build.ps1 test '--' '--nocapture'
``

- 蟾･蜈ｷ體ｾ荳榊惠 PATH 荳奇ｼ碁・蝨ｨ build.ps1 驥碁・鄂ｮ・・
  - Rust・啻G:\tools\rustup`縲～G:\tools\cargo`
  - CMake・啻G:\tools\cmake`
  - VS Build Tools・啻D:\BuildTools`
  - Windows SDK・啻D:\Windows Kits\10`
  - NDK・啻G:\android-sdk\ndk\30.0.16248370`
  - JDK 21・啻%USERPROFILE%\.jdks\jdk-21`・・apk2win.ps1` 蝨ｨ JAVA_HOME 荳肴弍 21+ 譌ｶ閾ｪ蜉ｨ蜴ｻ霑咎㈹謇ｾ・・
- dynarmic 貅千∝惠 `G:\tools\src\dynarmic`・・zahar-emu fork・悟ｭ先ｨ｡蝮怜ｷｲ諡牙叙・会ｼ沓oost 螟ｴ譁・ｻｶ蝨ｨ `G:\tools\src\boost`縲・
- 譛ｺ蝎ｨ蜀・ｭ伜ｾ育ｴｧ・育ｺｦ 6.4 GB・峨Ｄl.exe 郛冶ｯ・dynarmic 譌ｶ莨壼・ｺ｢蜃ｺ・瑚ｦ∫畑 `$env:CARGO_BUILD_JOBS='1'`・幃｢・ｼ冶ｯ大､ｴ蟾ｲ蜈ｳ髣ｭ縲ょｦよ棡 Ninja 蝨ｨ驟咲ｽｮ髦ｶ谿ｵ蟠ｩ貅・ｼ悟唖謗・`native\target\release\build\a2w-native\<hash>\out\build` 蜀咲ｼ悶・
- C: 蜥・D: 蜃荵取ｻ｡莠・ｼ梧園譛我ｸ懆･ｿ謾ｾ G:縲・
- 霑占｡悟ｺ皮畑蟷ｶ謌ｪ蝗ｾ・・

``powershell
$env:APK2WIN_OPTS = '"-Dapk2win.script=wait:6000;shot:G:\tools\tmp\x.png;quit"'; .\apk2win.ps1 run com.example.hellojni
``

  閼壽悽蜻ｽ莉､隗・README・・tap:X,Y` 遲会ｼ峨・

## 蟒ｺ隶ｮ逧・ｸ倶ｸ豁･・・3.3・・

蜿り・unidbg 逧・★豕包ｼ・

1. 蜉霓ｽ逵溷ｮ・bionic・・libc.so`縲～libm.so`縲～libdl.so`縲～linker` 逧・arm64 迚域悽・悟庄莉･莉・unidbg 逧・Maven 蛹・㈹諡ｿ・峨・
2. 蝨ｨ `Runtime` 逧・`svc #0` 蛻・髪螳樒鴫 Linux syscall 讓｡諡滂ｼ嗄map縲｜rk縲｛penat 譏蟆・芦陌壽供 rootfs縲’utex縲…lone 遲峨・
3. 辜ｭ轤ｹ蜃ｽ謨ｰ・・emcpy縲［alloc・牙庄莉･扈ｧ扈ｭ逕ｨ螳ｿ荳ｻ螳樒鴫縲・
4. 郤ｿ遞具ｼ壽ｯ丈ｸｪ螳｢謌ｷ郤ｿ遞倶ｸ荳ｪ `DynarmicCpu`・亥・莠ｫ蜀・ｭ假ｼ碁怙隕∵滑蜀・ｭ伜柱 Jit 諡・ｼ・会ｼ御ｸ荳ｪ蜈ｱ莠ｫ逧・ExclusiveMonitor縲・
5. 荵句錘蜴ｻ謗・`bridge.rs` 驥檎噪蜈ｨ螻髞∝柱蠏悟･苓ｰ・畑髯仙宛・檎┯蜷取伽荳荳ｪ蟶ｦ .so 逧・F-Droid 蠎皮畑蛛夂ｫｯ蛻ｰ遶ｯ豬玖ｯ輔・

M3.3 蠖灘燕螳樒鴫扈・鰍・哭inux AArch64 syscall 郛門捷莉・`x8` 隸ｻ蜿厄ｼ悟盾謨ｰ莉・`x0..x5` 隸ｻ蜿厄ｼ帛ｮ樒鴫 `clock_gettime`縲～getpid/gettid`縲「id/gid 譟･隸｢縲∝諺蜷榊柱遘∵怏譁・ｻｶ `mmap`縲～brk`縲～munmap`縲～mprotect`・御ｻ･蜿雁渕莠・host 譁・ｻｶ API 逧・`openat/read/write/close/lseek/ftruncate/fstat/newfstatat`縲ら嶌蟇ｹ蜥檎ｻ晏ｯｹ Android 霍ｯ蠕・・莉手ｿ帷ｨ句ｽ灘燕逧・rootfs 逶倡ｬｦ隗｣譫撰ｼ梧拠扈・`..` 蜥・rootfs 螟夜Κ霍ｯ蠕・Ａopenat` 證よ慮蜿ｪ謗･蜿・`AT_FDCWD`・帶枚莉ｶ蜈ｱ莠ｫ譏蟆・嘯荳肴髪謖・ｼ茎tat 逧・ｮｾ螟・捷/inode/link count 譏ｯ蜊菴榊ｼ縲ょｷｲ謗･蜈･ API23 bionic 逧・ｯ暮ｪ悟刈霓ｽ霍ｯ蠕・ｼ御ｽ・ｰ壽悴螳樣刔蜉霓ｽ・帷ｺｿ遞区髪謖∵悴蠑蟋九るｻ倩ｮ､蜿悟錘遶ｯ release 譫・ｻｺ騾夊ｿ・ｼ帛ｰ壽悴霍第ｵ玖ｯ輔・

M3.3f1・啻native/fetch-bionic.ps1` 莉・`unidbg-android:0.9.9` 謠仙叙 SDK23 arm64 邉ｻ扈溷ｺ灘芦蠢ｽ逡･逶ｮ蠖・`rootfs/system/lib64`・悟ｹｶ譽譟･ SHA-1縲ょ刈霓ｽ蝎ｨ邇ｰ蝨ｨ莨伜・譽譟･萓晁ｵ・`.so` 逧・酔逶ｮ蠖包ｼ悟・譽譟･ `/system/lib64`・嫣libc.so` 蜥・`libm.so` 荳榊・陲ｫ HLE 蜷咲ｧｰ陦ｨ諡ｦ謌ｪ縲ょ宵遑ｮ隶､閼壽悽謠仙叙蜥碁ｻ倩ｮ､ release 譫・ｻｺ騾夊ｿ・ｼ悟ｰ壽悴謇ｧ陦悟刈霓ｽ謌門ｺ皮畑鬪瑚ｯ√・PI 23 蠎楢ｾ・立・嫦ionic 蛻晏ｧ句喧萓晁ｵ也噪 syscall 隕・尠霑倅ｸ榊ｮ梧紛縲・

M3.3f2 鬪瑚ｯ・ｼ・oubao-dsf4.1・会ｼ哂PI23 `libc.so` 荳ｭ逧・`pthread_getspecific` 隸ｻ蜿・`TPIDR_EL0 + 8` 菴應ｸｺ TLS 謖・宙・帛次蜈域滑 guest tid `1` 蜀吝惠隸･蟄玲ｮｵ・瑚ｧｦ蜿大慍蝮 `0xe9` 逧・撼豕戊ｮｿ髣ｮ縲ら鴫蝨ｨ隸･蟄玲ｮｵ謖・髄讓｡諡・TLS 蟄伜お・悟ｹｶ荳ｺ蜊慕ｺｿ遞句惻譎ｯ螳樒鴫 futex WAIT/WAKE 陦御ｸｺ縲Ａhellojni` 菴ｿ逕ｨ逵溷ｮ・bionic 蜷ｯ蜉ｨ謌仙粥・繰NI 蟄礼ｬｦ荳ｲ蠕霑疲ｭ｣蟶ｸ・檎せ蜃ｻ `fib(30)` 豁｣蟶ｸ・帛次逕滓ｵ玖ｯ・5 鬘ｹ蜈ｨ驛ｨ騾夊ｿ・ｼ慧ynarmic 逧・fib(30) 郤ｦ 10 ms縲ゞnicorn 郤ｦ 251 ms縲りｿ占｡御ｸｭ莉肴怏譛ｪ螳樒鴫 syscall 167 逧・撼閾ｴ蜻ｽ隴ｦ蜻奇ｼ帛､夂ｺｿ遞句柱螳梧紛 bionic 蜈ｼ螳ｹ莉肴悴謾ｯ謖√・

M3.5 逵溷ｮ・APK 蜈ｼ螳ｹ諤ｧ鬪瑚ｯ・ｼ・026-12-07・慧oubao-dsf4.1・会ｼ壻ｻ・`meshtastic/Meshtastic-Android` 螳俶婿 GitHub Release 荳玖ｽｽ F-Droid arm64 APK `v2.8.5`・郡HA-256 `5c66c776f254dc6bced5d52a3939d47c4fb2329482fbb34227a9712b677d9723` 荳・Release API digest 荳閾ｴ・窟PK v2 遲ｾ蜷肴怏謨茨ｼ檎ｭｾ蜷崎ｯ∽ｹｦ SHA-256 `a93b456568c175db0800a09f06777f892d812432adb8a3df73bc3e7f06c80c6d`縲ょ桁蜀・怏 10 荳ｪ arm64 `.so`縲ょ・蟋・192 MB 蝣・柱驥崎ｯ・512/768 MB 驛ｽ蝨ｨ dex2jar 霓ｬ謐｢譌ｶ OOM・帛ｰ・ｽｬ謐｢蝎ｨ謾ｹ荳ｺ霍ｳ霑・ｸ榊盾荳手ｿ占｡檎噪 DEX debug 蜈・焚謐ｮ蜷趣ｼ・68 MB 荳区・蜉溷ｮ芽｣・ｼ瑚ｽｬ謐｢ 2,220 荳ｪ邀ｻ・御ｽ・怏 3 荳ｪ譁ｹ豕戊ｽｬ謐｢螟ｱ雍･・亥性 `CotXmlParser.parse`・窟SM `Too many allocated bytes`・峨ょ・谺｡蜷ｯ蜉ｨ譌ｶ `kotlinx.coroutines.Job$Key.<clinit>` 陲ｫ髞呵ｯｯ霓ｬ謐｢荳ｺ蟇ｹ `java/lang/Object` 謇ｧ陦・`putstatic Job$Key`・繰VM `VerifyError`・悟ｺ皮畑譛ｪ霑帛・ Activity・系ative `.so` 蟆壽悴蜉霓ｽ縲・PK 菴堺ｺ取悽譛ｺ蠢ｽ逡･逶ｮ蠖・`.cache/apks/androidApp-fdroid-arm64-v8a-release.apk`縲・

M3.5 DEX 霓ｬ謐｢霍溯ｿ幢ｼ・oubao-dsf4.1・会ｼ壽眠蠅・DEX visitor 謖画婿豕墓噺髮・`new-instance` 邀ｻ蝙具ｼ悟ｹｶ菫ｮ豁｣ dex2jar 蟆・ｭ千ｱｻ蛻・・鄙ｻ隸第・辷ｶ邀ｻ `NEW` 逧・ュ蜀ｵ・娥eshtastic 螳芽｣・亳谿ｵ蜷域・莠・3,013 荳ｪ譫・蝎ｨ・形javap` 譽譟･ `JobSupport.invokeOnCompletion` 譏ｾ遉ｺ `InvokeOnCancelling` 荳・`InvokeOnCompletion` 逧・・驟咲ｱｻ蝙区ｭ｣遑ｮ縲ょｺ皮畑莉榊惠 Robolectric 蛻帛ｻｺ蠎皮畑譌ｶ謚帛・ `VerifyError`・碁漠隸ｯ蟶ｧ譏ｾ遉ｺ `Object` 荳・`JobNode` 邀ｻ蝙倶ｸ榊源驟搾ｼ御ｸ取｣譟･霑・噪逕滓・ JAR 蟄苓鰍遐∽ｸ堺ｸ閾ｴ・帶ｲ咏ｮｱ荳ｭ逧・ｮ樣刔邀ｻ譚･貅仙ｰ壽悴螳壻ｽ搾ｼ梧悴霑帛・ Activity・悟次逕溷ｺ捺ｲ｡譛牙刈霓ｽ縲・EX 霓ｬ謐｢蜿ｦ譛・3 荳ｪ譁ｹ豕募､ｱ雍･逧・琉鬚倅ｻ榊惠縲りｯ･ APK蟆壽悴遶ｯ蛻ｰ遶ｯ霍鷹壹・

DEX 蝗槫ｽ抵ｼ・oubao-dsf4.1・会ｼ壻ｽｿ逕ｨ譁ｰ霓ｬ謐｢蝎ｨ驥肴眠螳芽｣・ｹｶ蜷ｯ蜉ｨ `samples/hellojni/hellojni.apk`・窟PI23 bionic縲～JNI_OnLoad` 蜥碁ｦ門ｱ城夊ｿ・ｼ井ｻ肴怏髱櫁・蜻ｽ syscall 167 隴ｦ蜻奇ｼ会ｼ幃㍾譁ｰ螳芽｣・F-Droid Editor 1.98 蟷ｶ蜷ｯ蜉ｨ蛻ｰ鬥門ｸｧ騾夊ｿ・よ穐蝗ｾ蛻・悪蝨ｨ `.cache/shots/hellojni-postdexfix.png` 蜥・`.cache/shots/editor-postdexfix.png`縲・eshtastic 逧・VerifyError 莉肴悴隗｣蜀ｳ縲・

Termux 蟇ｹ辣ｧ・・oubao-dsf4.1・会ｼ壼ｮ俶婿 `termux/termux-app` v0.118.3 arm64 APK 逧・SHA-256 荳朱囂 Release 蜿大ｸ・噪 checksum 譁・ｻｶ荳閾ｴ・計2 遲ｾ蜷埼ｪ瑚ｯ・夊ｿ・ｼ帛ｮ芽｣・所 460 荳ｪ邀ｻ逧・ｽｬ謐｢謌仙粥縲ょ星蜉ｨ譌ｶ蝨ｨ `TermuxActivity.onCreate` 隸ｻ蜿・credential-encrypted SharedPreferences 螟ｱ雍･縲よ焔蜉ｨ蟆・Robolectric `UserManager.isUserUnlocked()` 隶ｾ荳ｺ true 蜷手ｯ･蟄伜お譽譟･莉榊､ｱ雍･・幄ｯ･荳ｴ譌ｶ謾ｹ蜉ｨ蟾ｲ謦､髞・卦ermux native 蠎灘ｰ壽悴蜉霓ｽ縲よｭ､扈捺棡陦ｨ譏手ｿ倬怙螳悟埋霑占｡梧慮 Direct Boot/逕ｨ謌ｷ蟄伜お迥ｶ諤√・

Apotris 蟇ｹ辣ｧ・・oubao-dsf4.1・会ｼ壻ｻ・`SanGraphic/Apotris-Android` 螳俶婿 Nightly Release 闔ｷ蜿・arm64 APK・郡HA-256 `5906b2e520f03563e2b3495a02e2b53ce7de33c388e21fd53b7a864c2d3dcca8` 荳・Release API digest 荳閾ｴ・窟PK 遲ｾ蜷埼ｪ瑚ｯ・夊ｿ・Ａcom.apotris.android` v4.1.1b 謌仙粥螳芽｣・ｹｶ蜷ｯ蜉ｨ蛻ｰ `ApotrisActivity`・嫣libmain.so` 蜿・API23 bionic縲〕ibz縲〕ibc++ 萓晁ｵ門插螳梧・譏蟆・Ｏative 蛻晏ｧ句喧謇灘魂 `Pure virtual function called!` 蟷ｶ蜊｡蝨ｨ鬥門ｸｧ蜑搾ｼ碁囂蜷主・邇ｰ syscall 167縲・98縲・35縲・34縲・4縲・42 譛ｪ螳樒鴫隴ｦ蜻翫よｵ玖ｯ戊ｿ帷ｨ句ｷｲ荳ｭ豁｢・帶律蠢嶺ｿ晏ｭ伜惠蠢ｽ逡･逶ｮ蠖・`.cache/logs/com.apotris.android.log`縲りｯｴ譏主勘諤∝ｺ灘刈霓ｽ體ｾ霍ｯ蟾ｲ襍ｰ騾夲ｼ御ｽ・native 蛻晏ｧ句喧縲∫ｳｻ扈溷ｺ・HLE 蜥悟崟蠖｢蜉溯・莉堺ｸ崎ｶｳ莉･霑占｡檎悄螳槫ｺ皮畑縲・

Apotris syscall 謗呈衍・・oubao-dsf4.1・会ｼ壻ｸｺ譛ｪ螳樒鴫 syscall 譌･蠢怜刈蜈･ guest PC縲´R 蜥悟盾謨ｰ縲・potris 隹・畑莠・bionic `prctl(PR_SET_VMA_ANON_NAME)`・・67・形libc.so+0x6ac28`・峨～rt_sigaction(SIGABRT)`・・34・形+0x6a3b8`・牙柱 `rt_sigprocmask`・・35・形+0x6ad90`・会ｼ帛嘗譛・socket・・98・峨～_exit`・・4・牙柱 accept4・・42・峨ょｮ樒鴫莠・黒 guest 郤ｿ遞倶ｸ狗噪菫｡蜿ｷ disposition/mask 蟄伜叙・御ｻ･蜿雁諺蜷肴丐蟆・多蜷咲噪 no-op縲Ａcargo check --release --no-default-features --features unicorn` 騾夊ｿ・ｼ帛ｮ梧紛 DLL 譫・ｻｺ蝨ｨ MSVC link 髦ｶ谿ｵ莉･ LNK1108 螟ｱ雍･・井ｸｻ譛ｺ謠蝉ｺ､蜀・ｭ俶磁霑台ｸ企剞・会ｼ悟屏豁､霑吩ｸ我ｸｪ譁ｰ蛻・髪蟆壽悴體ｾ謗･霑・DLL・梧悴蟇ｹ APK 鬪瑚ｯ√・potris 逧・窶弃ure virtual function called!窶・譚･閾ｪ蜈ｶ `libmain.so` 蟇ｹ `__cxa_pure_virtual` 逧・ｯｼ蜈･・幄ｰ・畑菴咲ｽｮ蟆壽悴霑ｽ蛻ｰ・御ｻ肴弍鬥冶ｦ・native 蜷ｯ蜉ｨ髦ｻ蝪樒せ縲・

Apotris ELF/bionic 霍溯ｿ幢ｼ・oubao-dsf4.1・会ｼ壽伽蛻ｰ蟷ｶ菫ｮ豁｣ Goblin `DynamicInfo.init_array` 陲ｫ隗・激蛹匁・譁・ｻｶ蛛冗ｧｻ縲∝刈霓ｽ蝎ｨ蜊ｴ蠖・ELF 陌壽供蝨ｰ蝮菴ｿ逕ｨ逧・琉鬚假ｼ嫣DT_INIT` 蜥・`DT_INIT_ARRAY` 謾ｹ莉主次蟋句勘諤∵・ｭｾ隸ｻ蜿悶よｭ､蜑・`libmain.so` 逧・ｦ紋ｸｪ蛻晏ｧ句喧鬘ｹ陲ｫ隸ｯ隸ｻ荳ｺ `__cxa_pure_virtual`・帑ｿｮ豁｣蜷守｡ｮ隶､譁・ｻｶ荳ｭ逧・RELATIVE 驥榊ｮ壻ｽ肴ｭ｣遑ｮ謖・髄 `sdl2static_init`縲り｡･荳頑怙蟆・argc/argv/envp/auxv `KernelArgumentBlock` 蟷ｶ謾ｾ蜈･ bionic TLS preinit 讒ｽ蜷趣ｼ窟PI23 `libc.so` 蛻晏ｧ句喧扈ｧ扈ｭ蛻ｰ `pthread_setspecific`・御ｽ・惠 `libc.so+0x687fc` 蟇ｹ `0x198` 謇ｧ陦・unmapped write・帛ｰ・ｨ｡諡・TLS 菫晉蕗蛹ｺ謇ｩ螟ｧ蛻ｰ 64 KiB莉肴悴謾ｹ蜿倩ｯ･髞呵ｯｯ・碁怙螳悟埋 bionic 荳ｻ郤ｿ遞・TLS 蛻晏ｧ句喧縲６nicorn-only release 譫・ｻｺ騾夊ｿ・ｼ帛惠 `-Xmx512m` 荳矩㍾霍大庄螟咲鴫隸･髞呵ｯｯ縲よ腐髫懷書逕滉ｺ・`libmain.so` 蛻晏ｧ句喧蜑搾ｼ窟potris 莉肴悴蜷ｯ蜉ｨ縲６nicorn 蜷守ｫｯ逧・unmapped memory 隸頑妙邇ｰ蝨ｨ莨夊ｾ灘・隶ｿ髣ｮ邀ｻ蝙九∝慍蝮蜥悟ｮｽ蠎ｦ・嫣APK2WIN_NATIVE_TRACE=1` 莨壽黒闔ｷ `__cxa_pure_virtual` 蜥梧仞遉ｺ ELF 蛻晏ｧ句喧謨ｰ扈・驥榊ｮ壻ｽ堺ｿ｡諱ｯ縲・

M3.5 bionic 荳ｻ郤ｿ遞・TLS・・oubao-dsf4.1・会ｼ壽ｭ､蜑・libc.so 蛻晏ｧ句喧蝨ｨ `pthread_setspecific` 驥・`WRITE_UNMAPPED at 0x198` 蟠ｩ謗会ｼ梧ｹ蝗荳肴弍 TLS 螟ｪ蟆擾ｼ瑚梧弍 `TPIDR_EL0` 謖・髄逧・ｧｽ謨ｰ扈・㈹ slot 1 陲ｫ蜀呎・莠・・蠑慕畑縲・PI 23 逧・ｸ・ｱ譏ｯ `TPIDR_EL0 = &thread->tls[0]`・茎lot 1 蠢・｡ｻ謖・髄迢ｬ遶狗噪 `pthread_internal_t`・嬪ibc 逧・`__pthread_internal_add` 莨壼・ `thread->prev`・育ｺｿ遞句ｯｹ雎｡ +0x8・会ｼ瑚・蠑慕畑譌ｶ豁｣螂ｽ謚・slot 1 貂・峺・碁囂蜷・`pthread_setspecific` 隸ｻ `[TPIDR+8]` 蠕怜芦 0・渓ey data 關ｽ蛻ｰ `key*16+0xe8`・・ey 11 譌ｶ蜊ｳ 0x198・峨ら鴫蝨ｨ `Runtime::new` 謖・bionic 扈捺桷譫・荳ｻ郤ｿ遞句ｯｹ雎｡・啻tls[7]` 蝨ｨ +0xb0縲～key_data[141]` 蝨ｨ +0xe8縲～dlerror_buffer` 蝨ｨ譛ｫ蟆ｾ・梧ｻ驥・0xbb8・帛・ tid(+0x10)縲…ached_pid(+0x14)縲～pthread_attr_t` 逧・stack_base/size/guard・・0x20/+0x28/+0x30・峨［map_size=0・悟ｹｶ蝪ｫ螂ｽ slot0=self縲《lot1=thread縲《lot3=kernel args縲《lot5=guard縲ょ嘗陦･ HLE `timespec_get`・・ibmain 逧・nanotime.h 譁ｭ險螳・ｿ泌屓 TIME_UTC・瑚ｿ泌屓 0 莨夂峩謗･ abort・牙柱 Linux `writev`・・ionic 逧・律蠢・abort 霍ｯ蠕・ｼ峨りｯ頑妙蠅槫ｼｺ・啅nicorn 譛ｪ譏蟆・ｮｿ髣ｮ逧・漠隸ｯ菫｡諱ｯ蟶ｦ pc/sp/tpidr/x8/x9・形APK2WIN_WATCH=<蝨ｰ蝮>` 蜿ｯ霍溯ｸｪ莉ｻ諢・8 蟄苓鰍讒ｽ逧・・蜈･閠・・

M3.5 鬪瑚ｯ・ｼ・oubao-dsf4.1・会ｼ啻.\native\build.ps1 test --no-default-features --features unicorn` 荳・`--features dynarmic` 蝮・夊ｿ・ｼ敬ellojni 逧・bionic 蜉霓ｽ荳・fib(30) 諱｢螟搾ｼ悟ｹｶ譁ｰ蠅・`bionic_thread_layout_*` 蝗槫ｽ呈ｵ玖ｯ暮煤螳夂ｻ捺桷蛛冗ｧｻ縲Ｉellojni 蠎皮畑・育悄螳・JVM + APK 霍ｯ蠕・ｼ芽ｾ灘・ `Hello from arm64 native code!`縲～add(40,2)=42`縲～reverse("apk2win")=niw2kpa`・梧穐蝗ｾ `.cache/shots/hellojni-tls.png`縲・potris・・APK2WIN_CPU=unicorn`縲～APK2WIN_NATIVE_TRACE=1`縲～-Dapk2win.hostJvmArgs=-Xmx512m`・牙ｮ梧紛霍大ｮ・`libmain.so` 逧・DT_INIT/DT_INIT_ARRAY縲～JNI_OnLoad` 霑泌屓 0x10004縲ヾDL 逧・SetupJNI/AUDIO/CONTROLLER・碁ｦ門ｸｧ 5.1 遘抵ｼ梧律蠢嶺ｸｭ蟾ｲ譌譛ｪ螳樒鴫 syscall・帶穐蝗ｾ `.cache/shots/apotris-tls3.png` 譏ｾ遉ｺ Apotris 逧・ｧｦ螻乗焔譟・ｼ井ｸ頑婿貂ｸ謌冗判髱｢莉埼ｻ托ｼ悟ｱ・M4 逧・GLES・峨・potris 蝨ｨ UI 郤ｿ遞玖ｷ・`nativeRunMain`・梧嘯荳埼怙隕・`clone`/`pthread_create`・檎ｺｿ遞区髪謖∽ｻ肴弍荳倶ｸ豁･縲るｻ倩ｮ､逧・曙蜷守ｫｯ譫・ｻｺ・・.\native\build.ps1`・我ｹ溽畑 dynarmic 螟崎ｷ台ｺ・ｸ谺｡・啻libmain.so` 178 ms 螳梧・蜉霓ｽ・碁ｦ門ｸｧ 5.8 s・梧穐蝗ｾ `.cache/shots/apotris-dynarmic.png`縲・

M3.5 隨ｬ莠御ｸｪ逵溷ｮ槫ｺ皮畑・哥-Droid 螳｢謌ｷ遶ｯ・・oubao-dsf4.1・会ｼ壻ｻ・`f-droid.org/F-Droid.apk` 荳玖ｽｽ 2.0.3・・2,774,751 蟄苓鰍・郡HA-256 `DAC55A0D17B1EDF7E7286B48CFBD70C7C52FBB32A00AF062C68830A437C47959`・会ｼ悟ｮ芽｣・､ｧ APK 髴 `APK2WIN_OPTS='"-Xmx900m"'`・亥星蜉ｨ蝎ｨ鮟倩ｮ､ `-Xmx192m`・慧ex2jar 髦ｶ谿ｵ莨・OOM・峨りｿ吩ｸｪ蠎皮畑螟ｧ縲∝､・dex縲∫ｺｯ Kotlin・御ｸ谺｡證ｴ髴ｲ莠・DEX竊谷VM 霓ｬ謐｢逧・屁荳ｪ逵溷ｮ樒ｼｺ髯ｷ・檎鴫蟾ｲ蜈ｨ驛ｨ菫ｮ豁｣・域署莠､ `fix(launcher)`・会ｼ・

1. class 譁・ｻｶ邀ｻ郤ｧ菫ｮ鬣ｰ隨ｦ・咼EX 謚・`ACC_STATIC` 荵狗ｱｻ蟶ｦ蝨ｨ邀ｻ荳奇ｼ繰VM 逶ｴ謗･ `ClassFormatError`縲よ眠蠅・`legalClassAccess` 蠖剃ｸ蛹也ｱｻ郤ｧ譬・ｿ励・
2. `InnerClasses` 螻樊ｧ驥碁㍾螟堺ｺ・酔荳螂嶺ｿｮ鬣ｰ隨ｦ・粂otSpot 荵滉ｼ壽｡鬪鯉ｼ梧ｭ､譌ｶ謚･髞吩ｿ｡諱ｯ謖・髄逧・弍**螟夜Κ邀ｻ**・啻Illegal class modifiers in class .../KClassImpl: 0x419` 螳樣刔譚･閾ｪ螳・・驛ｨ逧・`KClassImpl$WhenMappings` 譚｡逶ｮ・・0x0419` = `final + abstract + static`・峨よ眠蠅・`legalInnerAccess`・夐撼謌仙遭邀ｻ蜴ｻ謗・static/private/protected・梧磁蜿｣蜴ｻ final 陦･ abstract・形final+abstract` 蜴ｻ final縲よ悽谺｡ F-Droid 蠖剃ｸ蛹紋ｺ・7,362 螟・・
3. dex2jar 蜿ｪ霎灘・ class・窟PK 驥檎噪 `META-INF/services/*` 蜈ｨ荳｢・悟ｯｼ閾ｴ `kotlinx-coroutines` 謇ｾ荳榊芦 Main dispatcher・・Module with the Main dispatcher is missing`・会ｼ窟CRA 遲・ServiceLoader 譯・楔蜷梧ｷ螟ｱ謨医りｽｬ謐｢譌ｶ謾ｹ荳ｺ謚・12 荳ｪ譛榊苅豕ｨ蜀梧枚莉ｶ荳襍ｷ螟榊宛霑・jar縲・
4. 荵句燕謖・`classesN.dex` 騾蝉ｸｪ隹・畑 dex2jar・瑚ｷｨ dex 逧・磁蜿｣隹・畑陲ｫ隸第・ `invoke-virtual`・瑚ｿ占｡梧慮謚･ `IncompatibleClassChangeError: ... must be InterfaceMethodref constant`・・org.acra.plugins.Plugin.enabled`・峨よ隼荳ｺ逕ｨ `MultiDexFileReader` 荳谺｡諤ｧ隸ｻ蜈･謇譛・dex 蜀崎ｽｬ謐｢・悟嘗蜉 `fixInterfaceCallSites` 蜈懷ｺ包ｼ域悽谺｡菫ｮ豁｣ 823 譚｡ invoke 謖・ｻ､・峨・

扈捺棡・哥-Droid 2.0.3 邇ｰ蝨ｨ閭ｽ螳梧・螳芽｣・‥ex 霓ｬ謐｢縲？ilt 萓晁ｵ匁ｳｨ蜈･荳・ACRA 蛻晏ｧ句喧・瑚ｷ大芦 `App.onCreate` 荵句錘・梧燕蝨ｨ譁ｰ菴咲ｽｮ螟ｱ雍･窶披覗VerifyError`・・androidx/work/Configuration.<init>` @188・形java/lang/Object` 荳・`androidx/work/WorkerFactory` 蜀ｲ遯・ｼ峨りｿ呎弍 dex2jar 螟咲畑蟇・ｭ伜勣蟇ｼ閾ｴ螻驛ｨ蜿倬㍼邀ｻ蝙句粋蟷ｶ謌・`Object` 逧・・琉鬚假ｼ碁怙隕∵潔蟇・ｭ伜勣諡・ｱ驛ｨ蜿倬㍼・井ｸ・Meshtastic 逧・`VerifyError` 蜷梧ｺ撰ｼ会ｼ悟ｱ樔ｸ倶ｸ驥檎ｨ狗｢代・

蝗槫ｽ抵ｼ・oubao-dsf4.1・会ｼ夂畑譁ｰ霓ｬ謐｢蝎ｨ驥崎｣・ｹｶ蜷ｯ蜉ｨ F-Droid Editor 1.98 豁｣蟶ｸ・碁ｦ門ｸｧ 5.8 s・梧穐蝗ｾ `.cache/shots/editor-check2.png`・妁potris 荳・hellojni 譛ｪ蜿怜ｽｱ蜩搾ｼ郁ｽｬ謐｢荳・native 螻よ裏莠､髮・ｼ峨・-Droid 譌･蠢怜惠 `.cache/logs/fdroid-run7.out.txt`縲・

## 蟾ｲ遏･蟆城琉鬚・

- Robolectric 逧・劒諡滓慮髓溯ｮｩ蠎皮畑閾ｪ蟾ｱ豬狗噪閠玲慮譏ｾ遉ｺ荳ｺ 0 ms縲・
- 豈乗ｬ｡蜷ｯ蜉ｨ譛我ｸ陦・PowerShell 逧・`NativeCommandError` 霎灘・・梧弍 cargo 蜀・stderr 騾謌千噪・御ｸ榊ｽｱ蜩咲ｻ捺棡縲・

M3.6 F-Droid 蜷ｯ蜉ｨ體ｾ扈ｧ扈ｭ謇馴夲ｼ・oubao-dsf4.1・会ｼ壻ｿｮ螳・ACRA/WorkManager 荵句錘・悟星蜉ｨ髦ｶ谿ｵ逧・､ｱ雍･荳霍ｯ襍ｰ蛻ｰ縲檎阜髱｢閭ｽ蜃ｺ譚･縲阪りｿ吩ｸ霓ｮ蜿磯ｮ蛻ｰ蝗帑ｸｪ DEX竊谷VM 郛ｺ髯ｷ・・
1. `INVOKESPECIAL` 謖・髄髣ｴ謗･辷ｶ謗･蜿｣・壻ｸ贋ｸ霓ｮ謚雁ｮ・剄郤ｧ謌・`invokeinterface`・檎ｻ捺棡 bridge 譁ｹ豕戊・蟾ｱ隹・・蟾ｱ・・ShortHashCollector.enabled` 竊・`StackOverflowError`・峨よ隼謌先ｲｿ辷ｶ邀ｻ體ｾ謇ｾ蝗樒悄豁｣螢ｰ譏手ｯ･譁ｹ豕慕噪邀ｻ・・BaseReportFieldCollector.enabled`・会ｼ檎｡ｮ螳樊ｲ｡譛臥ｱｻ螢ｰ譏取慮謇崎・剔謗･蜿｣縲・
2. R8 逧・`invoke-super` 閾ｪ謖・ｼ・RepositoryDaoInt.clear`・会ｼ啻owner == 譛ｬ邀ｻ`譌ｶ闍･逶ｴ謗･謚・owner 蜉霑・`interfaces`・梧磁蜿｣蟆ｱ謌蝉ｺ・・蟾ｱ逧・宛謗･蜿｣・形ClassCircularityError`縲よ隼荳ｺ蜈域伽辷ｶ謗･蜿｣髣ｭ蛹・㈹螢ｰ譏手ｯ･譁ｹ豕慕噪謗･蜿｣・悟・謇ｾ Kotlin `$DefaultImpls` 逧・撕諤∝ｮ樒鴫・・invokestatic DefaultImpls.clear(this, x)`・会ｼ碁・荳崎｡悟ｰｱ蜴滓ｷ菫晉蕗縲・
3. 螳ｽ蛟ｼ・・ong/double・・*蜿よ焚**陲ｫ蜊墓ｧｽ荳ｴ譌ｶ蛟ｼ隕・尠・啻CrashReportData.put(ReportField, long)` 驥・`astore_3` 蜴区脂莠・盾謨ｰ鬮伜濠蟄暦ｼ形lload_2` 隸ｻ蛻ｰ蝙・慇縲ＡrepairWideLocalClobber` 蜴滓擂蜿ｪ霍溯ｸｪ譁ｹ豕穂ｽ馴㈹逧・`lstore/dstore`・檎鴫蝨ｨ莉取婿豕墓緒霑ｰ隨ｦ謚雁ｮｽ蜿よ焚荵溽匳隶ｰ霑帛悉縲・
4. 遖ｻ郤ｿ鬪瑚ｯ∝ｷ･蜈ｷ・啻VerifyAll.java`・・SM `CheckClassAdapter` + SimpleVerifier・慶lasspath 蟶ｦ app.jar 荳・android-35-stubs.jar・牙庄髱呎∝・蜃ｺ謇譛我ｼ夊｢ｫ JVM 諡堤ｻ晉噪邀ｻ・御ｸ埼怙隕∬ｧｦ蜿題ｿ占｡後・-Droid 2.0.3 莉・18 荳ｪ蝮冗ｱｻ髯榊芦 16 荳ｪ・亥黄荳狗噪譏ｯ androidx.window 逧・fold 逶ｸ蜈ｳ邀ｻ蜥・okhttp 逧・BouncyCastle/Http2 蛻・髪・碁・荳肴弍荳ｻ霍ｯ蠕・ｼ峨・

邇ｰ迥ｶ・哥-Droid 2.0.3 鬥門ｸｧ 6.8 s・轡iscover / Search / My apps 荳我ｸｪ鬘ｵ髱｢蜿ｯ豁｣蟶ｸ蛻・困・域穐蝗ｾ `.cache/shots/nav-search.png`縲～nav-myapps.png`・峨ゆｻ灘ｺ灘酔豁･・育悄螳櫁＃鄂第級 index-v1・牙ｰ壽悴鬪瑚ｯ√・

蝗樣・・oubao-dsf4.1・会ｼ夂ｬｬ 3 譚｡螳ｽ蜿よ焚謾ｹ蜉ｨ蝨ｨ 14:25 荵句錘逧・桷蟒ｺ荳願ｮｩ F-Droid 蜷ｯ蜉ｨ逶ｴ謗･騾蜃ｺ・域裏霎灘・・憩xit 10・会ｼ悟ｷｲ莉取ｺ千∵彫荳具ｼ檎ｭ臥｣∫尨閻ｾ蜃ｺ譚･蜀埼㍾郛也｡ｮ隶､縲・

M3.7 F-Droid 逵滓ｭ｣霍鷹夲ｼ・oubao-dsf4.1・会ｼ壻ｸ贋ｸ霓ｮ"蜷ｯ蜉ｨ蜊ｳ髱咎ｻ・exit 10"逧・ｹ蝗荳肴弍霓ｬ謐｢蝎ｨ・瑚梧弍 Robolectric 逧・Windows 蛻・髪・悟刈荳贋ｸ螟・眠逧・ｮｽ讒ｽ蜀ｲ遯√・

1. 騾蜃ｺ遐・10 逧・擂貅仙ｷｲ螳壻ｽ搾ｼ啻System.exit(10)` 竊・`org.acra.util.ProcessFinisher.killProcessAndExit` 竊・`ACRA ReportExecutor.execute`縲ょ叉譟蝉ｸｪ蜷主床郤ｿ遞区鴨莠・悴螟・炊蠑ょｸｸ・窟CRA 謗･邂｡蜷取潔驟咲ｽｮ扈捺據霑帷ｨ九ょｮ・酔譌ｶ蟆晁ｯ墓滑謚･蜻雁・謌・`2026-12-07T17:13:11.486+0900.stacktrace`・・indows 髱樊ｳ墓枚莉ｶ蜷搾ｼ悟性蜀貞捷・俄・ 蜀咏尨螟ｱ雍･ 竊・逶ｴ謗･ kill・幃囂蜷・F-Droid 諡芽ｵｷ `CrashActivity` 蜴ｻ隸ｻ霑吩ｻｽ謚･蜻奇ｼ悟処謚・`FileNotFoundException`縲よ園莉･ exit 10 蜿ｪ譏ｯ ACRA 逧・噺蟆ｾ蜉ｨ菴懶ｼ悟ｼょｸｸ譛ｬ霄ｫ陲ｫ蜷樊脂莠・・
2. 諡ｿ蛻ｰ逵溷・逧・萱豕包ｼ啻-Dapk2win.dumpUncaught` 莉・`HostMain.main` 驥後∝ｺ皮畑蜷ｯ蜉ｨ**荵句燕**蟆ｱ陬・・蟾ｱ逧・`UncaughtExceptionHandler`・悟ｹｶ蠑荳荳ｪ 5 ms 霓ｮ隸｢逧・恚髣ｨ迢礼ｺｿ遞倶ｸ肴妙謚｢蜊・亥ｺ皮畑蜷ｯ蜉ｨ譌ｶ莨夂畑 ACRA 隕・尠鮟倩ｮ､ handler・峨ょ次譚･逧・豈丞ｸｧ驥崎ｮｾ"螟ｪ譎壺披泌ｴｩ貅・書逕溷惠 `Application.onCreate` 驥鯉ｼ育ｺｦ 4.6 s・会ｼ碁ｦ門ｸｧ霑俶ｲ｡蜃ｺ譚･縲・
3. 逵溷・荳・啻org.robolectric.shadows.ShadowContextImpl.getDatabasePath` 逧・"Windows is an abomination" 蛻・髪蜿ｪ謖・`\` 蛻・・・碁∞蛻ｰ逕ｨ `/` 蜀咏噪扈晏ｯｹ霍ｯ蠕・ｼ・obolectric 扈・WorkManager 逧・`G:/窶ｦ/org.fdroid.fdroid-dataDir/no_backup/androidx.work.workdb`・牙ｰｱ `substring(0, -1)`・梧鴨 `StringIndexOutOfBoundsException`縲よ眠蠅樊悽蝨ｰ shadow `ShadowWindowsDatabasePath` 蜈域滑蛻・囈隨ｦ蠖剃ｸ蛹悶よｳｨ諢・`android.app.ContextImpl` 譏ｯ髫占酪邀ｻ縲∽ｸ榊惠郛冶ｯ醍ｱｻ霍ｯ蠕・ｸ奇ｼ形@Implements` 蠢・｡ｻ逕ｨ `className` 蟄礼ｬｦ荳ｲ蠖｢蠑上・
4. 逵溷・莠鯉ｼ啻okhttp3/internal/http2/Http2Writer.{pushPromise,headers}` 驥・DEX 謚・monitor 蠑慕畑蝪櫁ｿ帑ｸ荳ｪ蟇・ｭ伜勣・悟錘髱｢蜿育畑蜷御ｸ蟇ｹ蟇・ｭ伜勣謾ｾ螳ｽ蛟ｼ・・astore 10` / `monitorenter` / `lstore 9` / 窶ｦ / `aload 10`・会ｼ繰VM 譬｡鬪悟勣謚･ `Type long_2nd is not assignable to reference type`縲ＡrepairWideLocalClobber` 譁ｰ蠅・謚雁ｮｽ蛟ｼ謖ｪ襍ｰ"逧・渚蜷題ｧ・・・御ｽ・*蜿ｪ蟇ｹ monitor 讒ｽ逕滓譜・御ｸ泌宵蝨ｨ隸･ monitor 逧・store 譌ｩ莠主ｮｽ蛟ｼ store 譌ｶ逕滓譜**窶披泌凄蛻吩ｼ夊ｯｯ莨､・郁ｯ戊ｿ・夂畑 liveness 蛻､螳夲ｼ哥-Droid 荳贋ｻ・4 螟・垓豸ｨ蛻ｰ 10,065 螟・ｼ瑚ｿ俶滑 `SnapshotKt.overwritableRecord` 謾ｹ蝮上∝星蜉ｨ逶ｴ謗･ VerifyError・峨ら鴫蝨ｨ螳ｽ讒ｽ菫ｮ螟・6 螟・ｼ・ 螟・立逧・+ Http2Writer 逧・2 螟・・

鬪瑚ｯ・ｼ・:\apk2win縲～APK2WIN_HOME` 蟾ｲ霑∝屓鬘ｹ逶ｮ譬ｹ・会ｼ・
- 鬥門ｸｧ 7.0窶・.7 s・形run` 豁｣蟶ｸ exit 0・梧裏 ACRA 謚･蜻翫・
- 轤ｹ "Fetch repositories" 逵溯＃鄂大酔豁･謌仙粥・形rootfs\data\user\0\org.fdroid.fdroid\databases\fdroid_db` 187.9 MB・御ｸ区ｬ｡霑占｡檎峩謗･隸ｻ郛灘ｭ倥・
- Discover 譏ｾ遉ｺ螳梧紛逶ｮ蠖包ｼ哢ew apps / Recently updated / Most downloaded / Categories・悟崟譬・ｸ守ｼｩ逡･蝗ｾ・育ｽ醍ｻ懷崟迚・ｼ蛾・閭ｽ貂ｲ譟薙・
- Search 霎灘・ "mail" 蜃ｺ扈捺棡・・low Mail縲゜-9 Mail縲ゝuta Mail窶ｦ・会ｼ悟ｺ皮畑隸ｦ諠・｡ｵ豁｣蟶ｸ・井ｽ懆・∵峩譁ｰ譌ｶ髣ｴ縲！nstall 謖蛾聴縲∵穐蝗ｾ蜊菴阪´inks・峨・

隹・ｯ募ｼ蜈ｳ・磯ｻ倩ｮ､蜈ｨ蜈ｳ・会ｼ啻-Dapk2win.dumpUncaught`・亥星蜉ｨ蜑崎｣・crash reporter + 逵矩葎迢暦ｼ峨～-Dapk2win.traceExit`・域遠蜊ｰ蟷ｶ髦ｻ譁ｭ exit・碁怙驟・`-Djava.security.manager=allow`・峨～-Dapk2win.debugHost`・亥ｭ占ｿ帷ｨ矩蜃ｺ遐∽ｸ主ｮ梧紛蜻ｽ莉､陦鯉ｼ峨～-Dapk2win.debugWide`・亥ｮｽ讒ｽ謳ｬ遘ｻ謇灘魂・峨～-Dapk2win.seedOnly=<邀ｻ蜷・`・亥ｮｽ蜿よ焚菫ｮ螟・A/B・峨・

邇ｯ蠅・蕗隶ｭ・夊ｿ吝床譛ｺ蝎ｨ逧・PowerShell 譏ｯ 5.1・形Set-Content -Encoding utf8` 莨壼・蜃ｺ BOM・桂avac 逶ｴ謗･謚･ `illegal character: '\ufeff'`・梧隼譁・ｻｶ隕∫畑 `[IO.File]::WriteAllText(..., UTF8Encoding($false))`縲ょ嘗螟匁ｮ狗蕗逧・java 霑帷ｨ倶ｼ壼頃菴・`rootfs\data\app\<pkg>\base.apk`・悟ｯｼ閾ｴ `install` 謚･ "being used by another process"・碁㍾陬・燕蜈・`Stop-Process` 謗画立霑帷ｨ九・

驕礼蕗・哂CRA 謚･蜻頑枚莉ｶ蜷榊性蜀貞捷霑呎擅蝨ｨ Windows 荳雁ｿ・┯螟ｱ雍･・郁ｦ∽ｸ崎ｦ∵滑 `:` 謾ｹ謌・`-` 謌門惠螳ｿ荳ｻ萓ｧ霓ｬ荵会ｼ悟ｰ壽悴蜀ｳ螳夲ｼ会ｼ帛ｺ皮畑隸ｦ諠・｡ｵ鬘ｶ驛ｨ譛・"No internet" 讓ｪ蟷・ｼ・obolectric 逧・ConnectivityManager 隶､荳ｺ譌鄂醍ｻ懶ｼ会ｼ帷悄螳・螳芽｣・APK"豬∫ｨ区悴鬪瑚ｯ・ｼ嫣no_backup/androidx.work.workdb` 莉崎誠蝨ｨ Robolectric 豈乗ｬ｡霑占｡梧眠蟒ｺ逧・ｸｴ譌ｶ逶ｮ蠖包ｼ御ｸ肴戟荵・・

M3.8 譁・ｻｶ蜷阪∫ｽ醍ｻ懊∝ｸｧ譌ｶ髓滉ｸ取恪蜉｡螳ｿ荳ｻ・・oubao-dsf4.1・会ｼ壼燕荳､鬘ｹ驕礼蕗・亥ｴｩ貅・冠蜻頑枚莉ｶ蜷阪¨o internet 讓ｪ蟷・ｼ牙ｷｲ菫ｮ螂ｽ蟷ｶ謠蝉ｺ､・帷ｬｬ荳蛾｡ｹ"逵溷ｮ槫ｮ芽｣・謗ｨ霑帛芦"閭ｽ荳玖ｽｽ縲∬｣・ｸ堺ｸ・縲・

1. Windows 髱樊ｳ墓枚莉ｶ蜷搾ｼ哂CRA 逕ｨ `yyyy-MM-dd'T'HH:mm:ss.SSS` + 譌ｶ蛹ｺ諡ｼ蟠ｩ貅・冠蜻雁錐・悟・蜿ｷ隶ｩ蜀咏尨蠢・┯螟ｱ雍･・悟､ｱ雍･蜷・`ProcessFinisher` 逶ｴ謗･譚霑帷ｨ具ｼ郁｡ｨ邇ｰ荳ｺ蜿ｪ謇・banner 蟆ｱ exit 10・峨よ眠蠅・`AndroidPaths.name(String)`・悟宵蟇ｹ**霍ｯ蠕・怙蜷惹ｸ谿ｵ**驥檎噪 Windows 髱樊ｳ募ｭ礼ｬｦ・・: * ? " < > |` 荳取而蛻ｶ蟄礼ｬｦ・画崛謐｢謌・`-`・御ｿ晉蕗逶倡ｬｦ・嫣PathCallRewriter` 蝨ｨ `File.<init>` 逧・ｸ我ｸｪ String 驥崎ｽｽ蜑肴薯蜈･ `INVOKESTATIC AndroidPaths.name`・域域譜譫應ｸ榊序・峨ら畑 `-Dapk2win.crashAfter=<ms>` 豕ｨ蜈･蜷主床蟠ｩ貅・ｮ樊ｵ句・蜃ｺ `...\app_ACRA-unapproved\2026-12-07T18-15-09.399+0900.stacktrace`・・152 B・繰SON 螳梧紛・峨ょ憶菴懃畑・啻path/native calls rewritten` 莉・1255 蜊・芦 1279 荳ｪ邀ｻ・妲-Droid 閾ｪ蟾ｱ逧・`CrashReportFileNameParser` 謖・`yyyy-MM-dd'T'HH:mm:ss.SSSZZZZZ` 隗｣譫先枚莉ｶ蜷搾ｼ悟〝蛹門錘隗｣譫蝉ｸ堺ｺ・ｼ亥ｽ灘燕霍ｯ蠕・悴隗ｦ蜿托ｼ峨・

2. 鄂醍ｻ懶ｼ啻ShadowNetworkInfo.newInstance(CONNECTED, TYPE_WIFI, 0, true, true)` + `setActiveNetworkInfo`/`setNetworkInfo`/`setDefaultNetworkActive(true)`・悟・逕ｨ `ShadowNetwork.newInstance(TYPE_WIFI)` 蟒ｺ network・・ShadowConnectivityManager.getActiveNetwork()` 譏ｯ諡ｿ active NetworkInfo 逧・type 蜴ｻ `netIdToNetwork` 譟･・景d 蠢・｡ｻ譏ｯ TYPE_WIFI・・ `ShadowNetworkCapabilities` 蜉 WIFI/INTERNET/NOT_RESTRICTED/TRUSTED/NOT_METERED縲らｻ捺棡・夊ｯｦ諠・｡ｵ"No internet"讓ｪ蟷・ｶ亥､ｱ・梧穐蝗ｾ閾ｪ蜉ｨ蜉霓ｽ縲・

3. 蟶ｧ譌ｶ髓滂ｼ夂せ Install 蜷惹ｸｻ郤ｿ遞句惠 `SnapshotKt.advanceGlobalSnapshot`/`ShadowDisplayEventReceiver.scheduleVsync` 驥・100% CPU 蜊｡豁ｻ窶披燃obolectric 鮟倩ｮ､ unpaused 譌ｶ vsync 蝗櫁ｰ・・閨疲鴬陦悟ｹｶ謗ｨ霑帶慮髓滂ｼ靴ompose 逧・ｸ咲｡ｮ螳夊ｿ帛ｺｦ譚｡蝨ｨ蜷御ｸ谺｡蝗櫁ｰ・㈹蜀崎ｦ∽ｸ倶ｸ蟶ｧ・畦ivelock縲ＡAppStorage.setUpFrameClock()` 隶ｾ `ShadowChoreographer.setFrameDelay(16ms)` + `setPaused(true)` 蜷取△螟搾ｼ・-Dapk2win.inlineVsync` 蜿ｯ蝗樊立陦御ｸｺ・峨・

4. 譛榊苅螳ｿ荳ｻ `AppServices`・啌obolectric 蜿ｪ隶ｰ蠖・`startService` 逧・intent・梧恪蜉｡豌ｸ荳榊ｮ樔ｾ句喧・梧園莉･ WorkManager 逧・燕蜿ｰ譛榊苅縲～AppInstallService` 驛ｽ荳榊ｭ伜惠縲よ潔 `resolveService` 隗｣譫千ｻ・ｻｶ・檎畑 `ServiceController.of(service, intent).create()` + `startCommand` 襍ｷ譛榊苅・形stopService` 蛻・`destroy()`縲よ恪蜉｡蠢・｡ｻ豢ｻ蝨ｨ荳ｻ郤ｿ遞具ｼ・ServiceController.create` 莨壽鴨 `IllegalStateException: Expecting to be on main thread`・会ｼ梧園莉･髱樔ｸｻ郤ｿ遞玖ｰ・畑譌ｶ post 蛻ｰ荳ｻ Looper縲・

5. 螳芽｣・升謇・`AppInstaller`・哥-Droid 2.0 逧・`SessionInstallManager.requestPreapproval` 莨壽ｳｨ蜀・`InstallBroadcastReceiver`・・ction `org.fdroid.install.SessionInstallManager.install`・峨～PendingIntent.send()` 扈咏ｳｻ扈溷ｮ芽｣・勣縲∫┯蜷取撃襍ｷ遲牙ｹｿ謦ｭ窶披泌ｮｿ荳ｻ豐｡譛臥ｳｻ扈溷ｮ芽｣・勣・御ｺ取弍豌ｸ荵・今蝨ｨ `Starting`縲ＡShadowAppContext` 隕・・ `ContextImpl.registerReceiver` 逧・屁荳ｪ驥崎ｽｽ・悟書邇ｰ隸･ action 蟆ｱ隸ｻ蜃ｺ receiver 逧・ｧ∵怏 `sessionId` 蟄玲ｮｵ縲・ s 蜷主屓荳譚｡ `STATUS_SUCCESS` 蟷ｿ謦ｭ・域ｯ丈ｸｪ session 蜿ｪ謇ｹ蜃・ｸ谺｡・慶ommit 驍｣谺｡逧・屓隹・蕗扈吝ｺ皮畑閾ｪ蟾ｱ螟・炊・峨・

鬪瑚ｯ・ｼ咼iscover竊担earch "mail"竊担low Mail竊棚nstall・檎憾諤∽ｾ晄ｬ｡ `Starting` 竊・`PreApproved` 竊・`Downloading` 竊・`Installing` 竊・`Error(msg=null)`・妁PK 逵滉ｸ玖ｽｽ蛻ｰ `rootfs\data\user\0\org.fdroid.fdroid\cache\c5d5d4...`・・6 105 476 B・訓K 螟ｴ・峨ＡShadowAppInstaller`・・PackageInstaller` 逧・shadow・芽ｷ溯ｸｪ蛻ｰ `createSession -> 1`/`openSession 1`縲ょ今轤ｹ・啻SessionInstallManager.install` 謚頑枚莉ｶ蜀呵ｿ・session 蜷・`commit(IntentSender)`・軍obolectric 逧・`ShadowSession.commit` 蝗樊擂逧・憾諤∬｢ｫ F-Droid 蛻､謌仙､ｱ雍･・・InstallStateCannot find path 'Env:CUA_PACK_DIR' because it does not exist.(msg=null)`・梧裏蠑ょｸｸ譬茨ｼ峨ゆｸ倶ｸ豁･蟆ｱ譏ｯ隶ｩ commit 逵滓ｭ｣關ｽ蛻ｰ螳ｿ荳ｻ・壽滑 session 驥悟・霑帛悉逧・APK 莠､扈呵ｽｬ謐｢蝎ｨ蜀呵ｿ・`rootfs\data\app\<pkg>`・・base.apk` + `oat\app.jar`・会ｼ悟・隶ｩ `PackageManager` 豎・冠蟾ｲ螳芽｣・ｹｶ蜿・`ACTION_PACKAGE_ADDED`縲・

隹・ｯ募ｼ蜈ｳ・域眠蠅橸ｼ会ｼ啻-Dapk2win.crashAfter=<ms>`・亥錘蜿ｰ郤ｿ遞区ｳｨ蜈･ RuntimeException・峨～-Dapk2win.inlineVsync`・亥・謗・paused 蟶ｧ譌ｶ髓滂ｼ峨Ａ-Dapk2win.hostJvmArgs=-Drobolectric.logging=stdout` 閭ｽ逵句芦蠎皮畑閾ｪ霄ｫ譌･蠢暦ｼ・D/DetailsPresenter` 逧・installState 蠎丞・蟆ｱ譏ｯ霑吩ｹ郁ｯｻ蜃ｺ譚･逧・ｼ峨・
## M3.9 逵溷ｮ・APK 逧・ｬｬ莠梧音菫ｮ郛ｮ・單8 蜷亥ｹｶ譫・蝎ｨ體ｾ + procfs

謠蝉ｺ､ `d0cbaf8`縲ら岼譬・弍莉・F-Droid 閭ｽ蜷ｯ蜉ｨ"謇ｩ蛻ｰ"蜿ｦ荳荳ｪ逵・App 閭ｽ蛻ｰ鬥門ｸｧ"・梧ｷ譛ｬ逕ｨ `example-apk/Breezy Weather - v6.1.1.apk`・育ｺｯ Kotlin + Compose + WorkManager + SQLite・・.1 MB so・峨・

### 1. 蝗帑ｸｪ霑樒ｻｭ逧・VerifyError・悟・譏ｯ d8 蜷亥ｹｶ譫・蝎ｨ體ｾ
d8/R8 莨壽滑"荳ｭ髣ｴ譫・蝎ｨ菴謎ｸｺ遨ｺ"逧・ｻｧ謇ｿ體ｾ蜷亥ｹｶ・檎峩謗･隹・畑譟蝉ｸｪ逾門・逧・`<init>`縲・EX 蜈∬ｮｸ・域｡鬪悟勣蜿ｪ隕∵ｱよ磁謾ｶ閠・庄襍句ｼ扈吝｣ｰ譏守ｱｻ・会ｼ繰VM 荳榊・隶ｸ・郁ｦ∵ｱ・`<init>` 螢ｰ譏主惠陲ｫ螳樔ｾ句喧逧・ｱｻ驥後∝・蟋句喧譁ｹ豕慕噪隨ｬ荳荳ｪ隹・畑謖・髄逶ｴ謗･辷ｶ邀ｻ・峨ょ屁遘崎｡ｨ邇ｰ・・

| 邇ｰ雎｡ | 譬ｷ譛ｬ | 蜴溷ｧ・DEX |
|---|---|---|
| `Call to wrong <init> method` | `androidx.work.d0.a()` | `new-instance Ld0;` + `invoke-direct Ljava/lang/Object;-><init>` |
| `Bad <init> method call` | `androidx.work.i0.<init>(I)`・・xtends `a.a`・・| 譫・蝎ｨ驥檎峩謗･ `invoke-direct Ljava/lang/Object;-><init>` |
| `NoSuchMethodError a.a.<init>` | 蜷御ｸ・| `a.a` 譏ｯ謚ｽ雎｡邀ｻ縲．EX 驥・*譬ｹ譛ｬ豐｡譛・* `<init>` |
| `Bad type on operand stack in putfield` | `ca.f.<clinit>` | `new-instance Lca/f;` + `invoke-direct Lkotlinx/coroutines/x;-><init>`・郁ｷｨ螟夂ｺｧ逾門・・・|

菫ｮ豕暮寔荳ｭ蝨ｨ `DexConverter`・・
- `retargetSuperclassInits`・壽滑蠕・・蟋句喧逧・`new` 蜥悟ｮ・噪 `<init>` 驟榊ｯｹ・瑚ｰ・畑謾ｹ蝗櫁｢ｫ蛻・・逧・ｱｻ・帛・蟋句喧譁ｹ豕暮㈹蟇ｹ `this` 逧・ｬｬ荳谺｡隹・畑謾ｹ蝗樒峩謗･辷ｶ邀ｻ縲ゆｸ､螟・・蜿ｯ閭ｽ謖・髄**螟夂ｺｧ逾門・**・梧園莉･逕ｨ `isAncestor` 豐ｿ `superClasses` 襍ｰ體ｾ・瑚御ｸ肴弍蜿ｪ豈皮峩謗･辷ｶ邀ｻ縲・
- 蠕・ｮ・`new` 蝨ｨ謗ｧ蛻ｶ豬∬ｾｹ逡鯉ｼ・abel/jump/switch/return/athrow・画ｸ・ｩｺ窶披覗nc.b` 逧・switch 隨ｬ莠御ｸｪ蛻・髪扈ｧ謇ｿ莠・ｬｬ荳荳ｪ蛻・髪逧・`new`・梧滑 `super()` 謾ｹ髞吩ｺ・ｼ帛酔譌ｶ荵溯｢ｫ"隨ｬ荳荳ｪ蛹ｹ驟咲噪譫・蝎ｨ隹・畑"豸郁ｴｹ謗会ｼ・yh.b` 蜈亥ｻｺ `ja.i` 蜀崎ｰ・・蟾ｱ逧・`super()`・峨・
- 蜷域・譫・蝎ｨ謾ｹ荳ｺ**莨騾貞ｼ剰｡･鮨・*・・Deque` 蟾･菴憺弌蛻暦ｼ会ｼ悟屏荳ｺ霓ｬ蜿台ｽ楢・霄ｫ荵溷庄閭ｽ髴隕∫宛邀ｻ荳顔噪蜷悟錐譫・蝎ｨ・啻i0 -> a.a -> Object`縲～ca.f -> ca.i -> kotlinx.coroutines.x`縲よ歓雎｡邀ｻ蜈∬ｮｸ蟶ｦ譫・蝎ｨ・亥宵譛画磁蜿｣霍ｳ霑・ｼ会ｼ嫻ramework 辷ｶ邀ｻ菫｡莉ｻ・嫣java/` 辷ｶ邀ｻ逕ｨ螳ｿ荳ｻ JVM 蜿榊ｰ・｡鬪鯉ｼ・java/lang/Enum.<init>(String,I)V` 譏ｯ豈丈ｸｪ Kotlin enum 驛ｽ隕∫噪・峨・
- 蜷域・謨ｰ莉・879・井ｿｮ螟榊燕・俄・ 1038 竊・1082 竊・1191 竊・1298縲・

### 2. procfs 蝙ｫ迚・
`BreezyWeather.onCreate` 隸ｻ `/proc/<pid>/cmdline` 蛻､譁ｭ"譏ｯ荳肴弍荳ｻ霑帷ｨ・・係indows 荳頑鴨 `FileNotFoundException`縲ＡAndroidPaths.virtual` 謚・`/proc/*/cmdline` 譏蟆・芦 rootfs 荳顔噪 `proc` 逶ｮ蠖募ｹｶ蝨ｨ鬥匁ｬ｡隶ｿ髣ｮ譌ｶ蜀吝・蛹・錐・嫣PathCallRewriter` 蝨ｨ `File.<init>(String)` 蜑堺ｸｲ荳願ｿ吩ｸ豁･縲よｳｨ諢・`apk2win.rootDrive` 蟾ｲ扈乗弍蟶ｦ蜀貞捷逧・`Y:`・梧蕎霍ｯ蠕・ｦ∝・蜴ｻ謗峨・

### 3. 蠖灘燕蜊｡轤ｹ・啌obolectric 逧・曙邀ｻ蜉霓ｽ蝎ｨ
鬥・譫・蝎ｨ邀ｻ髞呵ｯｯ貂・峺蜷趣ｼ形BreezyWeather.onCreate` 豺ｱ螟・鴨
`ClassCastException: kotlin.jvm.internal.e cannot be cast to p9.c`・・
荳､閠・・譏ｯ app.jar 驥檎噪邀ｻ・・kotlin.jvm.internal.e` 螳樒鴫 `p9.c`・悟叉 Kotlin 逧・`ClassReference` / `KClass`・峨Ａ-Xlog:class+load=info` 譏ｾ遉ｺ蜷御ｸ荳ｪ `p9.c` 陲ｫ蜉霓ｽ莠・ｸ､谺｡・・
- `3.521s __JVM_DefineClass__`・・obolectric 豐咏ｮｱ・形SandboxClassLoader`/instrumented・・
- `3.769s file:.../app.jar`・亥ｮｿ荳ｻ system loader・・

`InstrumentationConfiguration.shouldAcquire` 蜿ｪ蟇ｹ `android.*`縲～R$` 遲牙ｰ第焚蛹・ｿ泌屓 true・悟・菴吝ｧ疲汚辷ｶ蜉霓ｽ蝎ｨ・梧園莉･ app 邀ｻ螟ｧ螟夊ｵｰ螳ｿ荳ｻ・帛ｰ第焚陲ｫ豐咏ｮｱ"acquire"逧・ｮ壻ｹ牙・隨ｬ莠御ｻｽ・瑚ｷｨ蜑ｯ譛ｬ逧・`KClass` 蠑ｺ霓ｬ蟆ｱ轤ｸ縲ゆｸ倶ｸ豁･荳､荳ｪ譁ｹ蜷托ｼ・a) 謚・app 逧・桁蜈ｨ驛ｨ蝪櫁ｿ・`@Config(instrumentedPackages=...)`・瑚ｮｩ謇譛・app 邀ｻ蜿ｪ莉取ｲ咏ｮｱ譚･・・b) 隶ｩ app.jar 蜿ｪ蜃ｺ邇ｰ蝨ｨ豐咏ｮｱ逧・URL 蛻苓｡ｨ縲∽ｸ崎ｿ帛ｮｿ荳ｻ `-cp`縲・

### 4. 蟾･蜈ｷ
`tools/DexCode.java`・夂峩謗･莉・APK 逧・`classes*.dex` 謇灘魂譟蝉ｸｪ譁ｹ豕慕噪 dalvik 謖・ｻ､・・DexCodeVisitor` 蜈ｨ螂・stmt 驥榊・・峨よｭ｣譏ｯ髱螳・滑荳企擇蝗帷ｧ榊ｽ｢諤∝柱 dex2jar 逧・ｾ灘・蟇ｹ荳顔噪縲・
`javac -encoding UTF-8 -cp <dex-*.jar 諡ｼ謗･> -d .cache\tools tools\DexCode.java`・・
`java -cp ".cache\tools;<蜷御ｸ・" DexCode <apk> 'Lca/f;' '<clinit>'`縲・

### 5. 蝗槫ｽ・
InstallerX 1.7 莉肴弍鬥門ｸｧ 5.8 s・・startup: ... first frame 5.8s`・会ｼ瑚ｽｬ謐｢蝎ｨ謾ｹ蜉ｨ豐｡譛画許邏ｯ蟾ｲ譛画ｷ譛ｬ縲・
### 6. 蜿悟刈霓ｽ蝎ｨ逧・ｬｬ荳谺｡蟆晁ｯ包ｼ域署莠､ `99ee4e0`・・
諤晁ｷｯ・壽滑 app.jar 驥檎噪**豈丈ｸｪ蛹・*驛ｽ蜉霑・Robolectric 逧・`instrumentedPackages`・碁ｼ豐咏ｮｱ謌蝉ｸｺ app 邀ｻ逧・髪荳譚･貅撰ｼ・Apk2winRunner` 隸ｻ `-Dapk2win.appJar` 譫壻ｸｾ蛹・錐・形HostLauncher` 莨隸･螻樊ｧ・峨・

扈楢ｮｺ・壽晁ｷｯ謌千ｫ具ｼ・instrumenting 602/803 app package(s)`・会ｼ御ｽ・ｻ｣莉ｷ譏ｯ Robolectric 逧・`ClassInstrumentor` 莨壽滑霓ｬ謐｢蜷守噪邀ｻ蜀肴隼蜀吩ｸ驕搾ｼ形k2.a.<init>(I)V`・域桷騾蝎ｨ蠑螟ｴ蟆ｱ譏ｯ `tableswitch`・形switch(i)` 蜷手ｰ・`Object.<init>`・芽｢ｫ謾ｹ蜀呎・髱樊ｳ募ｭ苓鰍遐・ｼ啻VerifyError: Expecting a stackmap frame at branch target 6`・悟ｭ苓鰍遐・㈹ tableswitch 逧・default/low/high 荵溯｢ｫ謇謎ｹｱ・・18 / 21 / 0`・峨りｿ吩ｸ肴弍霓ｬ謐｢蝎ｨ逧・琉鬚假ｼ梧弍謾ｹ蜀吝勣蝨ｨ霑吩ｸｪ蠖｢諤∽ｸ雁・髞吶・

謇莉･蠑蜈ｳ鮟倩ｮ､蜈ｳ髣ｭ・・-Dapk2win.instrumentAll`・会ｼ碁ｻ倩ｮ､陦御ｸｺ荳惹ｹ句燕螳悟・荳閾ｴ縲ゆｸ倶ｸ豁･隕∽ｹ育ｻ呎隼蜀吝勣隶ｩ霍ｯ・育ｱｻ扈滉ｸ謠仙合蛻ｰ v52 荳比ｿ晁ｯ∵ｯ丈ｸｪ譁ｹ豕暮・譛牙ｮ梧紛 StackMapTable・会ｼ瑚ｦ∽ｹ亥宵蟇ｹ"霍ｨ loader 譁ｭ陬・逧・ぅ蜃荳ｪ蛹・薯譯ｩ・瑚御ｸ肴弍蜈ｨ驥上・# M3.10 蝗槫ｽ帝ｪ梧噺郤ｿ・御ｻ･蜿雁ｮ・ｽ灘惻謚灘芦逧・ｸ､荳ｪ騾蛹・

譁ｹ蜷醍｡ｮ隶､・哽VM 菫晉蕗菴懷淘謇ｧ陦悟ｼ墓梼・檎肴脂逧・弍 Robolectric 逧・*豬玖ｯ募､門｣ｳ**・域ｲ咏ｮｱ ClassLoader + 霑占｡梧悄謠呈｡ｩ・会ｼ軍ust 萓ｧ扈ｧ扈ｭ蠕 bionic/binder 豺ｱ謖悶ょ勘蟾･荵句燕蜈域滑"蟾ｲ扈剰ｷ鷹夂噪譬ｷ譛ｬ"蝗ｺ蛹匁・荳髞ｮ蝗槫ｽ停披比ｺｧ蜃ｺ騾溷ｺｦ荳肴弍逑ｶ鬚茨ｼ碁ｪ瑚ｯ∵燕譏ｯ縲・

### 1. 蝗槫ｽ堤ｺｿ

`tools\regress.ps1` + `tools\regress\apps.csv` + `tools\regress\baseline\`縲・

```
.\tools\regress.ps1                  # 蜈ｨ驥擾ｼ喨nstall -> run -> 謌ｪ蝗ｾ -> 荳主渕郤ｿ豈泌ｯｹ
.\tools\regress.ps1 -Only breezy     # 蜊墓ｷ譛ｬ
.\tools\regress.ps1 -NoInstall       # 螟咲畑蟾ｲ霓ｬ謐｢莠ｧ迚ｩ・域隼霑占｡梧慮謇咲畑・・
.\tools\regress.ps1 -UpdateBaseline  # 謗･蜿怜ｽ灘燕謌ｪ蝗ｾ荳ｺ譁ｰ蝓ｺ郤ｿ
```

`apps.csv` 豈剰｡・`Name,Pkg,Source,Expect,WaitMs,Blocker`・・

- `Expect=ok`・壼ｿ・｡ｻ蛻ｰ鬥門ｸｧ・御ｸ疲穐蝗ｾ荳主渕郤ｿ蟾ｮ蠑・竕､2%・磯仙ワ邏蜿紋ｸ蛾夐％譛螟ｧ蟾ｮ・・24 隶ｰ荳ｺ蟾ｮ蠑ゑｼ帶慮髓・蜈画・蜉ｨ逕ｻ逧・・蜒冗ｴ荳咲ｮ暦ｼ峨・
- `Expect=xfail`・壼ｿ・｡ｻ**莉咲┯螟ｱ雍･**・御ｸ疲律蠢鈴㈹莉榊性 `Blocker`縲ょ､ｱ雍･蠖｢諤∝序莠・ｮｰ `DRIFT`・悟渚閠瑚ｷ鷹壻ｺ・ｮｰ `FIXED`縲・
- `Expect=probe`・壼宵隶ｰ蠖包ｼ梧尊貂・錘蜀肴署蜊・・

`Source=installed` 陦ｨ遉ｺ逕ｨ `rootfs\data\app\<pkg>\base.apk` 蠖灘次蟋・APK・・2 荳ｪ蟾ｲ陬・桁驛ｽ譛会ｼ会ｼ悟・螟榊宛蛻ｰ `.cache\regress\<stamp>\src\` 蜀・install・碁∩蜈崎ｯｻ蜀吝酔荳霍ｯ蠕・ゆｺｧ迚ｩ關ｽ蝨ｨ `.cache\regress\<stamp>\{logs,shots,src,summary.csv}`縲よ怏 `FAIL/DRIFT/SKIP` 蛻・exit 1縲・

閼壽悽郤ｯ ASCII縲￣S 5.1 蜈ｼ螳ｹ・・Parser::ParseFile` 譬｡鬪瑚ｿ・ｼ峨・

### 2. 鬥冶ｷ大ｰｱ謚灘芦荳我ｸｪ髣ｮ鬚・

謇句ｷ･謚ｽ譟･蜿ｪ逶ｯ逹蠖灘燕蝨ｨ謾ｹ逧・ｷ譛ｬ・形activitymanager` 蜥・`fdroid` 譌ｩ蟆ｱ蝮丈ｺ・唆豐｡莠ｺ蜿醍鴫・・

| 譬ｷ譛ｬ | 邇ｰ雎｡ | 諤ｧ雍ｨ |
|---|---|---|
| activitymanager | `VerifyError: Bad type on operand stack` @ `androidx/appcompat/widget/g1.n` | 逵滄蛹・|
| fdroid | 譌鬥門ｸｧ縲∵裏蠑ょｸｸ縲‘xit 10 | 逵滄蛹厄ｼ亥ｼょｸｸ陲ｫ ACRA 蜷樔ｺ・ｼ・|
| hellojni | `UnsatisfiedLinkError: a2w_native.dll: %1 is not a valid Win32 application` | 邇ｯ蠅・ｼ瑚ｧ∫ｬｬ 5 闃・|

### 3. 荳､荳ｪ騾蛹門酔荳荳ｪ譬ｹ蝗・咾HECKCAST 謠帝漠莠・ｽ咲ｽｮ

`guardInvokespecial`・・d2ba743` 蠑募・・御ｸｺ DevCheck 逧・R8 staticize 蜈懷ｺ包ｼ画滑 `CHECKCAST` 謠貞惠 `INVOKESPECIAL` **豁｣蜑肴婿**縲ゆｽ・receiver 蝨ｨ譬井ｸ贋ｽ堺ｺ・*螳槫盾荳矩擇**・梧磯｡ｶ譏ｯ譛蜷惹ｸ荳ｪ螳槫盾・・

```
static void n(g1, int[], int):        // appcompat
  0: aload_0   1: aload_1   2: iload_2
  3: checkcast g1                     // <- 菴懃畑蝨ｨ int 荳・
  6: invokespecial TextView.setAutoSizeTextTypeUniformWithPresetSizes([II)V
```

DevCheck 蠖捺慮閭ｽ霑・ｼ梧弍蝗荳ｺ螳・ぅ譚｡ staticize 隹・畑**諱ｰ螂ｽ豐｡譛蛾｢晏､門ｮ槫盾**・・onCreate()V`・会ｼ梧磯｡ｶ蟆ｱ譏ｯ receiver縲ょｸｦ蜿よ焚逧・ｰ・畑荳蠕狗ず縲・

菫ｮ豕包ｼ・DexConverter`・会ｼ・

- `receiverPush(call)`・壻ｻ・call 蠕蜑榊屓襍ｰ・梧潔 `Type.getArgumentsAndReturnSizes` 邂怜・螳槫盾蜊蜃荳ｪ讒ｽ・碁蝉ｸｪ蜃乗脂謖・ｻ､逧・亥｢樣㍼・悟㍼蛻ｰ 0 荵句錘逧・*荳倶ｸ譚｡**蜴区域欠莉､謇肴弍 receiver・形CHECKCAST` 謠貞惠螳・錘髱｢縲る∞蛻ｰ label/jump/switch 謌也ｮ嶺ｸ榊・譬域譜譫懃噪謖・ｻ､蟆ｱ謾ｾ蠑・ｿ呎擅隹・畑・御ｸ咲懸縲・
- `stackDelta` / `primitiveDelta`・夊ｦ・尠 load/store・亥性螳ｽ蛟ｼ・峨∵焚扈・‥up/pop縲∫ｮ玲惘縲∬ｽｬ謐｢縲∵ｯ碑ｾ・∝ｭ玲ｮｵ荳手ｰ・畑逧・域譜譫懶ｼ帶悴遏･荳蠕玖ｿ泌屓 null縲・
- `alreadyAssignable`・嗷eceiver 譏ｯ `ALOAD 0` 荳疲婿豕墓緒霑ｰ隨ｦ驥・param0 逧・｣ｰ譏守ｱｻ蝙区悽譚･蟆ｱ貊｡雜ｳ譬｡鬪悟勣譌ｶ・・*荳肴薯** cast縲Ｄoroutines 驥檎ｻ晏､ｧ螟壽焚 staticize super 隹・畑螻樔ｺ手ｿ咏ｧ搾ｼ・ChannelFlowOperator` 隹・`ChannelFlow.collect`・会ｼ御ｻ･蜑榊・譏ｯ逋ｽ謠堤噪蝎ｪ螢ｰ縲・

**cast 逶ｮ譬・弍"蠖灘燕邀ｻ"・御ｸ肴弍 call owner縲・* 霑咏せ扈穂ｺ・ｸ､谺｡謇榊屓蛻ｰ蜴滉ｽ搾ｼ御ｸ､谺｡驛ｽ譏ｯ蝗槫ｽ堤ｺｿ蠖灘惻諡ｦ荳狗噪・・

1. 隨ｬ荳迚域潔 call owner 蛻､螳・譛ｬ譚･蟆ｱ蜈ｼ螳ｹ"・形devcheck` 遶句綾 `DRIFT`・啻MainApp.onCreate$001(Application)` 驥・`invokespecial Application.onCreate()V`・梧｡鬪悟勣隕∵ｱ・receiver 蜿ｯ襍句ｼ扈・**MainApp**・・VMS 蟇ｹ ACC_SUPER 逧・invokespecial 隗・・・会ｼ御ｸ肴弍 Application縲よ潔 call owner 蛻､蟆ｱ莨夊ｷｳ霑・cast・轡evCheck 莉・`libpairipcore.so` 騾蛹匁・ `VerifyError`縲・
2. 隨ｬ莠檎沿謾ｹ謌・call owner 譏ｯ蠖灘燕邀ｻ逧・･門・謇榊叙蠖灘燕邀ｻ"・形fdroid` 蜿育ず荳､螟・ｼ咾ompose 逧・`AndroidComposeView -> android/view/View`・・superClasses` 蜿ｪ譛・app 邀ｻ・瑚ｵｰ蛻ｰ framework 蟆ｱ譁ｭ・悟愛荳榊・逾門・蜈ｳ邉ｻ・峨ヽoom 逧・`RepositoryDaoInt_Impl -> RepositoryDaoInt`・域磁蜿｣譏ｯ supertype 菴・ｸ榊惠**辷ｶ邀ｻ**體ｾ荳奇ｼ峨・

譛扈郁ｧ・・蝗槫芦蜴滓擂逧・ぅ譚｡・・*荳蠕・cast 蛻ｰ蠖灘燕邀ｻ**・・owner.name`・会ｼ悟宵譏ｯ菴咲ｽｮ謾ｹ蟇ｹ莠・ｼ悟､門刈"param0 螢ｰ譏守ｱｻ蝙句ｷｲ遲我ｺ主ｽ灘燕邀ｻ謌門・蟄千ｱｻ蟆ｱ荳肴薯"縲ゆｸ企擇蝗帑ｸｪ譬ｷ譛ｬ謖芽ｿ呎擅蜈ｨ驛ｨ謌千ｫ具ｼ咼evCheck 謠・cast・靴ompose / appcompat / coroutines / Room 逶ｴ謗･霍ｳ霑・・

謨呵ｮｭ・啻superClasses` 蜿ｪ譏ｯ app 蜀・Κ逧・宛邀ｻ陦ｨ・梧里荳榊性 framework 荵滉ｸ榊性謗･蜿｣・梧響螳・★"譏ｯ蜷ｦ逶ｸ蜈ｳ"逧・凄螳壼愛譁ｭ荳螳壼・髞吶Ｙfail 譬ｷ譛ｬ逧・ｻｷ蛟ｼ荵溷惠霑咎㈹窶披泌ｮ・ｸ榊宵隕∵ｱ・莉咲┯螟ｱ雍･"・瑚ｿ倩ｦ∵ｱ・螟ｱ雍･蠖｢諤∵ｲ｡蜿・・梧・閾ｪ蟾ｱ霑吩ｸ､谺｡謾ｹ蝮城・譏ｯ螳・冠蜃ｺ譚･逧・・

鬪瑚ｯ・ｼ啾ctivitymanager 諱｢螟埼ｦ門ｸｧ・亥・陦ｨ豁｣蟶ｸ・会ｼ掲droid 諱｢螟埼ｦ門ｸｧ・・earch 鬘ｵ縲ヽecent searches縲，ategories 蜈ｨ蝨ｨ・峨・

### 4. 諤惹ｹ域滑陲ｫ蜷樊脂逧・ｼょｸｸ謖門・譚･

fdroid 逧・律蠢怜宵蛻ｰ `start ...` 蟆ｱ豐｡莠・ｼ憩xit 10縲Ａ-Dapk2win.traceExit` 蝨ｨ JDK 21 荳願｣・ｸ堺ｸ奇ｼ・UnsupportedOperationException: The Security Manager is deprecated`・悟刈 `-Djava.security.manager=allow` 荵滓ｲ｡謨大屓譚･・峨よ隼逕ｨ `-Dapk2win.hostJvmArgs=-Drobolectric.logging=stdout`・窟CRA 閾ｪ蟾ｱ逧・`E/ACRA` 譌･蠢怜ｰｱ謚顔悄蜃ｶ謇灘・譚･莠・ｼ・

```
ClassCastException: FlowKt__CollectKt$launchIn$1 cannot be cast to ChannelFlowOperator
  at ChannelFlowOperator.collect$suspendImpl
```

蜷御ｸ荳ｪ loader・梧園莉･**荳肴弍**蜿悟刈霓ｽ蝎ｨ髣ｮ鬚假ｼ悟ｰｱ譏ｯ荳企擇驍｣荳ｪ cast縲よ蕗隶ｭ・啼xit 10 = ACRA 謾ｶ蟆ｾ・悟・蠑 logcat 蜀咲懸縲・

### 5. 邇ｯ蠅・ｼ嗜ative 莠ｧ迚ｩ陲ｫ貂・峺・檎｣∫尨隗∝ｺ・

`native\target\release\a2w_native.dll` 譏ｯ **0 蟄苓鰍**・・2/7 14:31:43・会ｼ荊arget 荳区園譛・dll 蜑ｯ譛ｬ蜷御ｸ譌ｶ蛻ｻ蜈ｨ陲ｫ貂・峺・慶argo registry 郛灘ｭ倅ｹ溷宵蜑ｩ 61 MB縲Ａapk2win.ps1` 蜿ｪ蝨ｨ dll **荳榊ｭ伜惠**譌ｶ謇埼㍾蟒ｺ・・ 蟄苓鰍譁・ｻｶ蟄伜惠・梧園莉･荳堺ｼ夊・蜉ｨ菫ｮ縲・

驥咲ｼ門､ｱ雍･莠・`LNK1201: error writing to program database`窶披比ｸ肴弍莉｣遐・琉鬚假ｼ梧弍 **G: 逶伜宵蜑ｩ 0.96 GB**縲ゆｾ晁ｵ匁ｺ先悽霄ｫ螳悟･ｽ・・ynarmic 24 MB / boost 139 MB / rustup 597 MB / cmake 143 MB・峨・

`G:\$RECYCLE.BIN` 蜊 **9.19 GB**縲よｸ・ｩｺ蝗樊噺遶吝叉蜿ｯ閻ｾ蜃ｺ遨ｺ髣ｴ驥咲ｼ・native・御ｽ・ぅ譏ｯ逕ｨ謌ｷ謨ｰ謐ｮ・梧悴蜉ｨ縲よｸ・脂逧・宵譛・Robolectric 豈乗ｬ｡霑占｡檎蕗荳狗噪荳ｴ譌ｶ逶ｮ蠖包ｼ・robolectric-AppHost_run*`縲～robolectric-nativeruntime-assets`・悟庄蜀咲函・峨・

謇莉･蠖灘燕 hellojni 逧・FAIL 譏ｯ邇ｯ蠅・ｧ逧・ｼ形Expect` 莉堺ｿ晉蕗 `ok`・御ｸ埼剄郤ｧ謌・xfail 謗ｩ逶門ｮ・・

### 6. 譬ｷ譛ｬ迥ｶ諤・

`editor`・・rg.billthefarmer.editor・蛾ｦ門ｸｧ 9.5 s縲～apotris` 鬥門ｸｧ 5.3 s・碁・譏ｯ霑呵ｽｮ謇咲｡ｮ隶､逧・ｼ憩ditor 蟾ｲ謠仙合荳ｺ `ok`縲Ｂpotris 證ら蕗 probe・壼ｮ・弍 native 蠎皮畑・轡LL 菫ｮ螂ｽ蜷守判髱｢莨壼序・檎鴫蝨ｨ關ｽ蝓ｺ郤ｿ豐｡諢丈ｹ峨Ｕermux 莉榊今 credential-encrypted SharedPreferences・稽esh 譌蟶ｧ譌蠑ょｸｸ縲・# M3.11 逎∫尨菫ｮ螂ｽ縲］ative 螟肴ｴｻ・御ｻ･蜿雁曙蜉霓ｽ蝎ｨ逧・悄豁｣蠖｢迥ｶ

### 1. 邇ｯ蠅・△螟・
逕ｨ謌ｷ貂・・遨ｺ髣ｴ蜷趣ｼ・: 莉・0.96 GB 蛻ｰ 7.45 GB・会ｼ系ative 郛冶ｯ台ｻ咲┯ `LNK1201`縲よ賜譟･鬘ｺ蠎擾ｼ・

- 譛蟆丞､咲鴫・壼惠 `native\target\linkprobe` 驥檎畑 cl.exe + link.exe /DEBUG 郛冶ｯ台ｸ荳ｪ `int main`・・*謌仙粥蜀吝・ 6.8 MB 逧・pdb**縲りｯｴ譏朱得謗･蝎ｨ蜥梧枚莉ｶ邉ｻ扈滄・豐｡髣ｮ鬚倥・
- 逵滓ｭ｣逧・羅譬ｹ譏ｯ驍｣谺｡"蜈ｨ驛ｨ莠ｧ迚ｩ蜷御ｸ譌ｶ蛻ｻ蜿俶・ 0 蟄苓鰍"逡吩ｸ狗噪辜ょ惻・喞argo 隶､荳ｺ蜷・crate 蟾ｲ扈乗桷蟒ｺ螂ｽ・畦inker 蜊ｴ譌豕戊ｦ・尠驍｣莠・0 蟄苓鰍逧・.pdb縲・
- `Remove-Item native\target -Recurse -Force` 荵句錘驥榊ｻｺ・形LNK1201` 豸亥､ｱ縲・

譁ｰ蜃ｺ邇ｰ逧・､ｱ雍･譏ｯ蜿ｦ荳蝗樔ｺ具ｼ啻unicorn-engine-sys` 逧・bindgen 謇謎ｸ榊ｼ NDK 逧・`libclang.dll`・・LoadLibraryExW failed`・峨よ枚莉ｶ譛ｬ霄ｫ螳悟･ｽ・・5 MB・会ｼ梧園莉･蜈育ｻ募ｼ螳・ｼ・*蜿ｪ郛・dynarmic 蜷守ｫｯ**縲・

```
.\native\build.ps1 --no-default-features --features dynarmic     # 3 蛻・10 遘・
```

莠ｧ蜃ｺ `a2w_native.dll` = 4 411 392 蟄苓鰍縲Ｉellojni 遶句綾諱｢螟搾ｼ啻Hello from arm64 native code! (aarch64, 64-bit)`縲～add(40,2)=42`縲～reverse("apk2win")=niw2kpa`縲・

豕ｨ諢擾ｼ啻build.ps1` 驥檎噪 `$ErrorActionPreference='Continue'` 謖｡荳堺ｽ・PowerShell 謚・cargo 逧・stderr 蛹・・ `NativeCommandError`・梧律蠢怜ｰｾ驛ｨ莨壽怏荳谿ｵ蜷謎ｺｺ逧・ｺ｢蟄暦ｼ御ｽ・`Finished \`release\` profile` 謇肴弍扈楢ｮｺ縲りｦ∝ｹｲ蜃逧・漠隸ｯ霎灘・蠕礼畑 `Start-Process -RedirectStandardError`縲・

### 2. 蜿悟刈霓ｽ蝎ｨ逧・悄豁｣蠖｢迥ｶ・域ｭ､蜑榊愛譁ｭ髞吩ｺ・ｸ､螟・ｼ・

蜈育畑 `-Xlog:class+load=info:file=...` 蜈ｨ驥剰ｮｰ蠖穂ｸ谺｡ Breezy 蜷ｯ蜉ｨ・・.cache\logs\breezy-cls.txt`・・0 551 譚｡・会ｼ悟・扈溯ｮ｡・・

| | 謨ｰ驥・|
|---|---|
| 逕ｱ豐咏ｮｱ螳壻ｹ会ｼ・__JVM_DefineClass__`・・| 3 450 |
| 逕ｱ螳ｿ荳ｻ莉・app.jar 蜉霓ｽ | 163 |
| **荳､霎ｹ驛ｽ譛会ｼ磯㍾螟榊ｮ壻ｹ会ｼ・* | **119** |

蜈ｳ髞ｮ蝨ｨ莠・android 譯・楔邀ｻ荵滓弍荳､莉ｽ・・

```
[0.251s] android.app.Application source: file:/G:/apk2win/.deps/android-35-stubs.jar   竊・螳ｿ荳ｻ
[1.001s] android.app.Application source: __JVM_DefineClass__                          竊・豐咏ｮｱ
[3.537s] android.view.View       source: __JVM_DefineClass__                          竊・豐咏ｮｱ
[5.409s] android.view.View       source: file:/.../android-35-stubs.jar                竊・螳ｿ荳ｻ
```

蜊ｳ・・*螳ｿ荳ｻ蜉霓ｽ蝎ｨ謇矩㈹譏ｯ SDK 逧・stub jar・域婿豕穂ｽ謎ｸｺ遨ｺ・会ｼ梧ｲ咏ｮｱ謇矩㈹譏ｯ逵滓ｭ｣逧・android-all**縲ゆｸ､莉ｽ驛ｽ閭ｽ"蜉霓ｽ謌仙粥"・御ｺ取弍蜃ｺ邇ｰ莠・ｸ荳ｪ螳梧紛菴・ｸ榊ｹｲ豢ｻ逧・ｬｬ莠御ｸ也阜縲・

隨ｬ莠悟､・ｯｯ蛻､・啻InstrumentationConfiguration.shouldAcquire` 逧・ｻ倩ｮ､霑泌屓蛟ｼ譏ｯ **true**・亥宵譛・`java.*`縲～org.junit.*` 遲芽｢ｫ `PACKAGES_TO_NEVER_ACQUIRE` 謗帝勁・会ｼ悟ｹｶ荳肴弍"蜿ｪ acquire 蟆第焚蛹・縲よ園莉･"謚・app 逧・園譛牙桁蜉霑・instrumentedPackages 謇崎・豸磯勁蜿悟憶譛ｬ"霑吩ｸｪ扈楢ｮｺ譏ｯ髞咏噪窶披覗shouldAcquire` 譬ｹ譛ｬ荳咲恚 `instrumentedPackages`・悟ｮ・宵逵区賜髯､陦ｨ縲ゆｹ句燕 `-Dapk2win.instrumentAll` 逵玖ｵｷ譚･譛画譜・檎ｺｯ螻槫ｮ・｡ｺ蟶ｦ謾ｹ蜿倅ｺ・悪逧・｡御ｸｺ縲・

隨ｬ荳牙､・ｼ啻org.robolectric.shadows.ClassNameResolver` 譛ｬ霄ｫ譏ｯ**豐咏ｮｱ蜉霓ｽ**逧・ｼ・.653s・会ｼ悟ｮ・ｸｺ `getApplicationClass` 隗｣譫・`org.breezyweather.BreezyWeather` 譌ｶ荵溽｡ｮ螳櫁ｵｰ豐咏ｮｱ・・.655s 螳壻ｹ画・蜉滂ｼ峨らｬｬ莠御ｻｽ・・.411s・梧擂閾ｪ app.jar・画弍**荵句錘**謇榊・邇ｰ逧・披皮罰 `AppComponentFactory.instantiateApplication(LoadedApk.getClassLoader(), className)` 霑咏ｱｻ蜈･蜿｣蟶ｦ蜃ｺ譚･逧・ｼ碁ぅ譚｡霍ｯ荳顔噪 classloader 譏ｯ螳ｿ荳ｻ縲・

`Reflector` 驥檎｡ｮ螳樊怏 `ShadowContextImpl$ContextImplReflector.setClassLoader(ClassLoader)`・御ｽ・ｮ・宵閭ｽ謾ｹ ContextImpl 逧・ｭ玲ｮｵ・梧隼荳堺ｺ・LoadedApk・瑚御ｸ披披・

### 3. 謌第婿莉｣遐∵ｹ譛ｬ譚･荳榊所莉句・

蝨ｨ `AppHost` 驥悟刈荳荳ｪ髱呎∝摎・域滑 TCCL 髓牙芦豐咏ｮｱ + 謇灘魂 `[loaders]`・会ｼ瑚ｷ・Breezy 譌ｶ **荳陦碁・豐｡謇灘・譚･**・悟ｴｩ貅・井ｾ晄立譏ｯ `installAndCreateApplication 竊・beforeTest`縲りｿ呵ｯｴ譏・`Application` 逧・・蟒ｺ蜿醍函蝨ｨ豐咏ｮｱ蜉霓ｽ `AppHost` **荵句燕**・梧園莉･莉ｻ菴募・蝨ｨ `AppHost.run()` 謌門ｮ・噪髱呎∝・蟋句喧驥檎噪陦･謨鷹・螟ｪ譎壹・

扈楢ｮｺ・・*蜿悟刈霓ｽ蝎ｨ荳肴弍"驟咲ｽｮ豐｡隹・ｯｹ"・瑚梧弍 Robolectric 邇ｯ蠅・噪蛻帛ｻｺ鬘ｺ蠎・+ 螳ｿ荳ｻ stub jar 蜈ｱ蜷悟・螳夂噪**縲りｦ∝黒蜉霓ｽ蝎ｨ・悟ｿ・｡ｻ閾ｪ蟾ｱ謗･邂｡ `setUpApplicationState` / `installAndCreateApplication` 霑吩ｸ谿ｵ窶披比ｹ溷ｰｱ譏ｯ"諡・､門｣ｳ"譛ｬ霄ｫ縲りｿ吩ｹ滓ｭ｣螂ｽ隗｣驥贋ｺ・ｸｺ莉荵亥ｿ・｡ｻ諡・ｼ・

- 螳ｿ荳ｻ萓ｧ `android-35-stubs.jar` 隶ｩ stub 迚・android 邀ｻ蜿ｯ莉･豁｣蟶ｸ resolve・御ｺ取弍霍ｨ荳也阜逧・ｱｻ蝙倶ｸ榊源驟堺ｸ堺ｼ壼ｽ灘惻謚･髞呻ｼ瑚梧弍諡門芦荳壼苅豺ｱ螟・序謌・`ClassCastException`・・
- 豐咏ｮｱ萓ｧ逵滓ｭ｣逧・android-all + 謠呈｡ｩ譌豕募柱螳ｿ荳ｻ萓ｧ蜈ｱ蟄倅ｺ主酔荳荳ｪ蟇ｹ雎｡蝗ｾ縲・

### 4. 迥ｶ諤・
蝗槫ｽ貞・扈ｿ・・no regressions`・会ｼ喇ello / activitymanager / installerx / fdroid / editor 莠比ｸｪ `PASS diff 0%`・敬ellojni 諱｢螟埼ｦ門ｸｧ・畦ibchecker / devcheck / breezy 荳我ｸｪ xfail 蠖｢諤∵悴蜿假ｼ径potris 鬥門ｸｧ 5.7 s・・robe・峨・

譁ｰ蠅櫁ｰ・ｯ募ｼ蜈ｳ `-Dapk2win.debugLoaders`・域遠蜊ｰ AppHost 隗・ｧ堤噪蜉霓ｽ蝎ｨ體ｾ荳・TCCL・峨ょｮ・ｯ∵・莠・・蟾ｱ霍台ｸ榊芦・梧ｭ｣螂ｽ譏ｯ隨ｬ 3 闃ら噪隸∵紺縲・

### 5. 荳倶ｸ豁･・域究螟門｣ｳ逧・・菴楢ｧ・ｼ・・
1. 荳榊・襍ｰ JUnit・啻HostMain` 逶ｴ謗･譫・ `SandboxClassLoader` + 閾ｪ蟾ｱ逧・識蠅・ｮ樒鴫・御ｸ崎ｵｰ `RobolectricTestRunner`縲・
2. 邇ｯ蠅・ｮ樒鴫蜿ｪ髴隕∬ｿ吩ｺ幄・蜉幢ｼ壽ｳｨ蜀・shadow縲∝ｻｺ `ActivityThread`/`LoadedApk`/`ContextImpl`縲～setUpApplicationState`縲～setUpPackageStorage`縲～RuntimeEnvironment` 逧・撕諤∬｣・・縲ょ庄莉･莉・`AndroidTestEnvironment` 騾先ｮｵ謚・ｼ御ｽ・*蠢・｡ｻ閾ｪ蟾ｱ謖∵怏 `LoadedApk` 逧・classloader**・御ｿ晁ｯ∝ｮ・ｭ我ｺ取ｲ咏ｮｱ蜉霓ｽ蝎ｨ縲・
3. 螳ｿ荳ｻ `-cp` 蜴ｻ謗・`android-35-stubs.jar` 荳・app.jar・径pp.jar 蜿ｪ霑帶ｲ咏ｮｱ・・addURL` 謌冶・蟾ｱ諡ｼ URL 蛻苓｡ｨ・会ｼ瑚ｿ呎ｷ螳ｿ荳ｻ蜴区ｹ逵倶ｸ榊芦 app 荳・android 邀ｻ・御ｸ､荳ｪ荳也阜蝪梧・荳荳ｪ縲・
4. 螳梧・荳願ｿｰ荳臥せ蜷趣ｼ軍obolectric 蜿ｪ蜑ｩ shadow 蠎灘柱 android-all 逧・ｻ｣遐・㍼・繰Unit runner縲∵ｲ咏ｮｱ Instrumentation縲《tub jar 蜈ｨ驛ｨ蜿ｯ莉･蛻謗峨・

## M3.12 蜊募刈霓ｽ蝎ｨ關ｽ蝨ｰ・啾pp 荳・android 蜿ｪ蜑ｩ荳莉ｽ

### 1. 蛛壽ｳ・

`app.jar` 荳榊・霑帛ｮｿ荳ｻ classpath・梧隼逕ｱ `Apk2winRunner.configureSandbox` 蜿榊ｰ・ｰ・`SandboxClassLoader.addURL` 謖ょ芦豐咏ｮｱ・・SandboxTestRunner.classBlock` 驥瑚ｰ・畑・梧掠莠・`beforeTest`・梧園莉･譌ｩ莠・`Application` 蛻帛ｻｺ窶披碑ｿ呎ｭ｣譏ｯ M3.11 隨ｬ 3 闃・謌第婿莉｣遐∵擂荳榊所莉句・"逧・ｧ｣豕包ｼ峨Ａconfig/` 逶ｮ蠖穂ｻ咲蕗蝨ｨ螳ｿ荳ｻ `-cp`・壼ｮ・宵譛・`test_config.properties`・梧ｲ｡譛・class・悟ｮｿ荳ｻ逵倶ｸ榊芦蟆ｱ霍台ｸ肴・豬玖ｯ慕識蠅・ｼ域彫謗我ｼ夐蛹匁・ `org.robolectric.default` + `no handler for intent .../.MainActivity`・峨・

隨ｬ莠御ｸｪ蠢・｡ｻ螟・炊逧・せ・啻AndroidConfigurer` 譌譚｡莉ｶ `doNotAcquirePackage("kotlin.")`・径pp 閾ｪ蟶ｦ逧・67 荳ｪ `kotlin.*` 邀ｻ莠取弍蜿亥宵莉主ｮｿ荳ｻ蜉霓ｽ・形NoClassDefFoundError: kotlin/jvm/internal/l`縲よ眠蠅・`AppAwareConfig extends InstrumentationConfiguration`・悟渚蟆・､榊宛蝓ｺ邀ｻ 9 荳ｪ蟄玲ｮｵ・悟宵蟇ｹ app.jar 驥・*遑ｮ螳槫ｭ伜惠**逧・`kotlin.` 邀ｻ霑泌屓 `shouldAcquire=true`縲らｬｬ荳迚域叛陦梧紛荳ｪ app.jar・熊-Droid 遶句綾 `IllegalAccessError: org.bouncycastle.jcajce.provider.digest.KMacSpi`・・pp 蝨ｨ `app` loader縲～SHA3$Mappings` 蝨ｨ豐咏ｮｱ・会ｼ梧噺遯・芦 `kotlin.` 蜷取△螟阪・

螳ｿ荳ｻ逧・`android-35-stubs.jar` **荳崎・謦､**・壽滑螳・謙蛻ｰ `-Xbootclasspath/a:` 莨夊ｮｩ hello 蜻ｽ荳ｭ `Stub!`・・android.os.BaseBundle.<init>` 謚・`RuntimeException: Stub!`・会ｼ瑚・蟒ｺ譛蟆・stubs 蜿井ｼ壼惠 `@Config` 謌仙遭鮟倩ｮ､蛟ｼ隗｣譫・`android.app.Application` 逧・ｻｧ謇ｿ體ｾ譌ｶ `TypeNotPresentException`縲ょｮ・宵雍溯ｴ｣"隶ｩ螳ｿ荳ｻ逧・ｳｨ隗｣/蜿榊ｰ・恚蠕苓ｧ∬ｿ吩ｺ帷ｱｻ蝙句錐"・梧ｲ咏ｮｱ蟇ｹ android 邀ｻ莉咲┯莨伜・蜿・android-all・亥凄蛻吩ｸ蛻・・譏ｯ `Stub!`・峨・

### 2. 扈捺棡

蝗槫ｽ剃ｺ碑ｿ・`PASS diff 0%`・喇ello / hellojni / activitymanager / installerx / fdroid / editor縲ら音蛻ｫ譏ｯ **fdroid 逧・bouncycastle 騾蛹冶｢ｫ霑吩ｸ謾ｹ菫ｮ螂ｽ**・域ｭ､蜑・`regress-sixth` 驥瑚ｿ俶弍 FAIL・峨Ｃreezy 莉・`ClassCastException` 荳霍ｯ謗ｨ霑帛芦 `Application.onCreate`・瑚ｯｴ譏主曙蜑ｯ譛ｬ髣ｮ鬚倡｡ｮ螳樊ｶ亥､ｱ縲・

`installerx` 譛我ｸ谺｡ `FAIL diff 12.99%`・梧穐蝗ｾ蛛懷惠"驟咲ｽｮ"鬘ｵ窶披疲弍荳贋ｸ霓ｮ蟠ｩ貅・蕗荳狗噪 SharedPreferences 隶ｰ菴丈ｺ・tab・碁㍾譁ｰ install・域ｸ・data・牙錘 `PASS diff 0%`縲よ蕗隶ｭ・壽隼霑占｡梧慮蜷手ｦ・㍾陬・ｼ御ｸ崎・ `-NoInstall` 螟咲畑謨ｰ謐ｮ逶ｮ蠖輔・

### 3. breezy 逧・眠蜊｡轤ｹ・夊ｽｬ謐｢蝎ｨ謚・`new` 逧・ｱｻ蝙矩・髞・

蜿悟刈霓ｽ蝎ｨ豸亥､ｱ蜷趣ｼ梧垓髴ｲ逧・弍荳荳ｲ `VerifyError`・悟・驛ｨ關ｽ蝨ｨ `DexConverter.fixDirectSuperclassInstantiations`・咼EX 蜈∬ｮｸ `new-instance X` + `invoke-direct Y.<init>`・・ 譏ｯ逾門・・会ｼ慧ex2jar 謚・`new` 謾ｹ蜀呎・ Y・瑚御ｸ・*莨夐㍾謗堤嶌驍ｻ荳､荳ｪ `new`**・御ｺ取弍"隨ｬ k 荳ｪ `new` 蟇ｹ蠎皮ｬｬ k 荳ｪ DEX 蛻・・"霑呎擅隗・・蝨ｨ螟ｧ Compose 譁ｹ豕暮㈹蟆ｱ髞吩ｺ・・

騾蝉ｸｪ蟇ｹ荳顔噪荳我ｸｪ遶咏せ・・tools\DexCode.java` vs `javap -c`・会ｼ・

| 遶咏せ | 邇ｰ雎｡ | DEX | 蟄苓鰍遐・|
|---|---|---|---|
| `androidx/work/impl/v.a` @1094 | `putfield o7/e.a` 謾ｶ蛻ｰ `nc/b` | `new-instance o7/e` + `Object.<init>` | `new java/lang/Object` |
| `androidx/compose/animation/core/u.<init>(View)` @31 | `putfield a0.t` 謾ｶ蛻ｰ `yh/b` | `new-instance a0` + `yh/b.<init>` | `new yh/b`・・a0 extends yh/b`・・|
| `k2/a.apply` @2551 | 螳槫盾 `ArrayList` 荳肴弍 `pi/a` | `new-instance pi/a` + `pi/a.<init>(J)V` | `new java/util/ArrayList` + `ArrayList.<init>(J)V` |

隸戊ｿ・噪菫ｮ豕包ｼ夂ｱｻ蝙矩・蟇ｹ + 逕ｨ騾秘・蟇ｹ・・requiredType` 莉主ｭ玲ｮｵ/貅｢蜃ｺ蛻ｰ螻驛ｨ蜿倬㍼蜀・`putfield` 逧・owner 蜿肴耳逵滓ｭ｣逧・ｱｻ蝙具ｼ会ｼ瑚・謚・`u(View)` 菫ｮ蟇ｹ・御ｽ・`activitymanager`/`installerx`/`fdroid`/`libchecker` 蝗帑ｸｪ譬ｷ譛ｬ遶句綾 `VerifyError` 騾蛹厄ｼ・j4.d.a` 驥・`new IllegalStateException` 荳・`new StringBuilder` 陲ｫ蟇ｹ隹・ｼ峨・*扈楢ｮｺ・夐擒 `new` 逧・ｱｻ蝙句柱逕ｨ騾皮懸荳榊庄髱・悟ｿ・｡ｻ蝗槫芦 DEX 逧・ｯ・ｭ伜勣豬・*・・new-instance vR,T` 蜷朱擇霍溽噪 `invoke-direct {vR,...}` 謇肴弍譚・ｨ・・蟇ｹ・峨よ隼蜉ｨ蟾ｲ蟄伜芦蛻・髪 `wip/dex-new-typing`・形main` 蝗樣蛻ｰ c6 騾ｻ霎托ｼ悟屓蠖呈△螟榊・扈ｿ縲・

### 4. 諡・､門｣ｳ逧・ｸ倶ｸ豁･・郁ｧ・ｼ蟾ｲ扈・喧・・

M3.11 隨ｬ 5 闃るぅ荳画擅驥鯉ｼ檎ｬｬ 3 譚｡・・pp.jar 蜿ｪ霑帶ｲ咏ｮｱ・画悽谿ｵ蟾ｲ螳梧・縲りｿ伜黄・・

1. `HostMain` 荳崎ｵｰ `JUnitCore`・啻AppHost` 逧・`@RunWith`/`@Config`/`@GraphicsMode`/`@LooperMode` 蜈ｨ驛ｨ蜴ｻ謗峨・
2. 閾ｪ蟾ｱ陬・・邇ｯ蠅・ょｷｲ遑ｮ隶､蜿ｯ逕ｨ逧・・蠑蜈･蜿｣・啻AndroidTestEnvironment(Sdk compileSdk, Sdk runtimeSdk, ShadowProvider[], TestEnvironmentLifecyclePlugin[])` 譏ｯ public 譫・蝎ｨ・形setUpApplicationState(String, ConfigurationStrategy.Configuration, AndroidManifest)` 譏ｯ public 譁ｹ豕包ｼ嫣SandboxManager.SandboxBuilder.build(InstrumentationConfiguration, Sdk, Sdk, ResourcesMode.Mode, SQLiteMode.Mode)` 荵溯・逶ｴ謗･隹・よ園莉･螟門｣ｳ荳榊ｿ・㍾蜀咏識蠅・ｼ悟宵隕・*閾ｪ蟾ｱ謖∵怏 `Configuration` + `AndroidManifest` + `ShadowProvider[]` 蟷ｶ謚・`LoadedApk` 逧・classloader 髓画・豐咏ｮｱ蜉霓ｽ蝎ｨ**・悟黄荳倶ｺ､扈・`AndroidTestEnvironment`縲・
3. 荵句錘 `junit-4.13.2.jar`縲～junit-4.18.1.jar`・・obolectric 逧・JUnit 騾る・螻ゑｼ峨～android-35-stubs.jar` 謇榊庄閭ｽ逵滓ｭ｣蛻謗峨・

## M3.13 荳､荳ｪ譁ｰ譬ｷ譛ｬ逧・ｻ楢ｮｺ・御ｻ･蜿願ｽｬ謐｢蝎ｨ驟榊ｯｹ逧・ｸ画ｬ｡螟ｱ雍･

### 1. `flar2.devcheck`・・evCheck v6.61・会ｼ夊ｷ台ｸ堺ｺ・ｼ御ｸ､荳ｪ迢ｬ遶句次蝗

`MainApp.<clinit>` 竊・`com.pairip.StartupLauncher.launch` 竊・`VMRunner.<clinit>` 竊・`UnsatisfiedLinkError: dlopen failed: library "libpairipcore.so" not found`縲・

- 謇倶ｸ顔噪譁・ｻｶ譏ｯ AAB 逧・`base.apk`・・3,897,020 B・会ｼ形jar tf` 驥・*豐｡譛我ｻｻ菴・`lib/` 譚｡逶ｮ**・形lib/arm64-v8a/libpairipcore.so` 蝨ｨ蜊慕峡逧・arm64 split 驥後・
- 蟆ｱ邂苓｡･荳贋ｹ滓ｲ｡逕ｨ・啀airIP 譏ｯ Play 逧・刈蝗ｺ螢ｳ・檎悄螳樣ｻ霎大惠 `assets/` 荳・34 荳ｪ 16 菴埼囂譛ｺ蜷肴枚莉ｶ驥鯉ｼ檎罰 native VM 隗｣蟇・錘謇ｧ陦後りｽｬ謐｢莠ｧ迚ｩ 3972 荳ｪ邀ｻ驥・`com/pairip/` 蜿ｪ譛・13 荳ｪ縲・

蝗槫ｽ帝㈹扈ｧ扈ｭ `xfail: libpairipcore.so`縲よΦ逵狗判髱｢蜿ｪ閭ｽ謇ｾ v5.x 驍｣邀ｻ豐｡荳雁｣ｳ逧・∫沿譛ｬ縲・

### 2. `隶ｾ螟・ｿ｡諱ｯby豬∬亜 vv2.9.16`・・com.liuzh.deviceinfo`・会ｼ夊｣・ｾ嶺ｸ翫∬・蜷ｯ蜉ｨ・悟今蝨ｨ霓ｬ謐｢蝎ｨ

蟷ｲ蜃蛹・ｼ壼黒 `classes.dex` 7.7 MB・悟宵譛・Bugly/umeng 蝗帑ｸｪ ABI 逧・so・梧裏螢ｳ縲・

- 螳芽｣・ｼ啻-Xmx192m` 逶ｴ謗･ `OutOfMemoryError`・形-Xmx1500m` 霑・よ園莉･ `build.gradle` 逧・`applicationDefaultJvmArgs` 莉・`-Xmx192m` 謠仙芦 `-Xmx1024m`・亥､溯ｷ題ｿ吩ｸｪ 7.7 MB dex 逧・1067 荳ｪ邀ｻ・峨・
- 霑占｡鯉ｼ啻SplashActivity.onCreate` 蜈域寵 `VerifyError a/a.t`・・LayoutInflater.MaterialButton` 驍｣荳螟・ｼ会ｼ悟・謦・`C0/b.run()V @2510`・啻Type 'J2/c' is not assignable to 'D1/j'`縲ゆｸ､螟・・譏ｯ dex2jar 謚・`new` 逧・ｱｻ蝙矩・髞吶・
- 蟾ｲ菴應ｸｺ `probe` 霑・`tools\regress\apps.csv`・・Source=installed`・碁∩蠑荳ｭ譁・ｷｯ蠕・ｼ会ｼ御ｸ倶ｸ谺｡蜈ｨ驥丞屓蠖剃ｼ夐㍾霓ｬ蟷ｶ隶ｰ蠖募ｮ・●蝨ｨ蜩ｪ荳ｪ邀ｻ縲・

### 3. 霓ｬ謐｢蝎ｨ驟榊ｯｹ・壻ｸ画ｬ｡蟆晁ｯ募・驛ｨ陲ｫ隸∽ｼｪ

`C0/b.run` 逧・DEX 蛻・・蠎丞・譏ｯ `J2/b, D1/j, J2/c, J2/b, D1/j, J2/c`・悟ｭ苓鰍遐・ぅ谿ｵ蜊ｴ譏ｯ `new J2/b, new J2/c, new J2/c`縲・EX 逵滓ｭ｣隕∫噪 `D1/j` 蝨ｨ蟄苓鰍遐・㈹譬ｹ譛ｬ豐｡蜃ｺ邇ｰ・瑚・`J2/c` 螟壻ｺ・ｸ莉ｽ縲・

| 菫ｮ豕・| 萓晄紺 | 扈捺棡 |
|---|---|---|
| 隗・・ A・壻ｻ惹ｽｿ逕ｨ轤ｹ蜿肴耳謇髴邀ｻ蝙具ｼ・putfield` 蟄玲ｮｵ邀ｻ蝙九∵ｺ｢蜃ｺ蛻ｰ螻驛ｨ蜀・`CHECKCAST`/`invokevirtual` 逧・owner・・| 蟇ｹ雎｡關ｽ蝨ｰ螟・| 菫ｮ螂ｽ `a/a.t`・御ｽ・c7 隶ｩ installerx・・Call to wrong <init> method`・峨’droid・・Bad type on operand stack`・峨〕ibchecker縲∥potris縲》ermux 蜷梧慮騾蛹・|
| 隗・・ B・啻new` 逧・ｱｻ荳榊｣ｰ譏取ｭ｣蝨ｨ隹・噪 `<init>`・瑚梧・螂ｽ蜿ｪ譛我ｸ荳ｪ蛻・・螢ｰ譏・| 譫・蝎ｨ蟄伜惠諤ｧ | c8 莉榊搶・啻J2/c` 蝗荳ｺ譛牙粋謌・`(int,Object)` 譫・蝎ｨ閠御ｸ・`D1/j` 譌豕募玄蛻・ｼ嫻droid 逧・`new ApplicationComponentManager` 蜿崎瑚｢ｫ謳懷芦**蜀・ｱょｯｹ雎｡**逧・`Hilt_App$1.<init>` 荳・|
| 隗・・ C・壽潔邀ｻ蝙句★譁ｹ豕慕ｺｧ譎ｮ譟･・・EX 隶｡謨ｰ vs 蟄苓鰍遐∬ｮ｡謨ｰ・・| 螟夐㍾髮・ｯｹ豈・| 譁ｹ豕慕ｺｧ隶｡謨ｰ諱ｰ螂ｽ蟷ｳ陦｡・亥悪逧・・謾ｯ驥梧怏 `new D1/j` 謚ｵ謗会ｼ会ｼ檎悄豁｣遏帷崟蜿ｪ蝨ｨ蝓ｺ譛ｬ蝮礼ｺｧ・梧婿豕慕ｺｧ譌莉主愛螳・|

譛扈域滑 `DexConverter` 蝗樣蛻ｰ c6 騾ｻ霎托ｼ形CONVERTER_VERSION` 謠仙芦 **c9** 莉･萓ｿ驥崎ｽｬ縲・

扈楢ｮｺ・亥・扈吩ｸ倶ｸ豁･・会ｼ・*蝨ｨ蟄苓鰍遐∽ｾｧ謗ｨ譁ｭ `new` 逧・ｱｻ蝙倶ｸ榊庄髱**窶披皮ｱｻ蝙九∫畑騾斐∵桷騾蝎ｨ蟄伜惠諤ｧ驛ｽ閭ｽ陲ｫ蜷域・邀ｻ蜷梧慮貊｡雜ｳ縲よ揀螽∽ｿ｡諱ｯ蜿ｪ蝨ｨ DEX 萓ｧ・啻new-instance vR, T` 蜷朱擇蠢・┯霍・`invoke-direct {vR, ...}, T.<init>`縲ゆｸ倶ｸ豁･蠎泌・謚・*蟄苓鰍遐∝ｱ驛ｨ讒ｽ 竊・DEX 蟇・ｭ伜勣 `vR`** 逧・丐蟆・ｻｺ襍ｷ譚･・・ex2jar 蟇ｹ豈丈ｸｪ譁ｹ豕慕噪讒ｽ菴榊・驟肴弍遞ｳ螳夂噪・会ｼ悟・逕ｨ螳・★荳蟇ｹ荳驟榊ｯｹ・瑚ｿ呎ｷ `J2/c` 荳・`D1/j` 荳埼怙迪懊・

### 4. 邇ｯ蠅・ｺ区腐・哦 逶倩｢ｫ蝗樊噺遶呎酎貊｡・御ｻ･蜿雁屓蠖定・譛ｬ豐｡譛芽ｶ・慮

譛ｬ霓ｮ螟壽ｬ｡驥崎｣・柱蜈ｨ驥丞屓蠖剃ｹ句錘・隈・・6 GB・牙序謌・0 蟄苓鰍蜿ｯ逕ｨ・形fsutil volume diskfree` 荳・`Get-Volume` 驛ｽ謚･ 0・御ｻｻ菴募・蜈･・亥性 Robolectric 螟榊宛 nativeruntime 襍・ｺｧ・蛾・螟ｱ雍･縲ょ頃遨ｺ髣ｴ逧・弍 `G:\$RECYCLE.BIN`・・.85 GB・悟・荳ｭ 13095 譚｡扈・`$I*` 蜈・焚謐ｮ蜿肴衍遑ｮ隶､譚･閾ｪ `G:\apk2win`・亥紙霓ｮ regress 逶ｮ蠖輔］ative 荳ｭ髣ｴ莠ｧ迚ｩ縲∵立 app.jar 荳・base.apk 蜑ｯ譛ｬ・峨・

- `Remove-Item`・・S 5.1・牙唖霑吩ｺ帶枚莉ｶ譌ｶ螳樣刔譏ｯ謚雁ｮ・ｻｬ**謳ｬ霑帛屓謾ｶ遶・*・梧園莉･"蛻莠・ｽ・ｸ埼㈱謾ｾ"縲ょ屓謾ｶ遶咎㈹逧・擅逶ｮ蟇ｹ譎ｮ騾夂畑謌ｷ `DELETE` 逶ｴ謗･陲ｫ諡抵ｼ・Access denied`・梧枚莉ｶ譛ｬ霄ｫ蜿ｯ隸ｻ蜿ｯ蜀呻ｼ会ｼ形Clear-RecycleBin` 荳・`rd /s /q` 驛ｽ蜊｡菴上・
- 譛画譜逧・ｻ墓ｳ墓弍**謌ｪ譁ｭ**・啻[IO.File]::Open($path,'Open','ReadWrite').SetLength(0)`・悟宵髴蜀呎揀髯撰ｼ御ｸ谺｡蝗樊噺 8.6 GB・・98 荳ｪ 竕･2 MB 逧・枚莉ｶ・峨ゆｻ･蜷取ｸ・尨莨伜・逕ｨ霑吩ｸｪ・御ｸ崎ｦ∵欠譛・`Remove-Item`縲・
- `tools\regress.ps1` 蜷梧ｭ･遲牙ｾ・`apk2win.ps1 run`・・*豐｡譛臥｡ｬ雜・慮**縲Ｎesh 逧・ｭ・JVM 莨壽裏隗・`-Dapk2win.maxSeconds` 謖ゆｽ擾ｼ亥今蝨ｨ蜷ｯ蜉ｨ譌ｩ譛滂ｼ檎尅逹｣郤ｿ遞区ｲ｡謗･邂｡・会ｼ梧紛譚｡蝗槫ｽ貞ｰｱ蛛懷惠驍｣驥鯉ｼ梧悽谿ｵ謇句勘譚霑・ｸ､谺｡縲ゆｸ倶ｸ豁･蠎皮ｻ呎ｯ丈ｸｪ譬ｷ譛ｬ蜉 `WaitForExit(ms)` + 雜・慮 `Stop-Java`縲・


## M3.14 LibChecker 謇馴夲ｼ啅nsafe縲∽ｸｻ蠕ｪ邇ｯ髦ｲ謚､縲｛hos 譯ｩ

`com.absinthe.libchecker` 2.4.2 邇ｰ蝨ｨ蛻ｰ鬥門ｸｧ・・first frame 20.8s`・会ｼ檎判髱｢荳主渕郤ｿ `diff 0%`・悟屓蠖帝㈹蟾ｲ莉・`xfail` 謠仙合荳ｺ `ok`縲ょｮ・ｹ句燕譏ｯ荳我ｻｶ螂鈴㈹譛髫ｾ逧・ｸ荳ｪ・悟今轤ｹ蜈ｨ蝨ｨ `Application` 蜷ｯ蜉ｨ髦ｶ谿ｵ・悟・蝗帛ｱょ翁謗会ｼ・

1. **`sun.misc.Unsafe`**縲Ａorg.lsposed.hiddenapibypass` 逧・`<clinit>` 逕ｨ蜿榊ｰ・響 `Unsafe`・・Class.getDeclaredMethod("getUnsafe")`・会ｼ梧園莉･謾ｹ `INVOKESTATIC` 謇謎ｸ堺ｸｭ縲ＡUnsafeGetRewriter` 謾ｹ謌先滑**邀ｻ蟄鈴擇驥・*謐｢謌・`apk2win.runtime.UnsafeAccess`・碁ぅ荳ｪ邀ｻ逧・ｭ玲ｮｵ蜥梧婿豕墓ｲｿ逕ｨ JDK 逧・酔蜷榊酔遲ｾ蜷搾ｼ御ｺ取弍蠎楢・蟾ｱ逧・渚蟆・衍蠕怜芦・嫣--add-opens jdk.unsupported/sun.misc=ALL-UNNAMED` 隶ｩ螳・ｯｻ蛻ｰ逵溽噪驍｣荳ｪ縲・
2. **`Looper.loop()` 豁ｻ蠕ｪ邇ｯ**縲る亟髣ｪ騾蠎謎ｼ壼ｾ荳ｻ looper post 荳荳ｪ `while (true) { try { Looper.loop(); } catch {} }`縲ら悄譛ｺ荳願ｿ呎弍"驥榊星荳ｻ蠕ｪ邇ｯ"・瑚ｿ咎㈹荳ｻ蠕ｪ邇ｯ逕ｱ `AppHost` 鬩ｱ蜉ｨ・悟ｵ悟･礼噪驍｣螻よｰｸ霑應ｸ崎ｿ泌屓窶披罵ibchecker 蟆ｱ謖ょ惠 `RuntimeEnvironment.setQualifiers` 驥・idle 逧・慮蛟吶ＡLooperSupport.loop()` 蝨ｨ荳ｻ郤ｿ遞狗峩謗･霑泌屓・形LooperLoopRewriter` 蜀肴滑霍ｳ蝗櫁・霄ｫ逧・ぅ譚｡ `goto` 謾ｹ謌・`return`・悟凄蛻咏ｩｺ霓ｬ莨夂Ι貊｡荳荳ｪ譬ｸ縲・
3. **`ohos/` 蜻ｽ蜷咲ｩｺ髣ｴ**縲ゆｸ荳ｪ霍ｨ蟷ｳ蜿ｰ AAR 謚企ｸｿ闥咎ぅ荳蜊顔蕗蝨ｨ DEX 驥鯉ｼ形ya.e` 逧・`ServiceLoader` 蝨ｨ蛻晏ｧ句喧譌ｶ隗｣譫・`ohos.app.AbilityContext`・窟ndroid 蛹・㈹譬ｹ譛ｬ豐｡譛芽ｿ吩ｸｪ邀ｻ縲りｽｬ謐｢蝎ｨ邇ｰ蝨ｨ扈・*豈丈ｸｪ陲ｫ蠑慕畑逧・`ohos/` 邀ｻ蝙矩譯ｩ**・檎ｱｻ霑俶弍謗･蜿｣逕ｱ蠑慕畑譁ｹ蠑丞・螳夲ｼ・extends` / `invokeinterface` / `NEW`・会ｼ悟ｹｶ謚・`ohos/` 蠖謎ｽ懈｡・楔辷ｶ邀ｻ譚･霓ｬ蜿第桷騾蝎ｨ縲よｳｨ諢・`gb/a` 譏ｯ `class gb/a extends ohos.app.AbilityContext`縲～yc/a` 蜿育ｻｧ謇ｿ `gb/a` 蟷ｶ謚・`this` 莨扈呎磁蜿苓ｯ･邀ｻ蝙狗噪隹・畑・梧園莉･**荳崎・**謚・`gb/a` 謾ｹ謌千ｻｧ謇ｿ `Object`窶披秘ぅ譬ｷ `yc/a` 譬｡鬪悟､ｱ雍･・郁ｯ戊ｿ・ｼ梧冠 `Bad type on operand stack`・峨・

謗･蜈･鬘ｺ蠎丞序謌・`NativeRewriter(PathCallRewriter(LooperLoopRewriter(UnsafeGetRewriter(in))))`・形CONVERTER_VERSION` 蛻ｰ c14縲・

## M3.15 Breezy 雜願ｿ・VerifyError・悟今蝨ｨ WAL 逧・・莠ｫ蜀・ｭ・

`org.breezyweather` 6.1.1 邇ｰ蝨ｨ霑・ｺ・・驛ｨ蟄苓鰍遐∵｡鬪鯉ｼ瑚ｿ帛芦謇灘ｼ謨ｰ謐ｮ蠎難ｼ梧怙蜷主●蝨ｨ `PRAGMA journal_mode` 逧・`SQLITE_IOERR_SHORT_READ`縲ゆｸｭ髣ｴ蝗帛ｱゑｼ・

1. **`new`/`<init>` 驟榊ｯｹ逧・ｸ臥ｧ埼漠菴・*・磯・譏ｯ d8 謚顔ｩｺ譫・蝎ｨ蜷亥ｹｶ蛻ｰ逾門・騾謌千噪・会ｼ・
   - DEX 蛻・・蠎丞・謖・*菴咲ｽｮ**蟇ｹ鮨蝉ｸ榊庄髱・單ex2jar 莨壻ｸ｢荳譚｡ `new`・・k9/a.j` 驥・`y/q1` DEX 蝗帶ｬ｡縲∝ｭ苓鰍遐∽ｸ画ｬ｡・会ｼ瑚御ｸ・*鬘ｺ蠎丈ｹ滉ｼ壽困**・・androidx/work/q0.P` 蜈亥・ `new j0` 蜀榊・ `MutableLiveData`・峨らｬｬ荳谺｡蟇ｹ荳堺ｸ贋ｹ句錘謨ｴ谿ｵ髱咎ｻ倩ｷｳ霑・ｼ檎蕗荳・`new b0/a`・域歓雎｡邀ｻ・牙柱 `new Object`・域婿豕戊ｿ泌屓 `androidx.work.d0`・峨よ隼謌占ｮ､鬚・黄菴呎悴蛹ｹ驟埼｡ｹ縲・
   - `invokespecial` 蜿ｯ莉･謖・髄逾門・閠・`new` 譛ｬ霄ｫ豐｡髞呻ｼ啻new-instance androidx/collection/f; invoke-direct androidx/collection/n1.<init>` 陲ｫ JVM 蛻､ `Call to wrong <init>`縲りｿ呎慮蜊ｳ菴ｿ `new` 荳咲畑謾ｹ・御ｹ溯ｦ∵滑譫・蝎ｨ謾ｹ蛻ｰ蛻・・逧・ｱｻ縲・
   - 譫・蝎ｨ荳堺ｸ螳夊・莉・`new` 逧・`DUP` 蜷朱擇謇ｾ蛻ｰ・單ex2jar 莨壽滑蟇ｹ雎｡蟄倩ｿ帛ｱ驛ｨ讒ｽ蜀咲ｮ怜盾謨ｰ・・new; astore; ...; aload; invokespecial`・会ｼ形androidx/work/impl/model/f.invoke` 蜿ｪ逕ｨ霑吩ｸ遘榊ｽ｢諤√り｡･莠・ｿ咏ｧ埼・蟇ｹ・悟ｹｶ荳・*蠏悟･怜・驟崎ｦ∵潔豺ｱ蠎ｦ霍ｳ霑・*・悟凄蛻吝､門ｱゆｼ夊｢ｫ驟堺ｸ雁・螻ら噪譫・蝎ｨ・・org/breezyweather/i.e()` 蟆ｱ譏ｯ霑呎ｷ髞吩ｺ・ｸ霓ｮ・峨・
2. **native 萓ｧ荳謇ｹ譁・ｻｶ syscall**・亥・驛ｨ逕ｱ `APK2WIN_SYSCALL_LOG` 騾蝉ｸｪ證ｴ髴ｲ・会ｼ啻pread64`/`pwrite64`(67/68)縲～gettimeofday`(169)縲～fcntl`(25)縲～ioctl`(29 竊・ENOTTY)縲～fsync`/`fdatasync`(81/82)縲～unlinkat`/`renameat`/`mkdirat`(34/35/38)縲～nanosleep`(101)縲・
3. **`F_GETLK` 蠢・｡ｻ蜀吝屓陬∝・**縲よ遠轤ｹ譏ｾ遉ｺ 97 谺｡ `fcntl` 蜈ｨ驛ｨ謌仙粥縲∝唆驥崎ｯ穂ｺ・89 谺｡ `nanosleep`・啻F_GETLK` 譏ｯ"謚顔ｻ捺棡蜀呵ｿ・`struct flock`"逧・ｰ・畑・梧・莉ｬ霑泌屓 0 蜊ｴ豐｡蝪ｫ・郡QLite 隸ｻ蛻ｰ譬井ｸ顔噪蝙・慇蟆ｱ隶､螳壽怏蛻ｫ逧・ｿ帷ｨ区戟蜀咎煤縲Ｂrm64 逧・`struct flock64` 譏ｯ `short l_type, short l_whence` 荵句錘 8 蟄苓鰍蟇ｹ鮨千噪 `l_start@8 / l_len@16 / l_pid@24`・悟・ `l_type = F_UNLCK` 蜊ｳ蜿ｯ縲・
4. **蜑ｩ荳狗噪郛ｺ蜿｣譏ｯ WAL 逧・`-shm`**縲よ律蠢玲仞遉ｺ `ftruncate` 謚・`-wal` 謌ｪ蛻ｰ 3 蟄苓鰍蜷趣ｼ梧潔 4096 豁･髟ｿ騾宣｡ｵ蜀・1 蟄苓鰍・梧磁逹隕・`mmap` 霑吝摎蜈ｱ莠ｫ蜀・ｭ倪披碑・shim 逧・`mmap` 蜿ｪ蛛壼諺蜷肴丐蟆・ｼ・flags=0x22, fd=-1`・峨りｿ吩ｸ肴弍荳陦檎噪菫ｮ陦･・碁怙隕・*譁・ｻｶ譏蟆・*霑吩ｸ螻ゑｼ・mmap(MAP_SHARED, fd)` + `msync` + `munmap` 蝗槫・・峨Ａtools\regress\apps.csv` 驥・breezy 逧・blocker 蜀咏噪譏ｯ `sqlite nativeOpen`・悟ｮ樣刔蛛懷惠 WAL 髦ｶ谿ｵ縲・

荳贋ｸ遶"蝨ｨ蟄苓鰍遐∽ｾｧ謗ｨ譁ｭ `new` 逧・ｱｻ蝙倶ｸ榊庄髱"莉咲┯謌千ｫ具ｼ御ｽ・鴫蝨ｨ譛我ｺ・峩逵∫噪蛛壽ｳ包ｼ・*荳肴耳譁ｭ邀ｻ蝙具ｼ悟宵隶､鬚・DEX 逧・ぅ荳莉ｽ蛻・・**・御ｸ蟇ｹ荳蛹ｹ驟堺ｸ埼怙隕∵ｧｽ菴肴丐蟆・・

## M3.16 Termux 謇馴夲ｼ壻ｼ夊ｯ晁・譚縲∽ｼｪ騾謠剰ｿｰ隨ｦ・梧怙蜷取滑扈育ｫｯ謳ｬ霑・JVM

`com.termux` 0.118.3 邇ｰ蝨ｨ霑帛芦扈育ｫｯ・育ｻｿ蟄・`Welcome to Termux!`縲～$` 謠千､ｺ隨ｦ縲∝ｺ暮Κ ESC/CTRL/ALT/譁ｹ蜷鷹醗譬擾ｼ会ｼ瑚ｿ・ｨ・15 遘剃ｻ･荳贋ｸ榊・閾ｪ譚・悟屓蠖帝㈹蟾ｲ莉・`probe` 謠仙合荳ｺ `ok`・・diff 0%`・碁ｦ門ｸｧ 26.3 s・峨ゆｸ牙ｱゑｼ梧ｯ丈ｸ螻る・蝨ｨ荳贋ｸ荳ｪ菫ｮ螂ｽ蜷取燕髴ｲ蜃ｺ譚･縲・

### 1. 莨夊ｯ昜ｸ肴弍隸ｻ螟ｱ雍･・梧弍 waitFor 遶句綾霑泌屓

蜈亥燕逧・愛譁ｭ・・reader 隸ｻ荳榊芦 竊・session 扈捺據 竊・service stopSelf 竊・unbind 竊・finish"・蛾得蟇ｹ莠・ｽ・ｵｷ轤ｹ髞吩ｺ・ら悄豁｣逧・次蝗蝨ｨ `TerminalSession$3`・・

```
0: getfield mShellPid
7: invokestatic com/termux/terminal/JNI.waitFor:(I)I
10: istore_1
...
30: Handler.obtainMessage(4, Integer.valueOf(pid)) 竊・sendMessage
```

`waitFor` 荳霑泌屓蟆ｱ蜿・message 4・御ｸｻ郤ｿ遞・`onSessionFinished 竊・removeFinishedSession 竊・finishActivityIfNotFinishing`縲よ・莉ｬ逧・syscall 螻・`wait4` 蟇ｹ蛛・pid 遶句叉蝗・`ECHILD`・梧園莉･**譌隶ｺ pty 螂ｽ荳榊･ｽ・御ｼ夊ｯ晞・莨壼惠荳蟶ｧ荵句・扈捺據**縲・

螳壻ｽ肴焔谿ｵ蛟ｼ蠕礼蕗逹・啻FinishProbe.finish(Activity)` 蝨ｨ `PathCallRewriter` 驥梧崛謐｢ `INVOKEVIRTUAL finish()V`・悟・謚雁・域遠蜃ｺ譚･蜀崎ｰ・悄 `finish()`縲よｳｨ諢・dex 驥・`TermuxActivity.this.finish()` 逧・owner 譏ｯ **`com/termux/app/TermuxActivity`** 閠御ｸ肴弍 `android/app/Activity`・悟宵謖牙錘閠・源驟堺ｼ壻ｸ譚｡驛ｽ謾ｹ荳榊芦縲∝・井ｻ荵磯・荳肴遠・育ｬｬ荳谺｡蟆ｱ譏ｯ霑吩ｹ育區霍醍噪・峨・

菫ｮ豕包ｼ啻JNI.waitFor` 驥榊ｮ壼髄蛻ｰ `PtyProcess.waitFor`・檎擅蛻ｰ蠎皮畑騾蜃ｺ荳ｺ豁｢縲・

### 2. 莨ｪ騾逧・`FileDescriptor` 隸ｻ荳榊・謨ｰ謐ｮ

`TerminalSession.wrapFileDescriptor` 蜿ｪ蜀・`FileDescriptor#fd`縲８indows JDK 逧・ｯｻ蜿冶ｷｯ蠕・ｼ伜・逵・`handle`・梧眠蟇ｹ雎｡譏ｯ 0・井ｸ肴弍 -1・会ｼ形handleval()` 莠取弍荳榊屓關ｽ `_get_osfhandle(fd)`・檎ｬｬ荳谺｡ `read` 蟆ｱ螟ｱ雍･縲ＡPtyFd.wrap` 謚・`handle` 隶ｾ謌・`-1L` 譏ｯ蟇ｹ逧・ｼ御ｽ・叉萓ｿ霑呎ｷ CRT 謠剰ｿｰ隨ｦ陦ｨ霑吩ｸ邇ｯ莉堺ｸ榊庄髱窶披馬ative 萓ｧ `_open_osfhandle` 蜃ｺ譚･逧・fd 荳・JVM 蜀・Κ `FileInputStream` 螳樣刔襍ｰ逧・唱譟・ｸ肴弍荳蝗樔ｺ具ｼ悟ｮｹ蠢榊ｺｦ螟ｪ菴趣ｼ御ｸ榊ｼ蠕礼ｻｧ扈ｭ隹・・

### 3. 扈育ｫｯ謨ｴ菴捺成霑・JVM

`PtyStream` 逕ｨ荳蟇ｹ `PipedInputStream`/`PipedOutputStream` 陦ｨ遉ｺ荳荳ｪ莨夊ｯ晢ｼ啻createSubprocess` 霑泌屓荳荳ｪ id・・01 襍ｷ・会ｼ悟ｹｶ襍ｷ荳荳ｪ daemon 郤ｿ遞区屋貍・shell・域ｬ｢霑手ｯｭ縲∝屓譏ｾ縲・譬ｼ縲～clear`/`help`/`echo`/`exit` 蜀・ｻｺ・悟・莉門多莉､蝗・`command not found`・峨りｽｬ謐｢蝎ｨ謚・

- `INVOKESTATIC com/termux/terminal/JNI.createSubprocess(...)I` 竊・`PtyStream.createSubprocess(...)I`・亥酔遲ｾ蜷搾ｼ碁｡ｺ謇区滑 `pid[0]` 蝪ｫ荳荳ｪ蜒乗ｷ逧・ｼ・会ｼ・
- `com/termux/terminal/TerminalSession$1` 蜥・`$2` 驥檎噪 `NEW java/io/FileInputStream` / `FileOutputStream` 竊・`PtyInputStream` / `PtyOutputStream`・梧桷騾蝎ｨ蜷御ｸｺ `(FileDescriptor)`・悟・驛ｨ謖・descriptor 逧・`fd` 謨ｰ蛟ｼ譟･莨夊ｯ晢ｼ梧衍荳榊芦蟆ｱ蝗櫁誠蛻ｰ逵滓枚莉ｶ豬・ｼ・
- 霑吩ｸ､荳ｪ郤ｿ遞矩㈹ `invokevirtual FileInputStream/FileOutputStream.*` 逧・owner 謾ｹ蛻ｰ `InputStream`/`OutputStream`・域隼邀ｻ蜷・receiver 邀ｻ蝙句序莠・ｼ御ｸ肴隼 owner 逶ｴ謗･ `Bad type on operand stack`・峨・

荳､荳ｪ蠢・｡ｻ遏･驕鍋噪蝮托ｼ・

1. **謾ｹ `NEW` 莨夊ｿ槫ｸｦ譬亥ｸｧ螟ｱ謨医・* 蜴・`StackMapTable` 驥瑚ｿ俶弍 `java/io/FileInputStream`・形ClassWriter(reader, 0)` 蜴滓ｷ菫晉蕗蟆ｱ謚･ `VerifyError: Bad type on operand stack`縲ょ宵蟇ｹ `TerminalSession$1/$2` 霑吩ｸ､荳ｪ邀ｻ蛻・芦 `COMPUTE_FRAMES`・郁・螳壻ｹ・`getCommonSuperClass` 蝨ｨ邀ｻ荳榊惠 classpath 譌ｶ蝗櫁誠 `Object`・会ｼ悟・菴咏ｱｻ菫晄戟蜴溷ｸｧ荳榊勘縲・
2. **`--add-opens java.base/java.io=ALL-UNNAMED` 蠢・｡ｻ逡咏捩**・形PtyFd.number()` 隕∬ｯｻ `fd` 遘∵怏蟄玲ｮｵ縲・

### 4. 隸頑妙蠑蜈ｳ逧・噺謨・

`FinishProbe` 逧・・医～ActivityStack` 逧・ｭ玲ｮｵ dump 邇ｰ蝨ｨ驛ｽ蜿ｪ蝨ｨ `-Dapk2win.appLog=true` 譌ｶ霎灘・・梧ｭ｣蟶ｸ霍台ｸ榊・蛻ｷ螻上Ａnative/src/pty.rs` 荳・`runtime.rs` 逧・pty/`clone`/`wait4`/`kill` 驛ｨ蛻・ｿ晉蕗・・/dev/ptmx` 莉肴弍隶ｾ螟・ｱょ・蜿｣・会ｼ御ｽ・ｽ灘燕體ｾ霍ｯ荳榊・扈剰ｿ・ｮ・・

### 5. 霑俶ｲ｡蛛夂噪

`bash` 譛ｬ霄ｫ豐｡譛・fork 蜃ｺ譚･窶披皮鴫蝨ｨ逧・shell 譏ｯ Java 萓ｧ讓｡諡溽噪縲りｦ∫悄霍大多莉､莉埼怙 guest 螟夊ｿ帷ｨ具ｼ・ork 螟榊宛 CPU 螳樔ｾ・+ `execve` 蜉霓ｽ guest ELF・会ｼ形usr/bin/ls` 荳・`usr/lib/libc++_shared.so` 荵溽ｼｺ・碁ぅ譏ｯ荳倶ｸ髦ｶ谿ｵ逧・ｺ九ょ嘗螟・`G:\data` 蛻ｰ `rootfs\data` 逧・junction 譏ｯ謇句ｷ･蟒ｺ逧・ｼ悟ｰ壽悴蜀呵ｿ帛・蟋句喧豬∫ｨ九・

## M3.17 閾ｪ遐疲婿豕穂ｽ鍋ｿｻ隸大勣・壻ｸ榊・菫ｮ dex2jar 逧・IR

Device Info・・26c44e9`・牙柱 Meshtastic・・508fa8d`・芽ｿ樒捩荳､霓ｮ驛ｽ蝨ｨ菫ｮ蜷御ｸ邀ｻ髣ｮ鬚假ｼ單ex2jar 謚・DEX 鄙ｻ謌仙ｮ・・蟾ｱ逧・ｸｭ髣ｴ陦ｨ遉ｺ蜀榊・蟄苓鰍遐・ｼ形new` 蜥梧桷騾蝎ｨ逧・・蟇ｹ縲∝ｮｽ邀ｻ蝙句ｱ驛ｨ讒ｽ縲～-` 陲ｫ謾ｹ蜷肴・ `_` 驛ｽ莨壼惠霑吩ｸ豁･荳｢菫｡諱ｯ・梧・莉ｬ蜿ｪ閭ｽ莠句錘莉主ｭ苓鰍遐∫懸蝗樊擂縲・eshtastic 逧・`CotXmlParser.parse` 譖ｴ譏ｯ隶ｩ dex2jar 逧・ｯ・ｭ伜勣蛻・・蜷・脂 1 GB 莉･荳奇ｼ・9e98f54` 蜈亥刈莠・潔譁ｹ豕慕噪 OOM 蜈懷ｺ包ｼ峨ゆｺ取弍謐｢霍ｯ郤ｿ・・*譁ｹ豕穂ｽ楢・蟾ｱ騾先擅鄙ｻ隸托ｼ慧ex2jar 蜿ｪ蜃ｺ邀ｻ鬪ｨ譫ｶ**・・5744aca`・慶onverter c66・峨・

### 1. DirectTranslator 逧・★豕・

- **荳荳ｪ DEX 蟇・ｭ伜勣謖臥ｱｻ蝙区究謌仙､壻ｸｪ JVM 螻驛ｨ**・・/F/J/D/L 蜷・ｸ荳ｪ・会ｼ檎ｱｻ蝙狗罰荳荳ｪ蟆冗噪謨ｰ謐ｮ豬∵耳譁ｭ蜀ｳ螳夲ｼ域自遐∵ｱゆｺ､・峨ゆｸ埼怙隕∝ワ dex2jar 驍｣譬ｷ蜈亥粋蟷ｶ蟇・ｭ伜勣蜀肴究縲・
- **譛ｪ蛻晏ｧ句喧蟇ｹ雎｡蜴滓ｷ謾ｾ蝨ｨ螻驛ｨ驥・*縲・VM 蜈∬ｮｸ `new` 逧・ｻ捺棡蟄倩ｿ帛ｱ驛ｨ・形invokespecial <init>` 莨壼・蟋句喧謇譛牙憶譛ｬ・梧園莉･蛻・・蜥梧桷騾蝎ｨ**螟ｩ辟ｶ驟榊ｯｹ**・悟燕髱｢蜃霓ｮ逧・・蟇ｹ陦･荳∝ｯｹ霑吩ｺ帶婿豕暮・荳榊・髴隕√・
- **蠑ょｸｸ闌・峩謖画欠莉､蛻・*・嗾ry 蝮鈴㈹豈乗擅蜿ｯ閭ｽ謚帛ｼょｸｸ逧・欠莉､蜊慕峡荳谿ｵ JVM 闌・峩・悟惠螳・ｬｬ荳谺｡蜀吝ｱ驛ｨ荵句燕扈捺據縲りｿ吝柱 ART 逧・ｯｭ荵我ｸ閾ｴ・亥､・炊蝎ｨ蜿ｪ蜷亥ｹｶ蜿ｯ謚帶欠莉､謇ｧ陦悟燕逧・憾諤・ｼ会ｼ帑ｸ崎ｿ呎ｷ蛛・Breezy 莨壽冠 23 荳ｪ `Method owner expected Class found Object`縲・
- **豢ｻ霍・ｧ蛻・梵 + 謖我ｽｿ逕ｨ谺｡謨ｰ驥肴賜螻驛ｨ郛門捷**・壼ｸｸ驥丞柱 move 蜿ｪ蜀吩ｹ句錘逵滉ｼ夊ｯｻ逧・ぅ遘咲ｱｻ蝙具ｼ悟､ｧ譁ｹ豕墓燕陬・ｾ嶺ｸ具ｼ窟SM 邂玲亥ｸｧ荵滉ｸ堺ｼ夊ｶ・`ComputeLimits`・亥錘螟・炊髦ｶ谿ｵ逧・ｸ企剞荵溷ｷｲ隹・ｫ假ｼ峨・
- **螟ｧ逧・`fill-array-data`** 逕ｨ Latin-1 蟄礼ｬｦ荳ｲ蟶ｸ驥丞・蝮怜ｭ假ｼ瑚ｿ占｡梧慮扈・`java.nio` 隗｣遐・ｼ碁∩蜈肴婿豕穂ｽ楢ｶ・64 KB縲・
- **謨ｰ扈・・邏邀ｻ蝙狗ｭ画耳譁ｭ謾ｶ謨帛錘謇榊ｮ・*・悟凄蛻・`Exif.toString` 霑咏ｱｻ譁ｹ豕穂ｼ壼惠荳ｭ騾疲潔 null 謨ｰ扈・蛾漠邀ｻ蝙九・

鄙ｻ隸台ｸ堺ｺ・噪譁ｹ豕包ｼ・invoke-custom`縲～const-method-handle` 遲会ｼ蛾蝗・dex2jar・嫖ex2jar 荵溷､ｱ雍･謌・OOM 逧・ｼ悟・謌先鴨 `RuntimeException("apk2win: ... was not converted")` 逧・｡ｩ譁ｹ豕包ｼ瑚御ｸ肴弍隶ｩ謨ｴ荳ｪ邀ｻ蜉霓ｽ螟ｱ雍･縲・

### 2. 扈捺棡

| | 逶ｴ謗･鄙ｻ隸・| 霓ｬ謐｢閠玲慮 |
|---|---|---|
| Breezy Weather | 61706/61706 譁ｹ豕・| 26 s 竊・13 s |
| Meshtastic | 95546/95546 譁ｹ豕・| 136 s 竊・60 s |

Meshtastic 莉・豐｡逕ｻ髱｢"蛻ｰ**鬥門ｸｧ 6.3 s**縲ょ・驥丞屓蠖呈裏騾蛹厄ｼ・0 荳ｪ ok 譬ｷ譛ｬ `diff 0%`・慧evcheck 莉肴弍鬚・悄螟ｱ雍･・・libpairipcore.so`・会ｼ径potris縲［esh 譏ｯ probe縲・

### 3. 鬘ｺ蟶ｦ菫ｮ逧・LibChecker 蝗槫ｽ・

`UnsafeGetRewriter` 蜴滓擂髱"`ldc "getUnsafe"` 邏ｧ謖ｨ逹蜿榊ｰ・ｰ・畑"譚･隶､ hiddenapibypass 逧・・豕包ｼ梧眠鄙ｻ隸大勣蜃ｺ逧・ｭ苓鰍遐・｡ｺ蠎丈ｸ榊酔蟆ｱ貍丈ｺ・ｼ・SecurityException: Unsafe`・峨ら鴫蝨ｨ謾ｹ謌撰ｼ壼宵隕∫ｱｻ逧・ｸｸ驥乗ｱ謠仙芦 `sun/misc/Unsafe`・悟ｰｱ謚雁・荳ｭ逧・`Class.getDeclaredMethod/getMethod/getDeclaredField/getField` 謾ｹ謌占ｰ・`UnsafeAccess` 逧・酔蜷埼撕諤∵婿豕包ｼ碁琉蛻ｰ `Unsafe` 逧・`getUnsafe`/`theUnsafe` 譌ｶ霑泌屓謌台ｻｬ逧・ｼ悟・菴呵ｽｬ扈・JDK縲・

### 4. 蠑蜈ｳ荳朱＠逡・

- `-Dapk2win.directTranslate=false` 騾蝗・dex2jar・嫣-Dapk2win.directDebug=true` 謇灘魂騾蝗樒噪譁ｹ豕募柱蜴溷屏・嫣-Dapk2win.directTrace=<邀ｻ->譁ｹ豕・` 謇灘魂騾先擅謖・ｻ､逧・耳譁ｭ迥ｶ諤√・
- dex2jar 荳鍋畑逧・ｿｮ陦･・・new` 驟榊ｯｹ縲∝ｮｽ讒ｽ謦ｭ遘阪～retargetSuperclassInits`・臥鴫蝨ｨ**霍ｳ霑・峩謗･鄙ｻ隸醍噪譁ｹ豕・*・悟宵菴懃畑莠朱蝗・dex2jar 逧・ぅ莠帙らｭ画峩螟壽ｷ譛ｬ鬪瑚ｯ∵ｲ｡譛蛾蝗槫錘・悟庄莉･謨ｴ菴灘唖謗峨・
- 邂｡逅・勣蜥悟ｿｫ謐ｷ譁ｹ蠑丞星蜉ｨ `run` 逕ｨ `-Xmx1024m`・亥合郤ｧ霓ｬ謐｢蝎ｨ蜷朱ｦ匁ｬ｡ `run` 莨夐㍾霓ｬ・峨・

## M3.18 蜷ｯ蜉ｨ蜑匁梵・壽慮髣ｴ蜥悟・蟄倩干蝨ｨ蜩ｪ

逕ｨ謌ｷ隗牙ｾ・螟ｪ驥・・悟・驥上よ焚蟄鈴・譏ｯ霑吝床譛ｺ蝎ｨ荳・`-Dapk2win.script=wait:N;quit` 霍大・譚･逧・`[apk2win] startup:` 陦鯉ｼ悟・蟄俶弍霓ｮ隸｢ `Get-Process java` 逧・ｳｰ蛟ｼ縲・

| 蠎皮畑 | 鬥門ｸｧ | 蠎皮畑 JVM 蟲ｰ蛟ｼ蟾･菴憺寔 |
|---|---|---|
| hello | 4.7 s | 336 MB |
| Editor | 4.8 s | 343 MB |
| Breezy Weather | 6.5 s | 440 MB |
| Meshtastic | 6.0 s | 446 MB |

蜷ｯ蜉ｨ蝎ｨ JVM 郤ｦ 45 MB縲ょ星蜉ｨ蜷守ｩｺ髣ｲ CPU 謗･霑・0・梧ｲ｡譛牙ｿ咏ｭ峨・

**Breezy 逧・慮髣ｴ郤ｿ**・哽VM 襍ｷ譚･ 0.3 s 竊・豐咏ｮｱ蟆ｱ扈ｪ郤ｦ 3.3 s 竊・`onCreate` 扈捺據郤ｦ 5.6 s 竊・鬥門ｸｧ郤ｦ 6.5 s縲ら畑 jstack 豈・200 ms 驥・ｷ荳谺｡・・FR 蝨ｨ霑咎㈹蜃荵朱㊦荳榊芦譬ｷ譛ｬ・壽慮髣ｴ驛ｽ蝨ｨ VM 蜀・Κ・梧鴬陦碁㊦譬ｷ蝎ｨ莨夊ｷｳ霑・`_thread_in_vm` 逧・ｺｿ遞具ｼ会ｼ梧ｲ咏ｮｱ髦ｶ谿ｵ逧・ｷ譛ｬ蜃荵朱・關ｽ蝨ｨ `SandboxClassLoader.loadClass 竊・maybeInstrumentClass 竊・getByteCode / getResource / defineClass`・壻ｻ・jar 隸ｻ蟄苓鰍縲∵衍襍・ｺ撰ｼ亥性逶ｮ蠖・URL 逧・枚莉ｶ蟄伜惠譽譟･・峨∝ｮ壻ｹ臥ｱｻ縲Ａ-Xlog:class+load` 扈溯ｮ｡・壼・郤ｦ 1.97 荳・ｸｪ邀ｻ・悟・荳ｭ 7559 荳ｪ逕ｱ豐咏ｮｱ `defineClass`・・*7265 荳ｪ譏ｯ invokedynamic 逕滓・逧・LambdaForm 髫占酪邀ｻ**・・obolectric 鬚・薯譯ｩ逧・android-all 驥梧ｯ丈ｸｪ蜿ｯ shadow 逧・ｰ・畑轤ｹ驛ｽ襍ｰ indy・会ｼ繰DK 閾ｪ霄ｫ 3084 荳ｪ・恵cprov 498 荳ｪ縲・

**隸戊ｿ・噪 JVM 蠑蜈ｳ**・・reezy・悟推霍台ｸ､谺｡・会ｼ・

| 蠑蜈ｳ | 鬥門ｸｧ | 扈楢ｮｺ |
|---|---|---|
| 譌 | 6.4窶・.6 s | 蝓ｺ郤ｿ |
| `-XX:-BytecodeVerificationRemote` | 5.9窶・.1 s | 逵・0.5 s・御ｽ・ｸ｢謗画｡鬪瑚ｿ吝ｱゆｿ晄侃・御ｸ榊ｼ |
| 髱呎・CDS・亥宵蜷ｫ JDK 荳主ｮｿ荳ｻ jar 逧・ｱｻ + 鬚・函謌千噪 LambdaForm holder・・| 6.0 s | 逵・0.3窶・.5 s・悟ｮ牙・・・4 MB |
| 蜉ｨ諤・CDS・・-XX:+AutoCreateSharedArchive`・悟性豐咏ｮｱ邀ｻ・・| 4.6 s・亥・莠ｫ蠖呈｡｣ 5.0 s・・| 逵・1.5窶・ s・・*菴・ｼ壼ｴｩ JVM** |

蜉ｨ諤・CDS 逧・ｴｩ貅・ｼ夂畑 hello 蠖慕噪蠖呈｡｣霍・Termux・形android.widget.Scroller` 莉主ｽ呈｡｣蜉霓ｽ・悟ｮ・噪 `new Scroller$ViscousFluidInterpolator`・・ello 豐｡逕ｨ蛻ｰ縲∵悴蠖呈｡｣・牙惠隗｣譫先慮 `EXCEPTION_ACCESS_VIOLATION`・・jvm.dll+0x146fe0`・瑚ｯｻ `0x6c`・峨ら畑 Termux 閾ｪ蟾ｱ蠖慕噪蠖呈｡｣蛻呎ｭ｣蟶ｸ・・.3 竊・4.0 s・会ｼ梧園莉･髣ｮ鬚俶弍**蠖呈｡｣驥檎噪閾ｪ螳壻ｹ牙刈霓ｽ蝎ｨ邀ｻ蜴ｻ隗｣譫蝉ｸ荳ｪ荳榊惠蠖呈｡｣驥檎噪邀ｻ**窶披比ｻｻ菴募ｺ皮畑襍ｰ蛻ｰ蠖募宛譌ｶ豐｡襍ｰ霑・噪霍ｯ蠕・・蜿ｯ閭ｽ隗ｦ蜿代・DK 21.0.13・梧悽譛ｺ豐｡譛牙悪逧・JDK 蜿ｯ蟇ｹ豈斐るｦ匁ｬ｡蠖募宛驍｣荳霍台ｹ溷ｾ域・・育ｺｦ 15窶・0 s・峨・

謇莉･ `-Dapk2win.cds=true` 蜿ｪ菴應ｸｺ螳樣ｪ悟ｼ蜈ｳ菫晉蕗・亥・莠ｫ蠖呈｡｣ `.cache/cds/host.jsa`・会ｼ碁ｻ倩ｮ､蜈ｳ縲ゆｸｺ莠・ｮｩ謇譛牙ｺ皮畑閭ｽ蜈ｱ逕ｨ荳荳ｪ蠖呈｡｣・形test_config.properties` 荳榊・謾ｾ蛻ｰ螳ｿ荳ｻ邀ｻ霍ｯ蠕・ｸ奇ｼ啻Apk2winRunner.getBuildSystemApiProperties()` 逶ｴ謗･莉・`-Dapk2win.configDir` 隸ｻ縲・

**蠕荳句㍼驥咲噪譁ｹ蜷・*・域潔謾ｶ逶・鬟朱勦謗貞ｺ擾ｼ会ｼ・

1. 髱呎・CDS 鮟倩ｮ､蠑・壼ｮ牙・縲∫怐郤ｦ 0.4 s・碁怙隕∽ｸ荳ｪ逕滓・豁･鬪､・亥ｽ・classlist 竊・`-Xshare:dump`・会ｼ悟庄莉･蝨ｨ螳芽｣・慮謌夜ｦ匁ｬ｡蜷ｯ蜉ｨ蜷主床蛛壹・
2. 蜃丞ｰ・indy・啌obolectric 逧・｢・薯譯ｩ jar 譏ｯ `-i7`・・nvokedynamic・臥沿譛ｬ・・000 螟壻ｸｪ LambdaForm 譏ｯ螳・噪莉｣莉ｷ縲り凶譛蛾撼 indy 逧・薯譯ｩ譁ｹ蠑乗・閾ｪ蟾ｱ遖ｻ郤ｿ謠呈｡ｩ・悟庄閭ｽ逵∵脂荳螟ｧ蝮玲ｲ咏ｮｱ譌ｶ髣ｴ蜥悟・遨ｺ髣ｴ縲・
3. 蜿ｪ蜉霓ｽ逕ｨ蠕怜芦逧・ｸ懆･ｿ・喘cprov・・98 邀ｻ・峨…onscrypt縲゛Unit 螟門｣ｳ驛ｽ蝨ｨ蜷ｯ蜉ｨ霍ｯ蠕・ｸ奇ｼ悟庄謖蛾怙蟒ｶ霑溘・
4. 隗｣蜀ｳ蜉ｨ諤・CDS 逧・ｴｩ貅・ｼ域困 JDK 迚域悽鬪瑚ｯ・ｼ梧・菫晁ｯ∝ｽ募宛譌ｶ謚顔嶌蜈ｳ譯・楔邀ｻ蜈ｨ驛ｨ蜉霓ｽ・牙錘蜀崎・剔鮟倩ｮ､蠑縲・

### 荳肴薯譯ｩ陦御ｸ崎｡鯉ｼ壽薯譯ｩ逕ｨ驥冗ｻ溯ｮ｡・・tools/ShadowScan.java`・・

螳悟・荳肴薯譯ｩ荳崎｡鯉ｼ壽｡・楔驥檎噪 native 譁ｹ豕輔《ystem_server 驥檎噪譛榊苅縲∫｡ｬ莉ｶ蛻晏ｧ句喧驛ｽ髱 shadow 鬘ｶ譖ｿ縲ゆｽ・Robolectric 逧・｢・薯譯ｩ jar 譏ｯ**蜈ｨ驥・*諡ｦ謌ｪ・檎ｻ溯ｮ｡・・DK 35・会ｼ・

| 鬘ｹ | 謨ｰ驥・|
|---|---|
| android-all 邀ｻ / 譁ｹ豕・| 53162 / 876324 |
| 陲ｫ謾ｹ謌・indy 蛻・ｴｾ譯ｩ逧・婿豕包ｼ亥次菴捺隼蜷・`$$robo$$窶ｦ`・・| 郤ｦ 32 荳・ｼ・86184 荳ｪ蜴滉ｽ難ｼ・|
| indy 隹・畑轤ｹ | 330245・壽婿豕募・豢ｾ 243477縲・撕諤・38070縲∵桷騾/`__robo_data__` 蛻晏ｧ句喧 32449縲∵協謌ｪ蝎ｨ・・ntrinsic・・894・悟・菴呎弍譎ｮ騾・lambda/蟄礼ｬｦ荳ｲ諡ｼ謗･ |
| 蟶ｦ `__robo_data__`・域ｯ丈ｸｪ蟇ｹ雎｡謖ゆｸ荳ｪ shadow 螳樔ｾ狗噪讒ｽ・臥噪邀ｻ | 32449 |
| SDK 35 逕滓譜逧・shadow・亥性 apk2win 閾ｪ蟾ｱ逧・3 荳ｪ・・| 603 荳ｪ・瑚誠蝨ｨ **536 荳ｪ邀ｻ**荳・|
| `@Implementation` 譁ｹ豕・| **3767** |

荵溷ｰｱ譏ｯ隸ｴ・・*郤ｦ 99% 逧・・豢ｾ譯ｩ譟･螳・shadow 蜿醍鴫豐｡譛会ｼ悟・隹・屓蜴滓婿豕・*・幄ｿ占｡梧慮驍｣ 7000 螟壻ｸｪ LambdaForm 蟆ｱ譏ｯ霑吩ｺ帶｡ｩ體ｾ謗･譌ｶ逕滓・逧・ょ宵諡ｦ謌ｪ譛・shadow 逧・婿豕輔∝ｹｶ荳皮ｦｻ郤ｿ逶ｴ謗･扈大ｮ夲ｼ・invokestatic` 蛻ｰ shadow 螳樒鴫・牙ｰｱ閭ｽ逵∵脂扈晏､ｧ驛ｨ蛻・・

遖ｻ郤ｿ扈大ｮ夊ｦ∝､・炊逧・音谿頑ュ蜀ｵ・・

- **shadowPicker・・06 荳ｪ**・悟・荵主・譏ｯ蝗ｾ蠖｢・・egacy / native 荳､螂暦ｼ峨～Looper`/`MessageQueue`/`SystemClock`・・egacy / paused・峨～AssetManager`・井ｺ瑚ｿ帛宛 / 譌ｧ迚茨ｼ峨ヾQLite縲よ・莉ｬ逧・ｿ占｡梧ｨ｡蠑乗弍蝗ｺ螳夂噪・檎ｦｻ郤ｿ譌ｶ謖牙ｽ灘燕驟咲ｽｮ騾牙ｮ壼叉蜿ｯ縲・
- **shadow 邀ｻ扈ｧ謇ｿ蜿ｦ荳荳ｪ shadow・・10 荳ｪ**・檎ｻ大ｮ壽慮隕∵ｲｿ shadow 逧・宛邀ｻ體ｾ謇ｾ螳樒鴫縲・
- **`__constructor__` 螳樒鴫 48 荳ｪ縲～__staticInitializer__` 螳樒鴫 17 荳ｪ**・壽桷騾蝎ｨ蜥碁撕諤∝・蟋句喧荵溯ｦ∬・陲ｫ譖ｿ謐｢縲・
- **譛牙ｮ樔ｾ狗憾諤∫噪 shadow 244 荳ｪ縲～@RealObject` 251 荳ｪ**・夊ｿ吩ｺ帷ｱｻ蜿雁・蟄千ｱｻ逧・ｯｹ雎｡莉埼怙隕∵撃 shadow 螳樔ｾ具ｼ帛・菴・3 荳・､壻ｸｪ邀ｻ逧・`__robo_data__` 蛻晏ｧ句喧蜿ｯ莉･蜴ｻ謗峨・
- `@Resetter` 198 荳ｪ・壽ｵ玖ｯ穂ｹ矩龍驥咲ｽｮ逕ｨ・梧・莉ｬ荳埼㍾鄂ｮ・悟庄蠢ｽ逡･縲・
- `looseSignatures`縲～callThroughByDefault=false`縲～inheritImplementationMethods`・售DK 35 荳矩・譏ｯ 0縲・
- 1894 荳ｪ諡ｦ謌ｪ蝎ｨ隹・畑轤ｹ・・System.nanoTime` 遲画困謌占劒諡滓慮髓滉ｹ狗ｱｻ・芽ｦ∽ｿ晉蕗・御ｽ・酔譬ｷ蜿ｯ莉･遖ｻ郤ｿ謾ｹ謌千峩謗･隹・畑縲・
- `reflector` 逧・`@Direct` 隹・畑謖・`$$robo$$` 蜷榊ｭ玲伽蜴滉ｽ難ｼ梧園莉･陲ｫ shadow 逧・婿豕戊ｦ∽ｿ晄戟邇ｰ蝨ｨ逧・隼蜷肴婿蠑上・

### 邊ｾ邂譯・楔・・LeanFramework`・会ｼ壼宵隶ｩ譛・shadow 逧・婿豕戊ｵｰ Robolectric 蛻・ｴｾ

萓晄紺荳企擇逧・ｻ溯ｮ｡蛛夂噪隨ｬ荳豁･縲ＡInvokeDynamicSupport.bootstrap/bootstrapStatic` 逧・ｼ募ｯｼ蜿よ焚蟆ｱ譏ｯ `(MethodHandle original, int isNative)`・嫣ShadowWrangler.findShadowMethodHandle` 蜿ｪ譟･**螳壻ｹ臥ｱｻ逧・ｲｾ遑ｮ shadow**・亥・豐ｿ shadow 閾ｪ蟾ｱ逧・宛邀ｻ體ｾ謇ｾ・会ｼ梧伽荳榊芦荳秘撼 native 蟆ｱ扈大ｮ・`original`縲よ園莉･謚願ｿ咏ｱｻ隹・畑轤ｹ逶ｴ謗･謾ｹ謌・`invokespecial/invokestatic original` 荳手ｿ占｡梧慮陦御ｸｺ遲我ｻｷ縲・

菫晏ｮ郁ｧ・・・嗜ative・・lags = 1・我ｸ蠕倶ｿ晉蕗・帶婿豕募錐荳手ｯ･邀ｻ**莉ｻ荳** shadow・域園譛・picker 蛟咎峨∵園譛・SDK 闌・峩縲∵ｲｿ shadow 辷ｶ邀ｻ體ｾ・臥噪 `@Implementation`/`@Filter` 譁ｹ豕募錐逶ｸ蜷檎噪菫晉蕗・亥宵豈泌錐蟄暦ｼ御ｸ肴ｯ皮ｭｾ蜷搾ｼ峨ょ嘗螟・`$$robo$init` 驥檎噪 `bootstrapInit`・夂ｱｻ蜿雁・譯・楔辷ｶ邀ｻ體ｾ荳企・豐｡譛・shadow 譌ｶ・軍obolectric 蟄倡噪譏ｯ `ShadowWrangler.NO_SHADOW` 霑吩ｸｪ豐｡莠ｺ豈碑ｾ・噪蜩ｨ蜈ｵ・梧隼謌仙ｭ・`null`縲る撕諤∝・蟋句喧襍ｰ逧・弍譎ｮ騾夊ｰ・畑 `RobolectricInternals.classInitializing`・梧協謌ｪ蝎ｨ・・bootstrapIntrinsic`・我ｸ榊勘縲・

扈捺棡・・72767 荳ｪ隹・畑轤ｹ謾ｹ逶ｴ謗･隹・畑・御ｿ晉蕗 8780 荳ｪ・・143 譛・shadow縲・637 native・会ｼ・8496 荳ｪ邀ｻ蜴ｻ謗・shadow 蛻帛ｻｺ縲・953 荳ｪ菫晉蕗縲ら函謌千ｺｦ 30 遘抵ｼ梧叛蝨ｨ `.cache/lean/`・・stamp.txt` 隶ｰ蠖慕沿譛ｬ縲∵ｺ・jar 荳取ｯ丈ｸｪ shadow jar 逧・､ｧ蟆丞柱譌ｶ髣ｴ・悟序莠・ｰｱ驥榊ｻｺ・帶怙蛻晏宵隶ｰ jar 蜷搾ｼ梧眠蠅樒噪 shadow 荳堺ｼ夊ｧｦ蜿鷹㍾蟒ｺ・勲3.19 菫ｮ謗会ｼ峨・

| | 鬥門ｸｧ・育ｬｬ莠梧ｬ｡襍ｷ・・| 蜉霓ｽ邀ｻ謨ｰ | LambdaForm |
|---|---|---|---|
| hello 蜴溽沿 竊・邊ｾ邂 | 4.7 竊・3.9 s | | |
| Breezy 蜴溽沿 竊・邊ｾ邂 | 6.5 竊・5.4 s | 19.7k 竊・15.5k | 7265 竊・3075 |

蜴ｻ謗・shadow 蛻帛ｻｺ蟇ｹ LambdaForm 謨ｰ蜃荵取ｲ｡蠖ｱ蜩搾ｼ・094 竊・3075・会ｼ悟黄荳狗噪荳ｻ隕∵擂閾ｪ菫晉蕗逧・shadow/native 隹・畑轤ｹ蜥悟ｺ皮畑閾ｪ蟾ｱ逧・lambda縲ゆｸ倶ｸ豁･蜿ｯ莉･謚贋ｿ晉蕗逧・shadow 隹・畑轤ｹ荵溽ｦｻ郤ｿ逶ｴ謗･扈大ｮ壼芦 shadow 譁ｹ豕包ｼ郁ｦ∝､・炊 picker縲～__constructor__`縲～@RealObject` 豕ｨ蜈･・会ｼ梧・謚・native 隹・畑轤ｹ扈大ｮ壼芦 Robolectric 逧・native 螳樒鴫縲・

## M3.19 Breezy 逧・㍾蟒ｺ蠕ｪ邇ｯ荳取揀髯占ｯｷ豎・

逕ｨ謌ｷ蝨ｨ Breezy 驥瑚ｮｾ莠・潔蝨ｰ轤ｹ譏ｼ螟懷・謐｢豺ｱ濶ｲ讓｡蠑丈ｹ句錘・梧ｯ乗ｬ｡蜷ｯ蜉ｨ驛ｽ蝨ｨ `ActivityController.recreate` 驥・NPE・亥・謗臥ｲｾ邂譯・楔荵滉ｸ譬ｷ・峨・

- 襍ｷ蝗・啻HomeFragment` 蝨ｨ `onStart` 驥檎ｻ・AppCompat 隶ｾ譛ｬ蝨ｰ螟憺龍讓｡蠑擾ｼ窟ppCompat 蟇ｹ蜷御ｸ荳ｪ Activity 隹・ｺ・*荳､谺｡** `recreate()`縲３obolectric 逧・`ShadowActivity.recreate` 豈乗ｬ｡驛ｽ蠕荳ｻ looper 謚穂ｸ荳ｪ `controller.recreate()`・檎ｬｬ莠御ｸｪ謚雁・驥榊ｻｺ螂ｽ逧・眠 Activity 蜿磯㍾蟒ｺ荳驕搾ｼ幄御ｸ疲弍蝨ｨ `setup()` 逧・`visible()` idle 驥悟ｵ悟･玲鴬陦後・
- 蜊ｳ菴ｿ蜿ｪ謇ｧ陦御ｸ谺｡縲∵叛蛻ｰ鬘ｶ螻ゑｼ啻controller.recreate()` 蝨ｨ `visible()` 荵句錘鬩ｬ荳・`windowFocusChanged()`・瑚ｦ∵眠遯怜哨逧・`ViewRootImpl`・帶・莉ｬ逧・vsync 譏ｯ證ょ●逧・ｼ・AppStorage.setUpFrameClock`・悟ｸｧ蝗櫁ｰ・耳霑・16 ms・会ｼ景dle 荳肴耳霑帶慮髓滂ｼ檎ｬｬ荳谺｡ traversal 荳榊書逕滂ｼ形requireNonNull` 螟ｱ雍･縲・
- 菫ｮ豕・`ShadowActivityRecreate`・育ｻｧ謇ｿ `ShadowActivity`・会ｼ啻recreate()` 蜿ｪ隶ｰ荳荳ｪ隸ｷ豎ゑｼ亥酔荳螳樔ｾ句､壽ｬ｡隹・畑蜷亥ｹｶ・御ｸ守悄譛ｺ荳閾ｴ・会ｼ嫣ActivityStack.update()` 豈丞ｸｧ蝨ｨ鬘ｶ螻よ鴬陦碁㍾蟒ｺ・幃㍾蟒ｺ譛滄龍 shadow `Activity.makeVisible()`・檎ｪ怜哨荳蜉荳雁ｰｱ逶ｴ謗･隹・`ViewRootImpl.doTraversal()`縲ょ次譁ｹ豕慕畑閾ｪ螳壻ｹ・`@ForType(Activity.class)` + `@Direct` 隹・ｼ・obolectric 逧・`ActivityReflector.makeVisible` 荳肴弍 `@Direct`・御ｼ夐貞ｽ抵ｼ峨・
- 霑占｡梧慮譚・剞隸ｷ豎ゑｼ・android.content.pm.action.REQUEST_PERMISSIONS`・我ｻ･蜑崎｢ｫ蠖捺・螟夜Κ intent 荳｢謗会ｼ悟ｺ皮畑荳逶ｴ遲臥ｻ捺棡・育畑謌ｷ逵句芦窶憺ｻ大ｱ鞘晢ｼ峨ら鴫蝨ｨ謖・`checkSelfPermission` 逧・ｻ捺棡遶句叉蝗槫､搾ｼ檎嶌蠖謎ｺ守畑謌ｷ諡堤ｻ晢ｼ帛ｮ芽｣・慮蟾ｲ謗井ｺ育噪辣ｧ蟶ｸ謗井ｺ医・
- `Home.frameworkDeps()` 逧・圧謾ｹ荳ｺ隶ｰ蠖墓ｯ丈ｸｪ shadow jar 逧・､ｧ蟆丞柱譌ｶ髣ｴ・壽眠蜉逧・`makeVisible` shadow 隕∵ｱらｲｾ邂譯・楔菫晉蕗霑吩ｸｪ隹・畑轤ｹ縲ゆｻ｣莉ｷ譏ｯ豈乗ｬ｡驥肴眠譫・ｻｺ apk2win 蜷朱ｦ匁ｬ｡蜷ｯ蜉ｨ隕∝､夂ｺｦ 30 遘帝㍾蟒ｺ `.cache/lean`縲・

### 蝗槫ｽ呈隼蝨ｨ蟷ｲ蜃謨ｰ謐ｮ荳願ｷ・

逕ｨ謌ｷ閾ｪ蟾ｱ逕ｨ霑・Breezy縲．evInfo 荵句錘・悟屓蠖呈滑螳・ｻｬ謚･謌・FAIL・域穐蝗ｾ 99.8%縲・6% 荳榊酔・会ｼ悟・螳槫宵譏ｯ謨ｰ謐ｮ蜿倅ｺ・Ａtools\regress.ps1` 邇ｰ蝨ｨ蝨ｨ豈丈ｸｪ譬ｷ譛ｬ霑占｡悟燕謚雁ｮ・惠 rootfs 驥檎噪謨ｰ謐ｮ・・data/user/0/<pkg>`縲～data/user_de/0/<pkg>`縲～storage/emulated/0/Android/data/<pkg>`・画隼蜷肴謙蛻ｰ `.cache\regress\stash`・瑚ｷ大ｮ梧謙蝗橸ｼ亥酔逶俶隼蜷搾ｼ檎椪髣ｴ螳梧・・会ｼ幄ｿ占｡檎蕗荳狗噪謨ｰ謐ｮ荵滓隼蜷肴謙襍ｰ・檎ｻ捺據譌ｶ蟆ｽ蜉帛唖髯､縲り・譛ｬ荳ｭ騾碑｢ｫ譚譌ｶ謨ｰ謐ｮ逡吝惠 stash・御ｸ区ｬ｡霑占｡悟ｼ螟ｴ蜈郁ｿ伜次縲・

荳､荳ｪ譬ｷ譛ｬ逧・ｦ匁ｬ｡霑占｡御ｸ肴弍謌台ｻｬ隕∵ｵ狗噪・啜ermux 鬥匁ｬ｡隕∬｣・bootstrap・井ｻ朱峺陬・ｿ倅ｸ肴髪謖・ｼ悟渕郤ｿ髱逧・弍謇句ｷ･謾ｾ霑帛悉逧・`usr`・会ｼ熊-Droid 鬥匁ｬ｡隕∬＃鄂第級霓ｯ莉ｶ蠎難ｼ域穐蝗ｾ蜿門・莠守ｽ鷹滂ｼ峨Ａapps.csv` 譁ｰ蠅・`Data` 蛻暦ｼ瑚ｿ吩ｸ､荳ｪ譬・`seed`・壻ｻ・`.cache\regress\seed\<pkg>` 逧・崋螳壼憶譛ｬ襍ｷ豁･・悟憶譛ｬ蝨ｨ隨ｬ荳谺｡霑占｡梧慮莉主ｽ捺慮逧・焚謐ｮ螟榊宛・・-Droid 郤ｦ 181 MB・会ｼ瑚ｦ・㍾蜿門ｰｱ蛻謗蛾ぅ荳ｪ逶ｮ蠖輔・nstallerX 逧・渕郤ｿ謐｢謌宣ｦ匁ｬ｡蜷ｯ蜉ｨ逧・畑謌ｷ蜊剰ｮｮ蠑ｹ遯励・

## M3.20 蜷ｯ蜉ｨ蝎ｨ莠､謗･蜷朱蜃ｺ

霑占｡御ｸｭ逧・ｺ皮畑蜴滓擂譏ｯ荳､荳ｪ JVM・壼星蜉ｨ蝎ｨ・育ｺｦ 46 MB・牙宵譏ｯ蝨ｨ遲牙ｺ皮畑霑帷ｨ矩蜃ｺ・碁｡ｺ蟶ｦ謚願ｾ灘・謚・芦謗ｧ蛻ｶ蜿ｰ蜥梧律蠢励∵怙蜷主査霓ｽ rootfs 逧・subst 逶倡ｬｦ縲ら鴫蝨ｨ豐｡譛画而蛻ｶ蜿ｰ・亥ｿｫ謐ｷ譁ｹ蠑剰ｷ醍噪譏ｯ javaw・画・蟶ｦ `-Dapk2win.detach=true`・育ｮ｡逅・勣・画慮・悟星蜉ｨ蝎ｨ蜷ｯ蜉ｨ蠎皮畑霑帷ｨ句錘蟆ｱ騾蜃ｺ・・

- 蠎皮畑霑帷ｨ狗噪霎灘・逶ｴ謗･霑ｽ蜉蛻ｰ `.cache/logs/<pkg>.log`・檎ｻ捺據蜑榊・荳陦・`[apk2win] exit code N`・檎ｮ｡逅・勣莉取律蠢鈴㈹隸ｻ騾蜃ｺ遐√・
- `data/system/apk2win-users` 驥檎噪逋ｻ隶ｰ謐｢謌仙ｺ皮畑霑帷ｨ狗噪 pid・・RootFs.handOver`・会ｼ帛ｺ皮畑霑帷ｨ矩蜃ｺ譌ｶ逕ｱ蜈ｳ髣ｭ髓ｩ蟄・`RootFs.releaseFromHost` 豕ｨ髞・梧怙蜷惹ｸ荳ｪ逕ｨ謌ｷ謇ｧ陦・`subst X: /D`縲ょｮ樊ｵ玖ｿ帷ｨ句ｽ灘燕逶ｮ蠖募惠隸･逶倅ｸ贋ｹ溯・蜊ｸ霓ｽ・・subst` 莉・`%SystemRoot%` 蜷ｯ蜉ｨ・峨り｢ｫ蠑ｺ譚譌ｶ逶倡ｬｦ莨夂蕗逹・御ｸ区ｬ｡蜷ｯ蜉ｨ螟咲畑・悟柱莉･蜑榊星蜉ｨ蝎ｨ陲ｫ譚荳譬ｷ縲・
- 邂｡逅・勣莉主星蜉ｨ蝎ｨ霎灘・逧・`[apk2win] app process <pid>` 諡ｿ蛻ｰ蠎皮畑霑帷ｨ句唱譟・ｼ檎畑螳・愛譁ｭ霑占｡檎憾諤√・
- 莉守ｻ育ｫｯ `apk2win.ps1 run` 蜷ｯ蜉ｨ譌ｶ陦御ｸｺ荳榊序・亥屓蠖偵∬ｮ｡譌ｶ閼壽悽萓晁ｵ冶ｾ灘・蜥碁蜃ｺ遐・ｼ峨・

## M3.21 蟇ｼ闊ｪ譬擾ｼ郁ｿ泌屓 / 荳ｻ鬘ｵ / 譛霑台ｻｻ蜉｡・・

遯怜哨蠎暮Κ蜉莠・ｸ譚｡ 40 dp 逧・ｻ題牡蟇ｼ闊ｪ譬擾ｼ・ScreenWindow.navigationBar`・会ｼ御ｸ崎ｮ｡蜈･ Android 螻丞ｹ募ｰｺ蟇ｸ縲・

- 笳・霑泌屓・壻ｸ・Esc 逶ｸ蜷鯉ｼ瑚ｵｰ `KEYCODE_BACK`縲・
- 笳・荳ｻ鬘ｵ・壽怙蟆丞喧遯怜哨縲ＡAppHost` 蜿醍鴫遯怜哨譛蟆丞喧蟆ｱ `ActivityStack.moveToBackground()`・磯｡ｶ螻・Activity pause + stop・会ｼ瑚ｿ伜次譌ｶ `moveToForeground()`・・estart + resume・碁・鄂ｮ霑・悄蛻呵｡･蜿托ｼ会ｼ帛錘蜿ｰ譛滄龍 looper 辣ｧ霍代∽ｸ肴ｸｲ譟薙ら畑謌ｷ轤ｹ譬・｢俶乗怙蟆丞喧荵滓弍蜷御ｸ譚｡霍ｯ縲・
- 笆｡ 譛霑台ｻｻ蜉｡・壽遠蠑 apk2win 邂｡逅・勣縲ょｿ・｡ｻ扈・PowerShell `Start-Process`・・hellExecute・牙星蜉ｨ・哽ava 蝨ｨ Windows 荳雁・蟒ｺ蟄占ｿ帷ｨ区ｻ譏ｯ扈ｧ謇ｿ蜿･譟・ｼ檎ｮ｡逅・勣莨壽響逹謗ｧ蛻ｶ蜿ｰ蜷ｯ蜉ｨ蝎ｨ蝨ｨ遲臥噪霎灘・邂｡驕難ｼ形apk2win.ps1 run` 荳逶ｴ荳崎ｿ泌屓縲る｡ｺ蟶ｦ隶ｩ謗ｧ蛻ｶ蜿ｰ蜷ｯ蜉ｨ蝎ｨ蝨ｨ蠎皮畑霑帷ｨ矩蜃ｺ蜷取怙螟壼・遲・1 遘呈割霎灘・・御ｸ榊・遲臥ｮ｡驕灘・髣ｭ縲・
- 閾ｪ蜉ｨ蛹冶・譛ｬ譁ｰ蠅・`nav:back|home|recents|restore` 蜥・`uishot:FILE`・域紛荳ｪ遯怜哨蜀・ｮｹ・悟性蟇ｼ闊ｪ譬擾ｼ峨・
- `-Dapk2win.navBar=false` 髫占酪蟇ｼ闊ｪ譬上・

## M3.22 螟壼ｼ螟ｱ雍･縲∫ｮ｡逅・勣蝗ｾ譬・

- 逕ｨ謌ｷ蜿埼ｦ・蜿ｪ閭ｽ蜷梧慮蠑荳荳ｪ蠎皮畑"縲ょ次蝗・夂ｲｾ邂譯・楔 jar 蜴溷慍驥榊ｻｺ・梧ｭ｣蝨ｨ霑占｡檎噪蠎皮畑蠑逹譌ｧ jar・係indows 荳崎ｮｩ譖ｿ謐｢・悟錘扈ｭ豈丈ｸｪ蜷ｯ蜉ｨ驛ｽ蝨ｨ `Home.frameworkDeps` 謚･"譁・ｻｶ陲ｫ蜿ｦ荳霑帷ｨ倶ｽｿ逕ｨ"・悟星蜉ｨ蝎ｨ騾蜃ｺ遐・1・育ｮ｡逅・勣譏ｾ遉ｺ"蠑ょｸｸ騾蜃ｺ・井ｻ｣遐・1・・・悟ｺ皮畑譌･蠢鈴㈹莉荵磯・豐｡譛会ｼ峨ょ宵蝨ｨ apk2win 驥肴眠譫・ｻｺ蜷弱∵怏蠎皮畑蠑逹譌ｶ蜃ｺ邇ｰ縲ら鴫蝨ｨ豈丈ｸｪ迚域悽謾ｾ蝨ｨ `.cache/lean/<謌ｳ逧・SHA-256 蜑・12 菴・/`・悟ｻｺ螳悟錘蟆ｽ蜉帛唖髯､蜈ｶ螳・沿譛ｬ・郁｢ｫ蜊逕ｨ逧・蕗蛻ｰ荳区ｬ｡・峨ょｮ樊ｵ・DevInfo 蠑逹譌ｧ jar 譌ｶ蜈ｶ螳・ｺ皮畑辣ｧ蟶ｸ蜷ｯ蜉ｨ・窪ditor縲。reezy縲．evInfo 荳牙ｼ豁｣蟶ｸ縲・
- 邂｡逅・勣蝗ｾ譬・ｼ壼ｮ芽｣・慮蜿ｪ閭ｽ隗｣蜃ｺ PNG/JPEG 菴榊崟蜥御ｽ榊崟扈・・逧・・騾ょｺ泌崟譬・ｼ係ebP縲∫泙驥丞崟譬・仞遉ｺ蟄玲ｯ榊頃菴阪ら鴫蝨ｨ蠎皮畑鬥門ｸｧ蜷守罰蠎皮畑閾ｪ蟾ｱ逕ｨ譯・楔逕ｻ荳驕榊崟譬・ｼ・runtime.AppIcon`・形PackageManager.getApplicationIcon` 竊・192 px PNG・会ｼ御ｻ・惠 `icon.png` 荳榊ｭ伜惠譌ｶ・妝reezy縲、potris縲｀eshtastic 蟾ｲ陦･荳翫よｲ｡隶ｾ蝗ｾ譬・噪・井ｸ､荳ｪ Hello 遉ｺ萓具ｼ我ｻ肴弍蟄玲ｯ阪・
- 邂｡逅・勣・壻ｺ､謗･蜷守憾諤∵乗仞遉ｺ"蟾ｲ蜷ｯ蜉ｨ"・悟悉謗芽ｿ・慮逧・鬥匁ｬ｡蜷ｯ蜉ｨ郤ｦ 15 遘・・帷ｪ怜哨 800ﾃ・60縲∵ｼ蟄・136 鬮假ｼ御ｸ､陦悟錐蟄怜柱隨ｬ荳芽｡碁・閭ｽ譏ｾ遉ｺ・帛ｺ皮畑騾蜃ｺ譌ｶ荳｢謗牙崟譬・ｼ灘ｭ假ｼ梧眠逕ｻ逧・崟譬・ｫ句綾蜿ｯ隗√・


## M3.23 R8 蜀・＃譫・蝎ｨ・啻new X` + 逾門・ `<init>`・・onverter c67・・

Breezy 隶ｾ鄂ｮ鬘ｵ荳蠑蟆ｱ蟠ｩ・啻ClassCastException: androidx.collection.x0 cannot be cast to String`・・v3.v.g`・君avGraph 譫・ｻｺ譌ｶ隸ｻ `NavDestinationImpl.route`・峨・

- R8 謚雁､壻ｸｪ邀ｻ讓ｪ蜷大粋蟷ｶ謌・`androidx.compose.ui.node.o3`・亥ｭ玲ｮｵ蜈ｨ譏ｯ `Object`・会ｼ形NavDestination` 逧・桷騾驥檎峩謗･ `new-instance o3` + `invoke-direct Object.<init>()`・悟・閾ｪ蟾ｱ騾蝉ｸｪ蝪ｫ蟄玲ｮｵ・形route`・・o3.e`・臥蕗遨ｺ縲・RT 謗･蜿苓ｿ咏ｧ榊・豕輔・
- 鄙ｻ隸大勣謖・d8 蜷亥ｹｶ遨ｺ譫・體ｾ"螟・炊・梧滑隹・畑謾ｹ謌・`o3.<init>()V`縲ょ庄 o3 譛ｬ譚･蟆ｱ譛我ｸ荳ｪ蜷檎ｭｾ蜷咲噪譫・蝎ｨ・・ompose 驍｣荳莉ｽ・会ｼ悟ｮ・滑 `e` 蝪ｫ謌千ｩｺ逧・`x0`・御ｺ取弍 route 蜿俶・莠・map縲・
- 菫ｮ豕包ｼ・DirectTranslator.invoke`・会ｼ啻new X` 蜷手ｰ・畑逧・弍逾門・逧・`<init>(D)`・御ｸ・X 閾ｪ蟾ｱ蝨ｨ DEX 驥悟ｷｲ螢ｰ譏・`<init>(D)` 譌ｶ・梧隼隹・`X.<init>(D, Void)` 蟷ｶ莨 null縲ＡDexConverter` 逧・桷騾蝎ｨ陦･蜈ｨ邇ｯ闃りｯ・悪扈灘ｰｾ逧・`Ljava/lang/Void;` 譬・ｮｰ・檎函謌仙宵霓ｬ蜿大芦逶ｴ謗･辷ｶ邀ｻ `<init>(D)` 逧・粋謌先桷騾蝎ｨ・育宛邀ｻ郛ｺ逧・ｯ晉・譌ｧ豐ｿ體ｾ陦･・峨９ 豐｡譛牙酔遲ｾ蜷肴桷騾蝎ｨ譌ｶ陦御ｸｺ荳榊序縲・
- 蜿ｪ謾ｹ莠・峩隸題ｷｯ蠕・ｼ嫖ex2jar 蝗樣霍ｯ蠕・ｼ・retargetSuperclassInits`・芽ｿ俶弍譌ｧ騾ｻ霎代・

## M3.24 譌ｧ蠑・View 蜉ｨ逕ｻ蜊｡蝨ｨ隨ｬ荳蟶ｧ・・reezy 鮟大ｱ擾ｼ・

Breezy・壻ｾｧ譬乗遠蠑菴咲ｽｮ蛻苓｡ｨ・檎せ"蠖灘燕菴咲ｽｮ"霑泌屓鬥夜｡ｵ・梧紛螻城ｻ代りｧ・崟譬第ｭ｣蟶ｸ・御ｽ・ｦ夜｡ｵ fragment 逧・ｹ `CoordinatorLayout` 謖ら捩荳荳ｪ `TranslateAnimation`・悟ｼ蟋区慮髣ｴ譏ｯ 0・梧ｰｸ霑應ｸ咲ｻ捺據・悟・螳ｹ荳逶ｴ蝨ｨ螻丞ｹ募､厄ｼ悟宵蜑ｩ DecorView 逧・ｻ大ｺ輔・

- `android.view.animation.Animation`・・ragment 莠句苅逧・ｿ帛・蝨ｺ蜉ｨ逕ｻ・画潔 `View.getDrawingTime()` 謗ｨ霑幢ｼ御ｹ溷ｰｱ譏ｯ `AttachInfo.mDrawingTime`縲りｿ吩ｸｪ蛟ｼ逕ｱ ViewRootImpl 蝨ｨ螳・・蟾ｱ扈伜宛蜑崎ｮｾ鄂ｮ・形Renderer` 逶ｴ謗･隹・`decor.draw(canvas)`・悟ｮ・ｰｱ荳逶ｴ譏ｯ 0縲・
- 邇ｰ蝨ｨ `Renderer` 豈乗ｬ｡逕ｻ蝗ｾ螻ょ燕驛ｽ謚雁ｮ・ｮｾ謌・`SystemClock.uptimeMillis()`縲・
- 隹・ｯ戊ｾ・勧・夊・蜉ｨ蛹冶・譛ｬ逧・`dump` 莨夐｢晏､門・蜃ｺ alpha縲∽ｽ咲ｧｻ縲∫ｼｩ謾ｾ縲∬レ譎ｯ縲∬｣∝岡蜥梧撃逹逧・Animation・帶眠蠅・`hide:邀ｻ蜷港・梧滑霑吩ｸｪ邀ｻ逧・ｧ・崟蜈ｨ驛ｨ隶ｾ謌宣乗・・檎畑譚･謗呈衍譏ｯ隹∫判逧・・

## M3.25 PiliPlus 謗｢豬九∵｡・楔邀ｻ蝙句ｱらｺｧ縲∝次逕・abort・・onverter c68・・

- 譁ｰ蠅樊爾豬矩｡ｹ PiliPlus 2.2.1・・lutter・形com.example.piliplus`・峨・
- 隨ｬ荳蜈ｳ譏ｯ VerifyError・啻au.onMethodCall` 驥・`JSONException` 蜥・`NoSuchFieldException` 荳､荳ｪ catch 蛻・髪豎・粋・檎ｱｻ蝙句ｱらｺｧ蜿ｪ謾ｶ蠖穂ｺ・stub jar 逧・`android/`・梧ｱゆｸ榊・ `org/json/JSONException` 逧・宛邀ｻ・梧ｱ・粋扈捺棡謌蝉ｺ・Object縲ら鴫蝨ｨ stub 驥碁勁 `java/`縲～javax/` 螟夜・謾ｶ蠖包ｼ悟ｺ皮畑閾ｪ蟶ｦ逧・酔蜷咲ｱｻ莨伜・縲・
- 隨ｬ莠悟・・啻libflutter.so` 隕∫畑 NDK 逧・`ALooper_*`・域悴螳樒鴫・俄・ FATAL 竊・bionic `abort()`縲Ａabort` 襍ｰ `tgkill(SIGABRT)` 蜥・`exit_group`・悟次逕溷ｱょ次譚･荳肴髪謖・ｼ瑚ｿ帷ｨ区里荳榊ｴｩ荵滉ｸ埼・御ｸｻ郤ｿ遞句今豁ｻ・悟屓蠖剃ｹ溷今豁ｻ縲ら鴫蝨ｨ `tgkill` 扈呵・蟾ｱ蜿・SIGABRT/SIGKILL/SIGSEGV・御ｻ･蜿・`exit`/`exit_group`・碁・莨夊ｮｩ蜴溽函隹・畑莉･髞呵ｯｯ霑泌屓・瑚｡ｨ邇ｰ荳ｺ Java 蠑ょｸｸ蟠ｩ貅・・
- 隕∬ｮｩ Flutter 逵溯ｷ題ｵｷ譚･・瑚・蟆題ｿ倩ｦ・ALooper縲》imerfd縲‘ventfd縲∫ｺｿ遞具ｼ御ｻ･蜿・GPU 陦ｨ髱｢・・kia/Impeller・峨・

## M3.26 蜴溽函螟夂ｺｿ遞具ｼ亥ｮ｢菴・pthread・・

蜴溽函螻ょ次譚･蜿ｪ譛我ｸ荳ｪ螳｢菴鍋ｺｿ遞具ｼ啻clone` 蜿ｪ蛛・｣・fork・形futex` 蜿ｪ逵句ｾ怜芦閾ｪ蟾ｱ縲・lutter 荳蜷ｯ蜉ｨ蟆ｱ隕∝ｼ UI/raster/IO 郤ｿ遞具ｼ梧園莉･蜈郁｡･郤ｿ遞九・

- 讓｡蝙具ｼ壽ｯ丈ｸｪ螳｢菴鍋ｺｿ遞句ｯｹ蠎比ｸ荳ｪ螳ｿ荳ｻ郤ｿ遞具ｼ御ｽ・酔荳譌ｶ蛻ｻ蜿ｪ譛我ｸ荳ｪ蝨ｨ霍大ｮ｢菴謎ｻ｣遐∵・遒ｰ runtime・梧戟譛・`threads::Gil`・亥・蟷ｳ逧・賜蜿ｷ髞・ｼ臥噪驍｣荳ｪ縲よ園譛臥ｺｿ遞句・逕ｨ荳荳ｪ dynarmic JIT 蜥御ｻ｣遐∫ｼ灘ｭ假ｼ梧響蛻ｰ髞∫噪郤ｿ遞句・陬・屓閾ｪ蟾ｱ逧・ｯ・ｭ伜勣・・Cpu::save_context`/`load_context`・悟性 x0-x30縲」0-v31 蜈ｨ 128 菴阪ヾP/PC/TPIDR縲¨ZCV縲：PCR/FPSR・帛・謐｢譌ｶ貂・峡蜊逶題ｧ・勣・峨・
- 隶ｩ蜃ｺ髞∫噪譌ｶ譛ｺ・喃utex 遲牙ｾ・～nanosleep`/`clock_nanosleep`/`usleep`縲～sched_yield`・御ｻ･蜿雁ｮ｢菴楢ｰ・Java・・Call*Method`縲～NewObject`縲～MonitorEnter`・画悄髣ｴ縲ょ嘗荳荳ｪ郤ｿ遞狗ｭ蛾煤雜・ｿ・2 ms 譌ｶ莨・`HaltExecution` 蛛懈脂豁｣蝨ｨ霍醍噪 JIT・・a2w_dyn_preempt`・会ｼ悟ｯｹ譁ｹ蝨ｨ蝮苓ｾｹ逡瑚ｮｩ蜃ｺ・梧園莉･螳｢菴楢・譌狗ｭ牙ｾ・ｹ滉ｸ堺ｼ壼今豁ｻ縲・
- `clone(CLONE_VM|CLONE_THREAD)`・壽眠螳ｿ荳ｻ郤ｿ遞倶ｻ・svc 荳倶ｸ譚｡蠑蟋玖ｷ托ｼ警0=0縲∵亥柱 TLS 蜿冶・蜿よ焚・帶髪謖・`CLONE_SETTLS`縲～PARENT_SETTID`縲～CHILD_SETTID`縲～CHILD_CLEARTID`・磯蜃ｺ譌ｶ貂・峺蟷ｶ futex 蜚､驢抵ｼ形pthread_join` 髱螳・ｼ峨らｺｿ遞矩㈹逧・`exit` 蜿ｪ扈捺據隸･郤ｿ遞具ｼ形exit_group` 莉咲┯謚･髞吶らｺｿ遞句ｴｩ貅・宵謇捺律蠢励∫ｻ捺據隸･郤ｿ遞九・
- futex・啗AIT/WAKE/WAIT_BITSET/WAKE_BITSET/REQUEUE/CMP_REQUEUE・悟ｸｦ逶ｸ蟇ｹ謌也ｻ晏ｯｹ雜・慮・帶｣譟･蛟ｼ蜥檎匳隶ｰ遲牙ｾ・・・蝨ｨ髞∝・螳梧・・御ｸ堺ｼ壽ｼ丞筈驢偵よｲ｡譛我ｻｻ菴募・莉門ｮ｢菴鍋ｺｿ遞区慮・梧裏雜・慮逧・ｭ牙ｾ・ｻ肴潔莉･蜑崎ｿ泌屓 EINTR・悟・蠕怜黒郤ｿ遞狗噪隹・畑譁ｹ豌ｸ霑懈撃菴上・
- 譁ｰ蠅・syscall・啻gettid` 謖臥ｺｿ遞九～set_tid_address`縲～set_robust_list`縲～sigaltstack`縲～clock_nanosleep`縲・
- 郤ｿ遞玖ｺｫ莉ｽ・哽ava 郤ｿ遞玖ｰ・ｿ帶擂鮟倩ｮ､逕ｨ螳｢菴謎ｸｻ郤ｿ遞狗噪霄ｫ莉ｽ縲りｿ呎弍 bionic 閾ｪ蟾ｱ郤ｿ遞玖｡ｨ驥檎匳隶ｰ霑・噪驍｣荳ｪ・形abort()` 竊・`raise` 竊・`pthread_kill(pthread_self())` 隕∵衍霑吝ｼ陦ｨ・梧衍荳榊芦莨夊誠蛻ｰ `_exit(1)`縲ょ宵譛我ｸｻ霄ｫ莉ｽ豁｣陲ｫ荳荳ｪ髦ｻ蝪槫惠蜴溽函莉｣遐・㈹逧・ｺｿ遞句頃逹譌ｶ・悟悪逧・Java 郤ｿ遞区燕蜿ｦ驟肴医ゝLS 蜥・tid・・Runtime::enter`/`leave`・峨よ眠郤ｿ遞矩夊ｿ・悄螳・JavaVM 逧・`AttachCurrentThreadAsDaemon` 諡ｿ閾ｪ蟾ｱ逧・JNIEnv・・avaVM 蝨ｨ隨ｬ荳谺｡蜴溽函隹・畑譌ｶ逕ｨ `GetJavaVM` 隶ｰ荳具ｼ峨・
- 蝮托ｼ夐煤荳謾ｾ蠑・悟悪逧・ｺｿ遞句ｰｱ莨壽隼 runtime縲Ａunlocked` 闍･逕ｨ `&mut self`・檎ｼ冶ｯ大勣隶､螳夊ｿ呎ｮｵ譌ｶ髣ｴ豐｡莠ｺ謾ｹ・梧滑"諱｢螟・`cur`"蠖捺・蜀吝屓蜴溷ｼ蛻謗我ｺ・ｼ育裸迥ｶ・夂ｺｿ遞句・謐｢蜷・tid 荳逶ｴ譏ｯ譛蜷主星蜉ｨ逧・ぅ荳ｪ郤ｿ遞具ｼ形pthread_join` 豌ｸ霑懃ｭ我ｸ榊芦・峨ら鴫蝨ｨ謾ｾ髞∫噪蝨ｰ譁ｹ `unlocked_raw` 蜿ｪ諡ｿ陬ｸ謖・宙縲・
- 蜴溽函隹・畑 panic 譌ｶ・碁煤逕ｱ drop guard 驥頑叛・幄｢ｫ蛻帛ｻｺ逧・ｺｿ遞矩㈹ panic 莨夊｢ｫ謐戊執縲・
- Unicorn・郁ｰ・ｯ募錘遶ｯ・画困螳ｿ荳ｻ郤ｿ遞矩ｩｱ蜉ｨ莨壼ｴｩ・梧園莉･螳・拠扈晏ｼ郤ｿ遞具ｼ・lone 霑泌屓 EAGAIN・会ｼ悟ｹｶ謾ｹ謌先ｯ・10 ms 荳荳ｪ譌ｶ髣ｴ迚・・
- 鬪瑚ｯ・ｼ喇ellojni 譁ｰ蠅・`apk2win_threads` / `threads(4)`・・ 荳ｪ郤ｿ遞区瓦莠呈箕髞∝推蜉 10000 谺｡・悟・逕ｨ譚｡莉ｶ蜿倬㍼謖臥識蠖｢鬘ｺ蠎丈ｼ 3 霓ｮ莉､迚鯉ｼ帛嘗譛我ｸ荳ｪ荳ｻ郤ｿ遞句ｿ咏ｭ峨・擒謚｢蜊謇崎・扈捺據逧・畑萓具ｼ御ｻ･蜿贋ｸ荳ｪ蜴溽函郤ｿ遞・Attach 蛻ｰ JVM 隹・`Integer.toHexString`縲Ａnative\build.ps1 test` 騾夊ｿ・ｼ・ynarmic 霍・4 郤ｿ遞狗ｺｦ 25 ms・悟刈荳雁ｿ咏ｭ臥畑萓狗ｺｦ 80 ms・会ｼ嫣--features unicorn` 騾夊ｿ・ｼ・nicorn 蠎疲拠扈晏ｼ郤ｿ遞具ｼ峨ょｺ皮畑驥梧仞遉ｺ `threads(4) = 1040000, java from a thread: beef`・敬ellojni 蝓ｺ郤ｿ謌ｪ蝗ｾ蟾ｲ譖ｴ譁ｰ縲・
- PiliPlus 莉榊●蝨ｨ `ALooper_*` 譛ｪ螳樒鴫・御ｸ倶ｸ豁･譏ｯ ALooper・域磁荳・Java 荳ｻ郤ｿ遞狗噪 Looper縲～addFd` 蝗櫁ｰ・ｼ峨》imerfd縲‘ventfd縲‘poll縲・

## M3.27 ALooper縲》imerfd/eventfd/epoll/pipe縲‥lopen・・iliPlus 襍ｰ蛻ｰ EGL・・

- `native/src/io.rs`・壻ｸ肴弍譁・ｻｶ逧・緒霑ｰ隨ｦ・・imerfd縲‘ventfd縲‘poll縲｝ipe・蛾・謾ｾ蝨ｨ `Io` 驥鯉ｼ悟ｮ・怏閾ｪ蟾ｱ逧・煤蜥梧擅莉ｶ蜿倬㍼・御ｸ榊惠螳｢菴馴煤荳九ゆｻｻ菴募庄閭ｽ隶ｩ謠剰ｿｰ隨ｦ蟆ｱ扈ｪ逧・隼蜉ｨ・・ettime縲‘ventfd/pipe 蜀吝・縲～ALooper_wake`縲∥ddFd縲…lose・蛾・莨・notify縲らｭ牙ｾ・婿驥肴眠譽譟･・悟凄蛻咏擅蛻ｰ譛霑醍噪螳壽慮蝎ｨ蛻ｰ譛溘よ園莉･螳ｿ荳ｻ郤ｿ遞倶ｸ肴響螳｢菴馴煤荵溯・遲峨・
- syscall・啻eventfd2`縲～timerfd_create/settime/gettime`・亥性扈晏ｯｹ譌ｶ髣ｴ蜥悟捉譛滂ｼ峨～epoll_create1/ctl/pwait`・・rm64 逧・`epoll_event` 譏ｯ 16 蟄苓鰍・峨～ppoll`・域勸騾壽枚莉ｶ隗・ｸｺ諤ｻ譏ｯ蟆ｱ扈ｪ・峨～pipe2`・御ｻ･蜿願ｿ吩ｺ帶緒霑ｰ隨ｦ荳顔噪 read/write/close/fcntl・・_NONBLOCK 謖画緒霑ｰ隨ｦ隶ｰ・峨る仆蝪櫁ｯｻ蜥檎ｭ牙ｾ・・蝨ｨ `unlocked` 驥瑚ｿ幄｡後ゆｸ崎ｮ､隸・噪謠剰ｿｰ隨ｦ・・ocket 遲会ｼ我ｸ蠕玖ｧ・ｸｺ豌ｸ荳榊ｰｱ扈ｪ縲・
- `native/src/looper.rs`・哢DK 逧・`ALooper_forThread/prepare/acquire/release/wake/addFd/removeFd/pollOnce/pollAll`・梧潔螳｢菴鍋ｺｿ遞・tid 荳荳ｪ looper縲ょｼ墓梼郤ｿ遞具ｼ・lutter 逧・UI縲〉aster縲！O・芽・蟾ｱ隹・`pollOnce` 霍大ｾｪ邇ｯ縲ゆｸｻ郤ｿ遞狗噪 looper 蝨ｨ Android 荳雁ｰｱ譏ｯ Java 荳ｻ Looper 逧・次逕滄Κ蛻・ｼ瑚ｿ咎㈹謾ｹ逕ｱ Java 鬩ｱ蜉ｨ・啻NativeBridge` 隨ｬ荳谺｡蜉霓ｽ .so 蜷主星蜉ｨ螳域侃郤ｿ遞・`apk2win-alooper`・悟ｮ・惠 `waitMainLooper`・井ｸ肴響螳｢菴馴煤・蛾㈹遲我ｸｻ looper 譛牙ｰｱ扈ｪ fd 謌冶｢ｫ蜚､驢抵ｼ悟・蠕荳ｻ Handler post 荳荳ｪ `pollMainLooper`・悟惠荳ｻ郤ｿ遞倶ｸ願ｷ大屓隹・・lutter 逧・platform task runner 髱霑呎擅霍ｯ縲・
- `dlopen` 荳榊・霑泌屓蛛・唱譟・1・壻ｼ夂悄蜉霓ｽ蠎難ｼ育ｻ晏ｯｹ霍ｯ蠕・潔 rootfs 隗｣譫撰ｼ幄｣ｸ蜷榊ｭ怜・謇ｾ蟾ｲ蜉霓ｽ蠎捺園蝨ｨ逶ｮ蠖包ｼ悟・謇ｾ `/system/lib64`・会ｼ瑚ｿ泌屓蠎灘渕蝮菴應ｸｺ蜿･譟・Ａdlsym` 謖牙唱譟・衍隸･蠎灘ｯｼ蜃ｺ・形RTLD_DEFAULT`/蜈ｨ螻蜿･譟・・襍ｰ蜈ｨ螻隗｣譫撰ｼ嫣dlerror` 譛臥悄螳樊ｶ域・縲りｿ占｡梧慮閾ｪ蟾ｱ螳樒鴫逧・ｳｻ扈溷ｺ楢ｿ泌屓蜈ｨ螻蜿･譟・・lutter 髱螳・遠蠑 `libapp.so`・・art AOT 蠢ｫ辣ｧ・峨・
- 螳｢菴謎ｸｻ郤ｿ遞狗噪 tid 荳榊・遲我ｺ・pid縲Ｃionic 謚・tid==pid 逧・ｺｿ遞句ｽ楢ｿ帷ｨ句・蟋狗ｺｿ遞具ｼ悟悉 `/proc/self/maps` 謇ｾ譬茨ｼ幄ｿ咎㈹豐｡譛芽ｿ吩ｸｪ譁・ｻｶ・轡art VM 逧・`pthread_getattr_np` 蟆ｱ莨壼､ｱ雍･・・Failed to retrieve stack bounds"・峨よ困荳ｪ tid 蜷趣ｼ恵ionic 謾ｹ隸ｻ郤ｿ遞狗ｻ捺桷驥瑚ｮｰ荳狗噪譬郁激蝗ｴ縲Ａcached_pid` 莉肴弍 pid・井ｹ句燕蜀呎・莠・tid・碁撼荳ｻ郤ｿ遞狗噪 `getpid()` 莨夐漠・峨・
- 蜿ｦ蜉 syscall・啻getrlimit`/`prlimit64`縲～setpriority`/`getpriority`縲～getrandom`縲・
- 鬪瑚ｯ・ｼ喇ellojni 譁ｰ蠅・`apk2win_io`・夂ｺｿ遞矩㈹逕ｨ ALooper + timerfd 蝗櫁ｰ・∬ｷｨ郤ｿ遞狗噪 eventfd + epoll縲｝ipe 隸ｻ蜀吶～ALooper_wake`・悟屁鬘ｹ蜈ｨ霑・ｼ・io_dynarmic`・峨・
- PiliPlus 邇ｰ蝨ｨ逧・ｿ帛ｺｦ・咼art VM 襍ｷ譚･莠・ｼ悟ｼ墓梼郤ｿ遞句柱 shell 驛ｽ蟒ｺ螂ｽ莠・ｼ悟●蝨ｨ `eglGetDisplay` 譛ｪ螳樒鴫・亥ｺ皮畑蜈ｳ髣ｭ莠・Impeller・瑚ｵｰ Skia GL・俄・ `Could not create an Android GL environment` 竊・FATAL縲ゆｸ倶ｸ豁･莠碁我ｸ・夂悄蛛・EGL/GLES・・4・会ｼ梧・閠・・隶ｩ Flutter 襍ｰ霓ｯ莉ｶ貂ｲ譟難ｼ・--enable-software-rendering`・碁夊ｿ・`ANativeWindow_lock/unlockAndPost` 謚雁ワ邏莠､扈・Java 萓ｧ逧・Surface・峨・

## M3.28 EGL/GLES 襍ｰ ANGLE・・4 隨ｬ荳豁･・訓iliPlus 逕ｻ蜃ｺ鬥夜｡ｵ鬪ｨ譫ｶ・・

- 騾画叫・夂峩謗･蛛・EGL/GLES・悟､ｱ雍･謇榊屓騾霓ｯ莉ｶ貂ｲ譟薙ょｮ｢菴鍋噪 GLES 隹・畑霓ｬ扈・ANGLE・・libEGL.dll`/`libGLESv2.dll`・轡3D11 蜷守ｫｯ・会ｼ御ｸ榊・閾ｪ蟾ｱ逧・GL 螳樒鴫縲Ａnative\fetch-angle.ps1` 莉・Electron 螳俶婿 Release・・43.9.2・窟NGLE 2.1.28087・我ｸ玖ｽｽ Windows x64 蛹・ｼ梧潔 Electron 蜿大ｸ・噪 SHA-256 譬｡鬪鯉ｼ悟宵蜿冶ｿ吩ｸ､荳ｪ DLL 謾ｾ霑・`.deps\angle`・・itignore・峨・lectron 44 襍ｷ謚・ANGLE 髱呎・得霑・electron.exe・梧園莉･髓牙惠 43縲よ衍謇ｾ鬘ｺ蠎擾ｼ啻APK2WIN_ANGLE_DIR`・悟・豐ｿ讓｡蝮玲園蝨ｨ逶ｮ蠖募ｾ荳頑伽 `.deps\angle` 謌・`angle`縲・
- `native/src/gl.rs`・壽園譛・GL/EGL 蜃ｽ謨ｰ蜈ｱ逕ｨ荳荳ｪ HLE 霓ｬ蜿大勣・檎ｭｾ蜷崎｡ｨ `gl_sigs.rs`・育ｺｦ 1000 鬘ｹ・臥罰 `tools/gen_gl_sigs.py` 莉・NDK 螟ｴ譁・ｻｶ逕滓・・郡kia 逕ｨ蛻ｰ逧・CHROMIUM/ANGLE 謇ｩ螻募惠閼壽悽逧・`EXTRA` 驥梧焔陦･・育ｼｺ `glBindUniformLocationCHROMIUM` 譌ｶ Skia 謚･ "Failed to set up Skia Gr context"・峨よ潔 Win64 郤ｦ螳夊ｰ・ｮｿ荳ｻ・亥燕 4 荳ｪ蜿よ焚謖・fmask 蛹ｺ蛻・紛謨ｰ/豬ｮ轤ｹ蟇・ｭ伜勣・峨ょｮ｢菴灘・蟄俶弍荳謨ｴ蝮怜ｮｿ荳ｻ譏蟆・ｼ・ynarmic・会ｼ梧欠髓育峩謗･ `host_base + guest`・梧園莉･ GLES 蜿ｪ謾ｯ謖・dynarmic 蜷守ｫｯ縲らｻ大ｮ壻ｺ・ｼ灘・蛹ｺ譌ｶ菴應ｸｺ蛛冗ｧｻ逧・欠髓亥盾謨ｰ・磯｡ｶ轤ｹ螻樊ｧ縲∫ｴ｢蠑慕ｭ会ｼ牙・ `glGetIntegerv` 譟･扈大ｮ壼・蜀ｳ螳壽弍蜷ｦ謐｢邂暦ｼ窪S3 謇肴怏逧・ｻ大ｮ壽衍隸｢謖牙ｽ灘燕荳贋ｸ区枚迚域悽蠑蜈ｳ縲・
- EGL 騾る・・啻eglGetDisplay` 逕ｨ D3D11 蟷ｳ蜿ｰ・・APK2WIN_GL=warp` 襍ｰ WARP 霓ｯ蜈画・ｼ形APK2WIN_GL=off` 蜈ｳ謗・GL 隶ｩ蠎皮畑閾ｪ蟾ｱ蝗樣・会ｼ帶黄螻穂ｸｲ霑・ｻ､謗・partial_update/buffer_age/swap_buffers_with_damage/Android fence 遲会ｼ幃蛾・鄂ｮ譌ｶ蜴ｻ謗・RECORDABLE/FRAMEBUFFER_TARGET・係INDOW_BIT 謐｢謌・PBUFFER_BIT・帑ｸ贋ｸ区枚螻樊ｧ蜿ｪ逡咏沿譛ｬ縲ＡglGetString` 諡ｷ霑帛ｮ｢菴灘・蟄假ｼ嫣glMapBufferRange`/`glMapBufferOES` 扈吝ｮ｢菴謎ｸ莉ｽ諡ｷ雍晢ｼ蛍nmap/flush 譌ｶ蜀吝屓縲・
- 遯怜哨陦ｨ髱｢譏ｯ螳ｿ荳ｻ pbuffer・啻eglSwapBuffers` 逕ｨ `glReadPixels` 隸ｻ蝗槭∽ｸ贋ｸ狗ｿｻ霓ｬ蜷取滑 ARGB 莠､扈・Java・帷ｪ怜哨蟆ｺ蟇ｸ蜿倅ｺ・ｰｱ驥榊ｻｺ pbuffer縲Ａnative/src/window.rs` 譏ｯ ANativeWindow・・fromSurface`縲∝ｰｺ蟇ｸ/譬ｼ蠑上～setBuffersGeometry`縲∬ｽｯ莉ｶ霍ｯ蠕・`lock`/`unlockAndPost`・軍GB565/RGBA 驛ｽ謾ｯ謖・ｼ会ｼ御ｹ溷ｰｱ譏ｯ蝗樣逕ｨ逧・ｽｯ莉ｶ貂ｲ譟馴夐％縲・
- Java 萓ｧ・啌obolectric 逧・SurfaceView holder 扈咏噪 Surface 譏ｯ null・悟屓隹・ｻ惹ｸ崎ｧｦ蜿代よ眠蠅・`ShadowSurfaceViewHolder`・瑚ｿ泌屓 `GlSurfaces.Holder`・亥渚蟆・逵・Surface・形new Surface()` 蝨ｨ SDK 蟄俶ｹ驥梧弍髫占酪逧・ｼ会ｼ嫣GlSurfaces` 邂｡逕溷多蜻ｨ譛溘∵滑蟆ｺ蟇ｸ謗ｨ扈吝次逕溘∝惠 SurfaceView 逧・ｽ咲ｽｮ逕ｻ蟶ｧ・悟ｹｶ驥咲判謗貞惠螳・錘髱｢逧・View縲・
- Dart 髴隕・4 GB 蟇ｹ鮨千噪蜴狗ｼｩ蝣・｢・蕗・單ynarmic 螳｢菴鍋ｩｺ髣ｴ莉・4 GiB 謇ｩ蛻ｰ 16 GiB・・kSpaceBits = 34`・碁｡ｵ陦ｨ謾ｹ `VirtualAlloc` 謖蛾怙謠蝉ｺ､・峨や翁256 MiB 逧・PROT_NONE mmap 蠖謎ｽ懷宵蜊蝨ｰ蝮逧・｢・蕗・井ｻ・0x1_0000_0000 襍ｷ・会ｼ形MAP_FIXED`/`mprotect` 蝨ｨ鬚・蕗驥梧署莠､鬘ｵ・形munmap` 莉朱｢・蕗驥梧殴謗峨・
- JNI・夂峩謗･郛灘・蛹ｺ・・29/230/231・悟慍蝮蝨ｨ螳｢菴灘､匁慮諡ｷ霑帛ｮ｢菴難ｼ形leave()` 譌ｶ蜀吝屓・会ｼ嫣ClassLoader.loadClass` 謗･蜿玲万譚邀ｻ蜷搾ｼ・RT 謗･蜿暦ｼ畦ibdartjni 霑吩ｹ郁ｰ・ｼ帑ｹ句燕謠剃ｻｶ豕ｨ蜀悟惠 JniPlugin 荳ｭ譁ｭ・轡art 蜊｡蝨ｨ遲・media_kit 逧・sleep 蠕ｪ邇ｯ驥鯉ｼ会ｼ嫣GetMethodID` 逧・ｱｻ荳ｺ null 譌ｶ謚･髞呵御ｸ肴弍隶ｩ JVM 蟠ｩ縲・
- syscall・啻getcwd`・郁ｿ泌屓 "/"・峨～faccessat`縲～getdents64`縲～dup`/`dup3`・嫣*at` 邉ｻ蛻暦ｼ・penat縲］ewfstatat縲［kdirat縲「nlinkat縲〉enameat縲’accessat・画磁蜿礼岼蠖・fd縲ゆｿｮ莠・・漠・・4 蜿ｷ荵句燕蠖捺・ `sched_yield`・径rm64 荳雁ｮ・弍 `dup3`・形sched_yield` 譏ｯ 124縲ＡO_RDONLY|O_CREAT` 蜷域ｳ包ｼ・art 逧・`File.create` 霑吩ｹ育畑・軍ust 蜿ｪ閧ｯ荳ｺ蜿ｯ蜀呎遠蠑蛻帛ｻｺ譁・ｻｶ・悟次譚･謚･ EINVAL 竊・Hive 蛻晏ｧ句喧螟ｱ雍･ 竊・PiliPlus `exit(0)`・峨・LE 陦･莠・`__write_chk`/`__read_chk`・井ｹ句燕譛ｪ螳樒鴫霑泌屓 0・熊lutter 譌髯宣㍾隸・write・悟今豁ｻ・峨・
- 霓ｬ謐｢蝎ｨ・啻<init>` 驥悟盾謨ｰ蟇・ｭ伜勣蜴溷慍譏蟆・芦蜿よ焚螻驛ｨ蜿倬㍼・御ｸ榊・蝨ｨ `super()` 蜑肴狭雍晢ｼ・obolectric 蝨ｨ `super()` 螟・究譫・蝎ｨ・梧狭雍晏ｯｼ閾ｴ VerifyError・碁浹鬚第恪蜉｡驍｣荳ｪ邀ｻ・峨・
- 隸頑妙・啻APK2WIN_HANG_DUMP=<遘・` 螳壽悄謇灘魂豈丈ｸｪ螳｢菴鍋ｺｿ遞句惠蛛壻ｻ荵茨ｼ・yscall/HLE/遲蛾煤・牙柱蟶ｧ謖・宙蝗樊ｺｯ・幃蜃ｺ謚･髞吝ｸｦ蝗樊ｺｯ縲・
- 鬪瑚ｯ・ｼ喇ellojni 譁ｰ蠅・`gl_dynarmic`・育捩濶ｲ蝎ｨ縲∝ｮ｢謌ｷ遶ｯ鬘ｶ轤ｹ謨ｰ扈・〃BO 蛛冗ｧｻ縲∬ｯｻ蝗槫ワ邏・蛾夊ｿ・ｼ帛ｺ皮畑驥檎噪 SurfaceView 逕ｻ蜃ｺ GL 譁ｹ蝮暦ｼ敬ellojni 蝓ｺ郤ｿ蟾ｲ譖ｴ譁ｰ縲１iliPlus・咼art main 霍大ｮ悟・蟋句喧・郡kia GL 豁｣蟶ｸ・碁ｦ夜｡ｵ鬪ｨ譫ｶ螻擾ｼ亥今迚・頃菴阪∝ｺ墓擾ｼ臥罰 GL 逕ｻ蜃ｺ譚･莠・・
- 荳倶ｸ豁･・啻AAssetManager_open`/`fromJava` 譛ｪ螳樒鴫・悟ｭ嶺ｽ灘柱襍・ｺ仙刈霓ｽ荳堺ｺ・ｼ梧園莉･豐｡譛画枚蟄怜柱蝗ｾ譬・ｼ嫣socket`・・98・画悴螳樒鴫・梧ｲ｡譛臥ｽ醍ｻ懷・螳ｹ・嫣getDisplay()` 蝨ｨ髱・Activity Context 荳頑鴨蠑ょｸｸ・・lutter_displaymode 謠剃ｻｶ・峨・

## M3.29 AAssetManager縲∫ｳｻ扈溷ｭ嶺ｽ薙∽ｸｻ郤ｿ遞玖ｺｫ莉ｽ縲［advise・・iliPlus 譛牙ｭ玲怏蝗ｾ譬・ｼ・

- `native/src/asset.rs`・哂AssetManager・・fromJava`/`open`/`openDir`・牙柱 AAsset・・getBuffer`/`getLength(64)`/`read`/`seek(64)`/`close`・形openFileDescriptor` 霑泌屓 -1・峨・ava 萓ｧ `NativeBridge.readAsset`/`listAssets` 逕ｨ Robolectric 逧・AssetManager 隸ｻ APK 驥檎噪 assets・梧遠蠑譌ｶ謨ｴ莉ｽ諡ｷ霑帛ｮ｢菴灘・蟄假ｼ・lutter 逕ｨ AASSET_MODE_BUFFER・峨１iliPlus 逧・MaterialIcons縲：ontManifest 遲臥罰豁､蜉霓ｽ・悟崟譬・・譚･莠・・
- 邉ｻ扈溷ｭ嶺ｽ難ｼ售kia 逧・Android 蟄嶺ｽ鍋ｮ｡逅・勣隸ｻ `/system/etc/fonts.xml`・悟ｭ嶺ｽ鍋岼蠖墓弍 `$ANDROID_ROOT/fonts`縲３obolectric nativeruntime 蟾ｲ謚頑紛螂・Android 蟄嶺ｽ難ｼ亥性 Noto CJK 蜥・fonts.xml・檎ｺｦ 160 MB・芽ｧ｣蜴句芦 `tmp/robolectric-nativeruntime-assets/fonts-*/fonts`・亥ｱ樊ｧ `robolectric.nativeruntime.fontdir`・峨ＡNativeBridge.mountFonts` 逕ｨ譁ｰ逧・`mount(guest, host)` 謚雁ｮ・撃蛻ｰ `/system/fonts` 蜥・`/system/etc/fonts.xml`・・runtime::MOUNTS`・形guest_path` 蜈域衍謖りｽｽ陦ｨ・峨Ａ-Dapk2win.noSystemFonts=true` 蜿ｯ蜈ｳ縲ょｮ｢菴鍋識蠅・序驥丞次譚･譏ｯ遨ｺ逧・ｼ檎鴫蝨ｨ譛・`ANDROID_ROOT=/system`縲～ANDROID_DATA=/data`・域ｲ｡譛・ANDROID_ROOT 譌ｶ Skia 蜴ｻ `/fonts/` 謇ｾ・峨・
- madvise・壼次譚･蜈ｨ驛ｨ蠖灘ｻｺ隶ｮ蠢ｽ逡･縲ＡMADV_DONTNEED` 蟇ｹ遘∵怏蛹ｿ蜷埼｡ｵ蠢・｡ｻ貂・峺・桂emalloc 髱螳・ｸ・炊蝗樊噺逧・｡ｵ蜀榊ｽ・calloc 蜀・ｭ伜書蜃ｺ蜴ｻ縲ょｭ嶺ｽ楢・蜉霓ｽ蜷趣ｼ轡art 逧・class table 諡ｿ蛻ｰ莠・ｸｦ蟄嶺ｽ・cmap 谿狗蕗逧・憺峺窶晏・蟄假ｼ・fb58 fb59 窶ｦ`・会ｼ悟惠 `nativeRunBundleAndSnapshotFromLibrary` 驥瑚ｯｻ蛻ｰ蝙・慇謖・宙縲ら鴫蝨ｨ DONTNEED 謚雁ｷｲ譏蟆・｡ｵ貂・峺・亥・莠ｫ譁・ｻｶ譏蟆・勁螟厄ｼ峨・
- 荳ｻ郤ｿ遞玖ｺｫ莉ｽ・啻Runtime::enter` 蜴滓擂謚雁ｮ｢菴謎ｸｻ郤ｿ遞玖ｺｫ莉ｽ扈吮懆ｿ帶擂譌ｶ螳・ｩｺ髣ｲ窶晉噪莉ｻ諢丞ｮｿ荳ｻ郤ｿ遞九・lutter 逧・worker 郤ｿ遞具ｼ亥刈霓ｽ libflutter縲・｢・叙蟄嶺ｽ難ｼ蛾柄譌ｶ髣ｴ蜊逹螳・慮・繰ava 荳ｻ郤ｿ遞句宵閭ｽ諡ｿ荳ｴ譌ｶ霄ｫ莉ｽ・悟惠驍｣荳企擇蟒ｺ逧・platform MessageLoop・・hread-local・我ｹ句錘蟆ｱ謇ｾ荳榊芦莠・ｼ悟・蜿・`FATAL message_loop.cc(78) loop != nullptr`縲ら鴫蝨ｨ豈丈ｸｪ螳ｿ荳ｻ郤ｿ遞狗ｬｬ荳谺｡霑帶擂譌ｶ逕ｨ JNI 髣ｮ `NativeBridge.isMainThread()`・域潔郤ｿ遞狗ｼ灘ｭ假ｼ会ｼ哽ava 荳ｻ郤ｿ遞区ｰｸ霑懃畑荳ｻ霄ｫ莉ｽ・瑚｢ｫ蜊逕ｨ譌ｶ驥頑叛髞∫ｭ会ｼ域怙螟・5 遘抵ｼ瑚ｶ・慮謇灘魂隴ｦ蜻雁錘謇咲畑荳ｴ譌ｶ霄ｫ莉ｽ・会ｼ帛・莉也ｺｿ遞狗・譌ｧ縲ょ頃逕ｨ閠・潔螳ｿ荳ｻ郤ｿ遞・ID 隶ｰ蠖包ｼ・main_holder`・峨ゆｸｴ譌ｶ霄ｫ莉ｽ荳崎ｶｳ莉･霍・Flutter/Dart 蛻晏ｧ句喧・郁ｯ戊ｿ・ｮｩ worker 逕ｨ荳ｴ譌ｶ霄ｫ莉ｽ・嗟ibc 譫・蜃ｽ謨ｰ隸ｻ荳榊芦蜿よ焚蝮暦ｼ帑ｿｮ莠・ｹ句錘 Dart 莉榊・髞呻ｼ会ｼ梧園莉･豐｡襍ｰ窶懷宵譛我ｸｻ郤ｿ遞玖・逕ｨ荳ｻ霄ｫ莉ｽ窶晁ｿ呎擅霍ｯ縲Ｍibc 逧・桷騾蜃ｽ謨ｰ邇ｰ蝨ｨ諤ｻ蝨ｨ荳ｻ霄ｫ莉ｽ逧・TLS 荳願ｷ托ｼ亥ｮ・ｻ朱ぅ驥悟叙蜿よ焚蝮暦ｼ峨・
- 隸頑妙・喩uest 蜃ｺ髞吩ｿ｡諱ｯ蟶ｦ蟶ｧ謖・宙蝗樊ｺｯ・嫣APK2WIN_NATIVE_TRACE` 荳玖ｿ倬刋 x0窶度30縲・
- 鬪瑚ｯ・ｼ啀iliPlus 霑櫁ｷ台ｸ画ｬ｡驛ｽ蜃ｺ鬥門ｸｧ・梧・ｭｾ譬擾ｼ育峩謦ｭ/謗ｨ闕・辜ｭ髣ｨ/蛻・玄/逡ｪ蜑ｧ/蠖ｱ隗・ｼ峨∝ｺ墓擾ｼ磯ｦ夜｡ｵ/蜉ｨ諤・謌醍噪・我ｸｭ譁・ｭ怜柱蝗ｾ譬・・豁｣蟶ｸ縲Ｉellojni 蜴溽函豬玖ｯ暮夊ｿ・・
- 荳倶ｸ豁･・啻socket`・・98・画悴螳樒鴫・碁ｦ夜｡ｵ豐｡譛臥ｽ醍ｻ懷・螳ｹ・嫻lutter_displaymode 逧・`getDisplay()` 蝨ｨ髱・Activity Context 荳頑鴨蠑ょｸｸ・嫣Settings.System screen_brightness` 荳榊ｭ伜惠・域薯莉ｶ謇灘魂蠑ょｸｸ・御ｸ崎・蜻ｽ・峨・

## M3.30 MiSans 菴應ｸｺ邉ｻ扈溷ｭ嶺ｽ・

- `native/fetch-misans.ps1`・壻ｻ・hyperos.mi.com 荳玖ｽｽ `MiSans.zip`・育ｮ荳ｭ・・025-07 迚茨ｼ牙柱 `MiSans_Global_ALL.zip`・域ｯ丈ｸｪ譁・ｧ堺ｸ荳ｪ蜀・ｱ・zip・会ｼ梧潔 SHA-256 譬｡鬪鯉ｼ悟惠蜀・ｭ倬㈹謇灘ｼ蜀・ｱ・zip・悟宵蜿夜撕諤∝ｭ鈴㍾・檎ｻ滉ｸ謾ｹ蜷堺ｸｺ `MiSans<譁・ｧ・-<蟄鈴㍾>.ttf`・郁酪譁・宵譛・OTF・会ｼ梧叛霑・`.deps/misans`・・21 荳ｪ譁・ｻｶ・檎ｺｦ 150 MB・会ｼ檎┯蜷主唖謗牙視郛ｩ蛹・・lobal 蛹・㈹驍｣莉ｽ譌ｧ逧・MiSans.zip 霍ｳ霑・ｼ帶ｲ｡譛牙錘郛逧・枚莉ｶ・・MiSansThai.ttf`・臥ｮ・Regular・帛庄蜿伜ｭ嶺ｽ難ｼ・*VF.ttf`・我ｸ崎ｦ√ょｮ俶婿譖ｴ譁ｰ譁・ｻｶ蜷取｡鬪御ｼ壼､ｱ雍･・碁怙隕∵隼閼壽悽驥檎噪蜩亥ｸ後・
- `apk2win.runtime.SystemFonts.apply(蟄嶺ｽ鍋岼蠖・ misans逶ｮ蠖・`・壽滑 MiSans 遑ｬ體ｾ謗･・井ｸ榊酔蜊ｷ譌ｶ螟榊宛・芽ｿ・Robolectric 隗｣蜴狗噪 AOSP 蟄嶺ｽ鍋岼蠖穂ｸ狗噪 `misans/`・悟次迚・`fonts.xml` 蟄俶・ `fonts.aosp.xml`・悟・逕ｱ螳・函謌先眠 `fonts.xml`・啻sans-serif` 謐｢謌・MiSans Latin 蜈ｨ驛ｨ蟄鈴㍾・帶ｯ丈ｸｪ譁・ｧ咲噪 MiSans family 謠貞惠蜷瑚ｯｭ險隨ｬ荳荳ｪ AOSP family 蜑埼擇・・h-Hans 譏ｯ SC 蜉 L3・頚h-Hant,zh-Bopo 譏ｯ TC・瑚ｿ俶怏 und-Arab/Thai/Deva/Gujr/Guru/Khmr/Laoo/Mymr/Tibt・峨ょ錘譚･謖俄懷・驛ｨ隸ｭ險驛ｽ逕ｨ MiSans窶晄黄螻包ｼ嗚a縲〔o 逧・family 蜑埼擇荵滓薯 MiSans・・C 蜉 L3・勲iSans 譛牙∞蜷榊柱豎牙ｭ暦ｼ会ｼ幃勁 monospace/serif-monospace 螟也噪蜈ｷ蜷榊ｭ嶺ｽ捺酪・・ans-serif-condensed縲《erif縲…asual縲…ursive縲《ans-serif-smallcaps縲《ource-sans-pro・我ｹ滓困謌・MiSans Latin・檎ｭ牙ｮｽ菫晉蕗譏ｯ蝗荳ｺ MiSans 譏ｯ豈比ｾ句ｭ嶺ｽ難ｼ檎ｻ育ｫｯ莨壼ｯｹ荳埼ｽ舌・iSans 豐｡譛牙ｭ怜ｽ｢逧・枚蟄暦ｼ郁ｰ壽枚縲∝ｸ御ｼｯ譚･縲∽ｺ夂ｾ主ｰｼ莠壹∵ｼ魎∝翠莠壹∝ｭ溷刈諡峨∵ｳｰ邀ｳ蟆斐‘moji 遲会ｼ檎畑 fontTools 譟･霑・cmap・我ｻ崎誠蛻ｰ Noto・悟凄蛻呎弍譁ｹ蝮励ょｭ鈴㍾謖牙錐蟄玲丐蟆・ｼ啜hin 100縲・xtraLight 200縲´ight 300縲¨ormal 350縲ヽegular 400縲｀edium 500縲．emibold 600縲ヾemibold 650縲。old 700縲？eavy 900・域枚莉ｶ OS/2 驥檎噪蛟ｼ荳肴・㊥・軍egular 譏ｯ 330・峨よｲ｡譛・MiSans 謌・`APK2WIN_SYSTEM_FONT=aosp` 譌ｶ霑伜次蜴溽沿縲・
- 荳､螟・ｰ・畑・壼星蜉ｨ蝎ｨ蝨ｨ襍ｷ蠎皮畑 JVM 蜑榊､・炊謇譛牙ｷｲ隗｣蜴狗噪 `fonts-*`・域｡・楔逧・Typeface 蝨ｨ Robolectric 蜉霓ｽ蜴溽函霑占｡梧慮譌ｶ蟆ｱ隸ｻ fonts.xml・梧ｲ｡譛我ｸｭ騾疲崛謐｢逧・哨蟄撰ｼ帶ｯ乗ｬ｡驥崎｣・jar 莨壽困蜩亥ｸ後∬ｧ｣蜴倶ｸ莉ｽ譁ｰ逶ｮ蠖包ｼ梧眠逶ｮ蠖慕ｬｬ荳谺｡霑占｡梧慮 Java 隗・崟莉肴弍 AOSP・御ｸ区ｬ｡襍ｷ逕滓譜・会ｼ嫣NativeBridge.mountFonts` 謖りｽｽ蜑堺ｹ溯ｰ・ｸ谺｡・悟次逕滉ｾｧ蠖捺ｬ｡蟆ｱ逕滓譜縲・
- 鬪瑚ｯ・ｼ啀iliPlus 逧・Skia 蜉霓ｽ逧・弍 `/system/fonts/misans/*`・妁ctivity Manager 逧・Java 隗・崟譁・ｭ玲困謌蝉ｺ・MiSans・亥柱蝓ｺ郤ｿ豈皮ｺｦ 1% 蜒冗ｴ蟾ｮ・峨・
- 隶ｸ蜿ｯ・壼庄蜈崎ｴｹ蝠・畑・瑚ｦ∵ｱよｳｨ譏惹ｽｿ逕ｨ莠・MiSans・御ｸ榊ｾ嶺ｿｮ謾ｹ蟄怜ｽ｢縲・OTICE 蟾ｲ豕ｨ譏趣ｼ帛ｭ嶺ｽ謎ｸ崎ｿ帑ｻ灘ｺ薙・
- 蝗槫ｽ貞渕郤ｿ・・ools/regress/baseline・牙ｷｲ蜈ｨ驛ｨ謖・MiSans 驥肴牛・喇ello縲”ellojni縲（nstallerx縲’droid 雜・ｿ・・蛟ｼ・碁仙ｼ逵玖ｿ・宵譛牙ｭ怜ｽ｢蜥梧困陦悟序蛹悶よｲ｡陬・MiSans 逧・惻蝎ｨ霍大屓蠖剃ｼ壽冠霑吩ｺ帛ｺ皮畑逧・穐蝗ｾ蟾ｮ蠑ゅ・

## M3.31 socket縲．NS縲ゝLS 譬ｹ隸∽ｹｦ縲∝ｸｧ譌ｶ髓滂ｼ・iliPlus 蜉霓ｽ蜃ｺ鬥夜｡ｵ蜀・ｮｹ・・

- `native/src/net.rs`・壼ｮ｢菴・socket 譏蟆・・螳ｿ荳ｻ Winsock socket・域焔蜀・ws2_32 FFI・峨ょｮｿ荳ｻ socket 荳蠕矩撼髦ｻ蝪橸ｼ・IONBIO・会ｼ悟ｮ｢菴鍋噪髦ｻ蝪樊・ｿ怜黒迢ｬ隶ｰ・幃仆蝪櫁ｰ・畑蝨ｨ驥頑叛螳｢菴馴煤蜷守ｭ牙ｰｱ扈ｪ・・io.wait`・会ｼ碁撼髦ｻ蝪樒噪霑泌屓 EAGAIN・形connect` 霑泌屓 EINPROGRESS縲りｦ・尠 socket/bind/listen/accept(4)/connect/getsockname/getpeername/sendto/recvfrom/setsockopt/getsockopt/shutdown/sendmsg/recvmsg・御ｻ･蜿・socket fd 荳顔噪 read/write/readv/writev/ioctl(FIONREAD/FIONBIO)/close縲・inux 蜥・Windows 逧・sockaddr 蜿ｪ譛・AF_INET6 逧・ｼ荳榊酔・・0 蟇ｹ 23・会ｼ悟・菴咏峩謗･諡ｷ・姜Pv6 socket 蜈ｳ謗・V6ONLY縲ょｸｸ逕ｨ sockopt 謐｢謌・Windows 蛟ｼ・・O_ERROR 逧・ｼ霓ｬ謌・errno・郡O_LINGER 逧・int 霓ｬ u16・会ｼ御ｸ崎ｮ､隸・噪蠢ｽ逡･縲８insock 髞呵ｯｯ遐∬ｽｬ Linux errno縲・F_UNIX 蜥・socketpair 霑泌屓 EAFNOSUPPORT縲・
- epoll・嘖ocket 譏ｯ `Special::Socket`・悟ｰｱ扈ｪ迥ｶ諤∫畑 WSAPoll 譟･・檎ｭ牙ｾ・婿豈・4 ms 驥肴衍荳谺｡・・insock 豐｡譛芽・蟷ｶ霑帶・莉ｬ condvar 逧・夂衍・峨り｡･荳・EPOLLET・壽ｯ丈ｸｪ (epfd, fd) 隶ｰ蟾ｲ謚･蜻顔噪莠倶ｻｶ・梧ｲ｡譛画眠蜿伜喧荳榊・謚･・茎ocket 隸ｻ蜀吝錘驥肴眠豁ｦ陬・ｼ妣POLLONESHOT 謚･荳谺｡蜷主●逕ｨ・嫺poll_ctl 蠅樊隼蛻譌ｶ貂・脂隶ｰ蠖包ｼ亥柱 Linux 荳譬ｷ・梧眠豕ｨ蜀御ｼ壽冠蠖灘燕蟾ｲ謌千ｫ狗噪莠倶ｻｶ・峨・art 逧・ｺ倶ｻｶ螟・炊蝎ｨ逕ｨ逧・ｰｱ譏ｯ EPOLLET縲・
- DNS・喘ionic 逧・`getaddrinfo` 蜴ｻ髣ｮ netd 逧・dnsproxyd・・nix socket・会ｼ梧ｲ｡豕戊ｵｰ縲よ眠蠅・`rt.export_override`・亥視霑・ｷｲ蜉霓ｽ蠎馴㈹逧・酔蜷咲ｬｦ蜿ｷ・会ｼ形getaddrinfo`/`freeaddrinfo` 謐｢謌占ｰ・Windows `getaddrinfo`・磯㈱謾ｾ髞∝錘隹・ｼ会ｼ檎ｻ捺棡謖・bionic 逧・48 蟄苓鰍 `struct addrinfo` 蝨ｨ螳｢菴灘・㈹蟒ｺ體ｾ陦ｨ・碁漠隸ｯ遐∵困謌・EAI_*縲・
- TLS 譬ｹ隸∽ｹｦ・咼art 逧・SecureSocket 謚・`/system/etc/security/cacerts`・域眠迚域弍 `/apex/com.android.conscrypt/cacerts`・牙ｽ・BoringSSL 逧・嶋蟶檎岼蠖慕畑縲Ａapk2win.runtime.SystemCerts` 莉・Windows 逧・女菫｡莉ｻ譬ｹ・・KeyStore "Windows-ROOT"`・檎畑謌ｷ陬・噪莉｣逅・ｹ隸∽ｹｦ荵滉ｼ壻ｸ襍ｷ蟶ｦ荳奇ｼ臥函謌・PEM・梧ｯ丞ｼ隸∽ｹｦ謖・OpenSSL 逧・眠・郁ｧ・激蛹門錐蟄礼噪 SHA-1・峨∵立・・D5・我ｸ､遘堺ｸｻ菴灘嶋蟶悟推蜀吩ｸ莉ｽ `<hash>.<n>`縲ょ星蜉ｨ蝎ｨ蜀吝芦 `.cache\cacerts`・井ｸ螟ｩ驥榊ｻｺ荳谺｡・会ｼ形NativeBridge.mountCerts` 謖ょ芦荳企擇荳､荳ｪ霍ｯ蠕・ら畑 `openssl x509 -subject_hash(_old)` 譬ｸ蟇ｹ霑・・驛ｨ譁・ｻｶ蜷阪・
- 蟶ｧ譌ｶ髓滂ｼ啌obolectric 逧・慮髓滉ｻ取磁霑・0 蠑蟋具ｼ瑚悟ｺ皮畑莉｣遐・ｼ域ｲ｡謠呈｡ｩ・芽ｯｻ逧・弍逵溷ｮ・`System.nanoTime()`縲・lutter 逧・VsyncWaiter 謖・`System.nanoTime() - frameTimeNanos` 謚･蟶ｧ譌ｶ髣ｴ・梧ｯ丞ｸｧ驛ｽ蜒乗弍窶懷ｮｿ荳ｻ蠑譛ｺ譌ｶ髟ｿ窶昜ｹ句燕逧・ｼ悟ｼ墓梼謇灘魂 `Reported frame time is older than the last one; clamping` 蟷ｶ謚雁ｸｧ譌ｶ髣ｴ螟ｹ謌・0・悟勘逕ｻ豌ｸ霑懷●蝨ｨ隨ｬ荳蟶ｧ・・iliPlus 逧・ｰ・擇蝗ｾ豺｡蜈･荳逶ｴ譏ｯ蜊菴榊崟・峨ＡAppStorage.alignClock` 蜷ｯ蜉ｨ譌ｶ謚頑｡・楔譌ｶ髓滓卿蛻ｰ逵溷ｮ樊慮髓滂ｼ形AppHost` 謗ｨ霑帶慮謚贋ｸ崎ｶｳ 1 ms 逧・ｽ呎焚逡吝芦荳区ｬ｡・御ｸ､閠・ｸ榊・貍ょｼ縲・
- 隸頑妙・啻APK2WIN_NATIVE_TRACE` 荳区遠蜊ｰ socket 隹・畑縲∵ｶ牙所 socket 逧・epoll_ctl/epoll_pwait縲“etaddrinfo縲］ewfstatat・帛・蜉 `APK2WIN_GL_TRACE=1` 謇灘魂豈丈ｸｪ郤ｿ遞狗ｬｬ荳谺｡隹・畑逧・ｯ丈ｸｪ GL 蜃ｽ謨ｰ縲・
- 鬪瑚ｯ・ｼ啀iliPlus 鬥夜｡ｵ莉・api.bilibili.com 諡牙芦謗ｨ闕仙・陦ｨ・域・｢倥∵眺謾ｾ驥上∝ｼｹ蟷墓焚縲∵慮髟ｿ縲ゞP 荳ｻ・会ｼ悟ｰ・擇蝗ｾ莉・i0窶妬2.hdslb.com 荳玖ｽｽ・・ebp・峨∬ｧ｣遐√∽ｸ贋ｼ郤ｹ逅・錘譏ｾ遉ｺ蜃ｺ譚･縲ょ・驥丞屓蠖呈裏騾蛹悶・
- 驕礼蕗・喃lutter_displaymode 逧・`getDisplay()` 蝨ｨ髱・Activity Context 荳頑鴨蠑ょｸｸ・帑ｸ荳ｪ謠剃ｻｶ逧・MethodChannel 隹・畑 NPE・・p40.onMethodCall`・会ｼ妁F_UNIX/socketpair 豐｡蛛壹・

## M3.32 Pixel World・育ｱｻ蝙句ｱよｬ｡陦･蜈ｨ・・

- Pixel World・・io.github.zhuzhi09.pcl_pw`・熊lutter・勲inecraft 蜷ｯ蜉ｨ蝎ｨ・系ightly ce26b08・臥ｬｬ荳谺｡霍大ｰｱ蝨ｨ `xk.j` 謚･ VerifyError・啻JSONException` 蜥・`NoSuchFieldException` 荳､荳ｪ catch 蜷域ｵ∝錘謌蝉ｺ・`Object`・悟・隹・`Throwable.getMessage()`縲ょ柱 PiliPlus 蠖灘ｹｴ蜷御ｸ邀ｻ髣ｮ鬚假ｼ御ｽ・ｿ呎ｬ｡譬ｹ蝗蝨ｨ `DexConverter.TypeHierarchy.isAssignable`・壼宵蟇ｹ鬥門ｰｾ荳､遶ｯ隹・`resolve`・井ｻ主ｮｿ荳ｻ JDK 譟･辷ｶ邀ｻ・会ｼ御ｸｭ髣ｴ闃らせ荳肴衍・形NoSuchFieldException 竊・ReflectiveOperationException 竊・Exception` 襍ｰ蛻ｰ隨ｬ莠梧ｭ･蟆ｱ譁ｭ莠・ｼ悟粋豬・蝗・`Object`縲１iliPlus 蠖灘・豐｡蜃ｺ莠具ｼ悟､ｧ讎よ弍蛻ｫ逧・粋豬∫｢ｰ蟾ｧ蜈域滑荳ｭ髣ｴ邀ｻ隗｣譫占ｿ帑ｺ・ｼ灘ｭ倥ら鴫蝨ｨ BFS 豈剰ｵｰ蛻ｰ荳荳ｪ闃らせ驛ｽ `resolve`縲・
- 鬪瑚ｯ・ｼ啀ixel World 逕ｻ蜃ｺ鬥匁ｬ｡隶ｾ鄂ｮ蜷大ｯｼ・域ｬ｢霑朱｡ｵ縲・ 豁･萓ｧ譬上∽ｸ牙ｼ蜉溯・蜊｡迚・ｼ勲iSans 蟄嶺ｽ難ｼ会ｼ碁ｦ門ｸｧ郤ｦ 40 s・亥性霓ｬ謐｢郛灘ｭ假ｼ峨・
- 驕礼蕗・嗟ibflutter 謇灘魂荳谺｡ `Poll failed: Address family not supported by protocol`・域汾荳ｪ socket 譌剰ｿ泌屓莠・EAFNOSUPPORT・会ｼ檎阜髱｢荳榊女蠖ｱ蜩搾ｼ帛髄蟇ｼ荵句錘逧・ｵ∫ｨ具ｼ域ｸｸ謌冗岼蠖輔∫ｽ醍ｻ懊∬ｴｦ蜿ｷ・芽ｿ俶ｲ｡轤ｹ縲・

## 蠑貅仙㊥螟・

- Apache-2.0・啻LICENSE`縲～NOTICE`縲ょ次逕溷ｱるｻ倩ｮ､蜿ｪ郛・dynarmic・袈nicorn・・PL-2.0・画隼荳ｺ `--features unicorn` 謇咲ｼ悶・
- 蜴ｻ謗我ｻ灘ｺ馴㈹蜀呎ｭｻ逧・ｸｪ莠ｺ JDK 霍ｯ蠕・ｼ啻apk2win.ps1` 蜈育恚 JAVA_HOME・御ｸ肴弍 21+ 譌ｶ蛻ｰ `%USERPROFILE%\.jdks` 驥梧伽縲・
