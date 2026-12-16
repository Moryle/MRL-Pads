$TOOLCHAIN = if ($env:OO_PS4_TOOLCHAIN) { $env:OO_PS4_TOOLCHAIN } else { "$env:USERPROFILE/.tools/ps4/OpenOrbis/PS4Toolchain" }
$env:OO_PS4_TOOLCHAIN = $TOOLCHAIN
$LLVM_BIN = if ($env:LLVM_BIN) { $env:LLVM_BIN } else { "$env:USERPROFILE/.tools/llvm18/bin" }
$CLANGXX = if (Test-Path "$LLVM_BIN/clang++.exe") { "$LLVM_BIN/clang++.exe" } else { "clang++" }
$LLD = if (Test-Path "$LLVM_BIN/ld.lld.exe") { "$LLVM_BIN/ld.lld.exe" } else { "ld.lld" }
$PROJECT = $PSScriptRoot
$APP_DIR = "$PROJECT/app"
$PYTHON = if (Get-Command python -ErrorAction SilentlyContinue) { (Get-Command python).Source } else { "python" }
$CREATE_FSELF = "$TOOLCHAIN/bin/windows/create-fself.exe"
$PKGTOOL = "$TOOLCHAIN/bin/windows/PkgTool.Core.dll"

$TITLE_ID = "MRYL00001"
$CONTENT_ID = "UP9000-MRYL00001_00-MORYLEFAMILYAPP0"

if (-not (Test-Path "$APP_DIR/obj")) { New-Item -ItemType Directory -Path "$APP_DIR/obj" | Out-Null }
if (-not (Test-Path "$APP_DIR/bin")) { New-Item -ItemType Directory -Path "$APP_DIR/bin" | Out-Null }
if (-not (Test-Path "$PROJECT/bin")) { New-Item -ItemType Directory -Path "$PROJECT/bin" | Out-Null }
if (-not (Test-Path "$APP_DIR/assets/payload")) { New-Item -ItemType Directory -Path "$APP_DIR/assets/payload" | Out-Null }

Write-Host "=== Building MorylePad Daemon Payload ==="
& powershell -ExecutionPolicy Bypass -File "$PROJECT/build_daemon.ps1"
if ($LASTEXITCODE -ne 0) {
    Write-Error "Failed to build daemon payload!"
    exit 1
}
Copy-Item "$PROJECT/bin/morylepad.bin" "$APP_DIR/assets/payload/morylepad.bin" -Force
Write-Host "Copied morylepad.bin to app/assets/payload/morylepad.bin"

Write-Host "=== Synchronizing Version Header ==="
& "$PYTHON" "$PROJECT/scripts/generate_version.py"

Write-Host "=== Generating SFO with make_sfo_app.py ==="
& "$PYTHON" "$APP_DIR/make_sfo_app.py"
if ($LASTEXITCODE -ne 0) {
    Write-Error "Failed to generate param.sfo"
    exit 1
}

$CXXFLAGS = @(
    "--target=x86_64-pc-freebsd12-elf",
    "-fPIC",
    "-funwind-tables",
    "-fno-exceptions",
    "-fno-rtti",
    "-c",
    "-Wall",
    "-O2",
    "-DGRAPHICS_USES_FONT",
    "-isysroot", $TOOLCHAIN,
    "-isystem", "$TOOLCHAIN/include",
    "-isystem", "$TOOLCHAIN/include/c++/v1",
    "-I$APP_DIR/src",
    "-I$APP_DIR/src/common",
    "-I$PROJECT/include"
)

Write-Host "=== Compiling App Sources (no-exceptions, no-rtti) ==="

$srcFiles = @(
    "$APP_DIR/src/main.cpp",
    "$APP_DIR/src/config_manager.cpp",
    "$APP_DIR/src/installer.cpp",
    "$APP_DIR/src/hid_profile.cpp",
    "$APP_DIR/src/pkg_updater.cpp",
    "$APP_DIR/src/ps_background.cpp",
    "$APP_DIR/src/ui.cpp",
    "$APP_DIR/src/common/graphics.cpp",
    "$APP_DIR/src/common/controller.cpp",
    "$APP_DIR/src/common/png.cpp"
)

$objFiles = @()
foreach ($src in $srcFiles) {
    $name = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj = "$APP_DIR/obj/$name.o"
    $objFiles += $obj
    Write-Host "  Compiling $name.cpp -> $name.o"
    & "$CLANGXX" @CXXFLAGS -o $obj $src
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Failed to compile $src"
        exit 1
    }
}

Write-Host "=== Linking ELF ==="
$LDFLAGS = @(
    "-m", "elf_x86_64",
    "-pie",
    "--script", "$TOOLCHAIN/link.x",
    "--eh-frame-hdr",
    "-L$TOOLCHAIN/lib",
    "$TOOLCHAIN/lib/crt1.o"
)

$LIBS = @(
    "-lc",
    "-lkernel",
    "-lc++",
    "-lSceVideoOut",
    "-lSceSysmodule",
    "-lSceFreeType",
    "-lScePad",
    "-lSceUserService",
    "-lSceSystemService",
    "-lSceNet",
    "-lSceNetCtl",
    "-lSceSsl",
    "-lSceHttp"
)

$ELF = "$APP_DIR/bin/app.elf"
$OELF = "$APP_DIR/bin/app.oelf"
$EBOOT = "$APP_DIR/eboot.bin"

& "$LLD" @LDFLAGS @objFiles -o $ELF @LIBS
if ($LASTEXITCODE -ne 0) {
    Write-Error "Failed to link ELF"
    exit 1
}

Write-Host "=== Creating eboot.bin via create-fself ==="
# create-fself stores its -in path inside the eboot, so hand it a path relative
# to the app folder: an absolute one would publish the builder's folder names.
Push-Location "$APP_DIR"
& $CREATE_FSELF -in "bin/app.elf" -out "bin/app.oelf" -eboot "eboot.bin" -paid 0x3800000000000011
$fselfExit = $LASTEXITCODE
Pop-Location
if ($fselfExit -ne 0) {
    Write-Error "Failed to create eboot.bin"
    exit 1
}
Write-Host "eboot.bin created successfully!"

Write-Host "=== Building PKG via PkgTool.Core ==="
Push-Location "$APP_DIR"
& dotnet --roll-forward LatestMajor "$PKGTOOL" pkg_build pkg.gp4 .
if ($LASTEXITCODE -ne 0) {
    Write-Error "Failed to build PKG"
    Pop-Location
    exit 1
}

Write-Host "=== Validating PKG via PkgTool.Core pkg_validate ==="
& dotnet --roll-forward LatestMajor "$PKGTOOL" pkg_validate "$CONTENT_ID.pkg"
if ($LASTEXITCODE -ne 0) {
    Write-Error "PKG validation failed!"
    Pop-Location
    exit 1
}
Pop-Location

if (Test-Path "$PROJECT/bin/morylepad.pkg") { Remove-Item "$PROJECT/bin/morylepad.pkg" -Force }
Copy-Item "$APP_DIR/$CONTENT_ID.pkg" "$PROJECT/bin/MRL_Pads.pkg" -Force
Write-Host "=== Build Complete & Validated! Package ready at bin/MRL_Pads.pkg ==="
