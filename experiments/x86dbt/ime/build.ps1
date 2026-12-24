# Builds the input method for Android into <Out>\x86dbt-ime.apk. The key that signs it is made once, in .cache.
param([string]$Out = (Join-Path $PSScriptRoot '..\out'))
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if (-not $A2W) { . (Join-Path $repo 'tools\env.ps1') }
$tools = $A2W.BuildTools
$platform = Join-Path (Split-Path (Split-Path $tools)) 'platforms\android-35\android.jar'
$work = Join-Path $Out 'ime'
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Force "$work\cls", (Join-Path $repo '.cache') | Out-Null
function Step($exe) { & $exe @args; if ($LASTEXITCODE) { throw "$exe failed" } }
$key = Join-Path $repo '.cache\x86dbt-ime.jks'
if (-not (Test-Path $key)) { cmd /c "`"$(Join-Path $A2W.JdkBin 'keytool.exe')`" -genkeypair -keystore `"$key`" -storepass android -keypass android -alias ime -keyalg RSA -keysize 2048 -validity 20000 -dname CN=x86dbt 2>nul"; if ($LASTEXITCODE) { throw 'keytool failed' } }
Step "$tools\aapt2.exe" compile --dir "$PSScriptRoot\res" -o "$work\res.zip"
Step "$tools\aapt2.exe" link -I $platform --manifest "$PSScriptRoot\AndroidManifest.xml" -o "$work\a.apk" "$work\res.zip"
Step (Join-Path $A2W.JdkBin 'javac.exe') --release 17 -nowarn -cp $platform -d "$work\cls" @(Get-ChildItem -Recurse -Filter *.java "$PSScriptRoot\src" | ForEach-Object { $_.FullName })
Step "$tools\d8.bat" --min-api 34 --lib $platform --output $work @(Get-ChildItem -Recurse -Filter *.class "$work\cls" | ForEach-Object { $_.FullName })
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open("$work\a.apk", 'Update')
[void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$work\classes.dex", 'classes.dex')
$zip.Dispose()
Step "$tools\zipalign.exe" -f 4 "$work\a.apk" "$work\b.apk"
Step "$tools\apksigner.bat" sign --ks $key --ks-pass pass:android --out "$Out\x86dbt-ime.apk" "$work\b.apk"
