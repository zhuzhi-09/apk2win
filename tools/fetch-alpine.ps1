# Downloads and unpacks Alpine Linux aarch64 minirootfs into linux-rootfs/ for wkernel.
# Symlinks inside the tarball are recorded in .wkernel-symlinks.tsv so Windows needs no
# admin privileges or Developer Mode.

$ErrorActionPreference = 'Stop'

$ver = '3.25.0'
$branch = 'v3.25'
$file = "alpine-minirootfs-$ver-aarch64.tar.gz"
$url = "https://dl-cdn.alpinelinux.org/alpine/$branch/releases/aarch64/$file"
$expectedSha256 = 'd5b86450b26f7c28fd3a9384615e5b7054d1fb16addcabd8444478598dfb7672'

$root = Split-Path -Parent $PSScriptRoot
$rootfs = Join-Path $root 'linux-rootfs'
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
    f.write('Welcome to wkernel (zero-virtualization ARM64 Linux on Windows)\n')

tsv = os.path.join(rootfs, '.wkernel-symlinks.tsv')
with open(tsv, 'w', encoding='utf-8', newline='\n') as f:
    for k in sorted(symlinks):
        f.write(f'{k}\t{symlinks[k]}\n')

print(f'Extracted Alpine minirootfs to {rootfs} ({len(symlinks)} symlinks, {len(hardlinks)} hardlinks)')
'@

$python = Get-Command python, python3 -CommandType Application -ErrorAction SilentlyContinue | Where-Object Source -NotLike '*\WindowsApps\*' | Select-Object -First 1 # that one only opens the Store
if (!$python) { throw 'Python 3 is needed to unpack the archive; it is not in PATH.' }
$py | & $python.Source - $tarPath $rootfs
if ($LASTEXITCODE -ne 0) { throw "Python extraction failed with $LASTEXITCODE" }

Remove-Item -LiteralPath $tarPath -Force
