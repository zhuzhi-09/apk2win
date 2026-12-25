# Downloads and unpacks Ubuntu Base 24.04:
#   .\tools\fetch-ubuntu.ps1               arm64 into ubuntu-rootfs/, for wkernel
#   .\tools\fetch-ubuntu.ps1 -Arch amd64   x86_64 into ubuntu-rootfs-amd64/, for x86dbt
# Symlinks inside the tarball are recorded in .wkernel-symlinks.tsv so Windows needs no
# admin privileges or Developer Mode.

param([ValidateSet('arm64', 'amd64')][string]$Arch = 'arm64')
$ErrorActionPreference = 'Stop'

$ver = '24.04.5'
$file = "ubuntu-base-$ver-base-$Arch.tar.gz"
$url = "https://cdimage.ubuntu.com/ubuntu-base/releases/24.04/release/$file"
$expectedSha256 = @{
    arm64 = 'a91d5a93010193712d346d761372b7c9db6dfcf093893161c64ca107f05914f2'
    amd64 = 'e77b6f10c2590cef872b33ee9f635a0e3fd1f57fb074c0e52b5c7f56147a0c86'
}[$Arch]

$root = Split-Path -Parent $PSScriptRoot
$rootfs = Join-Path $root $(if ($Arch -eq 'amd64') { 'ubuntu-rootfs-amd64' } else { 'ubuntu-rootfs' })
New-Item -ItemType Directory -Force -Path $rootfs | Out-Null

$tarPath = Join-Path $rootfs '_tmp.tar.gz'
if (-not (Test-Path $tarPath)) {
    Write-Host "Downloading $url ..."
    $ProgressPreference = 'SilentlyContinue' # Windows PowerShell is many times slower with its progress bar
    Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile "$tarPath.part"
    Move-Item -LiteralPath "$tarPath.part" -Destination $tarPath -Force # only a whole one has the name
}

$actualSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $tarPath).Hash.ToLowerInvariant()
if ($actualSha256 -ne $expectedSha256) {
    Remove-Item -LiteralPath $tarPath -Force -ErrorAction SilentlyContinue
    throw "SHA-256 mismatch: expected $expectedSha256, got $actualSha256"
}
Write-Host "SHA-256 verified: $actualSha256"

$py = @'
import os, shutil, sys, tarfile

tar_path = sys.argv[1]
rootfs = os.path.abspath(sys.argv[2])
amd64 = sys.argv[3] == 'amd64'
symlinks = {}
hardlinks = []

def norm_guest(name):
    p = name.lstrip('./')
    if not p or p == '.':
        return '/'
    return '/' + p.replace('\\', '/')

def safe_host(guest):
    rel = guest.lstrip('/')
    if not rel:
        return rootfs
    parts = [p for p in rel.split('/') if p and p != '.']
    if any(p == '..' for p in parts):
        raise ValueError(f"unsafe path: {guest}")
    if amd64:
        # NTFS has no ':' in names (libc6:amd64.list); x86dbt maps it the way Cygwin does.
        parts = [p.replace(':', '\uf03a') for p in parts]
    return os.path.join(rootfs, *parts)

with tarfile.open(tar_path, 'r:gz') as tf:
    for m in tf.getmembers():
        guest = norm_guest(m.name)
        if guest == '/':
            continue
        host = safe_host(guest)
        if m.isdir():
            os.makedirs(host, exist_ok=True)
        elif m.issym():
            os.makedirs(os.path.dirname(host), exist_ok=True)
            symlinks[guest] = m.linkname
        elif m.islnk():
            hardlinks.append((guest, '/' + m.linkname.lstrip('./')))
        elif m.isreg():
            os.makedirs(os.path.dirname(host), exist_ok=True)
            with tf.extractfile(m) as src, open(host, 'wb') as dst:
                shutil.copyfileobj(src, dst)

for guest, target in hardlinks:
    src = safe_host(target)
    dst = safe_host(guest)
    if os.path.exists(src):
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)

for d in ('tmp', 'root', 'proc', 'dev', 'sys'):
    os.makedirs(os.path.join(rootfs, d), exist_ok=True)

with open(os.path.join(rootfs, 'etc', 'hostname'), 'w', encoding='utf-8', newline='\n') as f:
    f.write('apk2win\n')

with open(os.path.join(rootfs, 'etc', 'motd'), 'w', encoding='utf-8', newline='\n') as f:
    f.write('Welcome to wkernel (zero-virtualization ARM64 Linux on Windows)\n' if not amd64 else
            'Ubuntu x86_64 on Windows (x86dbt)\n')

if amd64:
    # No pseudo terminals yet; without this apt complains that it cannot write its log.
    with open(os.path.join(rootfs, 'etc', 'apt', 'apt.conf.d', '99x86dbt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('Dpkg::Use-Pty "0";\n')

tsv = os.path.join(rootfs, '.wkernel-symlinks.tsv')
with open(tsv, 'w', encoding='utf-8', newline='\n') as f:
    for k in sorted(symlinks):
        f.write(f'{k}\t{symlinks[k]}\n')

print(f'Extracted Ubuntu Base to {rootfs} ({len(symlinks)} symlinks, {len(hardlinks)} hardlinks)')
'@

$python = Get-Command python, python3 -CommandType Application -ErrorAction SilentlyContinue | Where-Object Source -NotLike '*\WindowsApps\*' | Select-Object -First 1 # that one only opens the Store
if (!$python) { throw 'Python 3 is needed to unpack the archive; it is not in PATH.' }
$py | & $python.Source - $tarPath $rootfs $Arch
if ($LASTEXITCODE -ne 0) { throw "Python extraction failed with $LASTEXITCODE" }

Remove-Item -LiteralPath $tarPath -Force
