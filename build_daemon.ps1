$TOOLCHAIN = if ($env:OO_PS4_TOOLCHAIN) { $env:OO_PS4_TOOLCHAIN } else { "$env:USERPROFILE/.tools/ps4/OpenOrbis/PS4Toolchain" }
$env:OO_PS4_TOOLCHAIN = $TOOLCHAIN
$LLVM_BIN = if ($env:LLVM_BIN) { $env:LLVM_BIN } else { "$env:USERPROFILE/.tools/llvm18/bin" }
$CLANG = if (Test-Path "$LLVM_BIN/clang.exe") { "$LLVM_BIN/clang.exe" } else { "clang" }
$LLD = if (Test-Path "$LLVM_BIN/ld.lld.exe") { "$LLVM_BIN/ld.lld.exe" } else { "ld.lld" }
$PROJECT = $PSScriptRoot
$PYTHON = if (Get-Command python -ErrorAction SilentlyContinue) { (Get-Command python).Source } else { "python" }
$CREATE_FSELF = "$TOOLCHAIN/bin/windows/create-fself.exe"
$DAEMON_DIR = "$PROJECT/daemon"

if (-not (Test-Path "$DAEMON_DIR/obj")) { New-Item -ItemType Directory -Path "$DAEMON_DIR/obj" | Out-Null }
if (-not (Test-Path "$PROJECT/bin")) { New-Item -ItemType Directory -Path "$PROJECT/bin" | Out-Null }

Write-Host "=== Synchronizing Version Header ==="
& "$PYTHON" "$PROJECT/scripts/generate_version.py"

$CFLAGS = @(
    "--target=x86_64-pc-freebsd12-elf",
    "-fPIC",
    "-funwind-tables",
    "-fno-delete-null-pointer-checks",
    "-c",
    "-Wall",
    "-isysroot", $TOOLCHAIN,
    "-isystem", "$TOOLCHAIN/include",
    "-isystem", "$TOOLCHAIN/include/orbis/_types",
    "-I$DAEMON_DIR/include",
    "-I$PROJECT/include",
    "-D__PS4__",
    "-D__ORBIS__"
)

Write-Host "=== Compiling MorylePad Daemon Sources ==="

$srcFiles = @(
    "$DAEMON_DIR/src/daemon_syscalls.c",
    "$DAEMON_DIR/src/main.c",
    "$DAEMON_DIR/src/vpad.c",
    "$DAEMON_DIR/src/usb_driver.c",
    "$DAEMON_DIR/src/config.c",
    "$DAEMON_DIR/src/log.c",
    "$DAEMON_DIR/src/controller_detect.c",
    "$DAEMON_DIR/src/audio_probe.c",
    "$DAEMON_DIR/src/translator.c",
    "$DAEMON_DIR/src/generic_hid.c",
    "$DAEMON_DIR/src/bt_driver.c"
)

$objFiles = @()
foreach ($f in $srcFiles) {
    $name = [System.IO.Path]::GetFileNameWithoutExtension($f)
    $obj = "$DAEMON_DIR/obj/$name.o"
    $objFiles += $obj
    Write-Host "  Compiling $name.c -> daemon/obj/$name.o"
    & "$CLANG" @CFLAGS -o $obj $f
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Failed to compile $f"
        exit 1
    }
}
Write-Host "All daemon sources compiled OK"

Write-Host "=== Linking MorylePad Daemon ELF ==="
$LDFLAGS = @(
    "-m", "elf_x86_64",
    "-pie",
    "--script", "$TOOLCHAIN/link.x",
    "--eh-frame-hdr",
    "-L$TOOLCHAIN/lib"
)

$LIBS = @(
    "-lc",
    "-lkernel"
)

$ELF = "$PROJECT/bin/morylepad.elf"
$BIN = "$PROJECT/bin/morylepad.bin"

& "$LLD" @LDFLAGS -o $ELF @objFiles @LIBS
if ($LASTEXITCODE -ne 0) {
    Write-Error "Failed to link daemon ELF!"
    exit 1
}
Write-Host "Daemon ELF linked OK"

Write-Host "=== Preparing Payload Files ==="
if (Test-Path $CREATE_FSELF) {
    Copy-Item $ELF $BIN -Force
} else {
    Copy-Item $ELF $BIN -Force
}

Write-Host "=== Build Complete! Generated bin/morylepad.elf and bin/morylepad.bin ==="
