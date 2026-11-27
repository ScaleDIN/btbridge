# Runs idf.py using the ESP-IDF 5.5.5 that PlatformIO already installed on this PC.
# Usage (from repo root):  powershell -File tools\idf.ps1 build
#                          powershell -File tools\idf.ps1 menuconfig
$ErrorActionPreference = 'Stop'
$pio  = Join-Path $env:USERPROFILE '.platformio'
$esp  = Join-Path $env:USERPROFILE '.espressif'
# Junction to %USERPROFILE%\.platformio\packages\framework-espidf: the bt component's linker fragment path
# breaks if the user-profile path contains a space. Recreate with:  mklink /J C:\Users\Public\esp-idf-5.5.5 <that folder>
$env:IDF_PATH            = 'C:\Users\Public\esp-idf-5.5.5'
if (-not (Test-Path $env:IDF_PATH)) { $env:IDF_PATH = Join-Path $pio 'packages\framework-espidf' }
$env:IDF_TOOLS_PATH      = $esp
$env:IDF_PYTHON_ENV_PATH = Join-Path $esp 'python_env\idf5.5_py3.14_env'
$env:ESP_ROM_ELF_DIR     = Join-Path $esp 'tools\esp-rom-elfs\20241011'
$env:IDF_COMPONENT_MANAGER = '1'
# A global XTENSA_GNU_CONFIG (left by another tool) conflicts with IDF's -mdynconfig; drop it for this process.
Remove-Item Env:XTENSA_GNU_CONFIG -ErrorAction SilentlyContinue
$env:PATH = @(
    (Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts'),
    # Junction to %USERPROFILE%\.espressif\tools\xtensa-esp-elf\esp-14.2.0_20260121\xtensa-esp-elf.
    # The gcc wrapper breaks when its own path contains a space (user profile), so use a space-free alias.
    # Recreate with:  mklink /J C:\Users\Public\xtensa-esp-elf-14.2.0 <that folder>
    'C:\Users\Public\xtensa-esp-elf-14.2.0\bin',
    (Join-Path $esp 'tools\cmake\3.30.2\bin'),
    (Join-Path $esp 'tools\ninja\1.12.1'),
    (Join-Path $env:IDF_PATH 'tools'),
    $env:PATH
) -join ';'
$py = Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe'
$fw = Join-Path (Split-Path $PSScriptRoot -Parent) 'firmware'
& $py (Join-Path $env:IDF_PATH 'tools\idf.py') -C $fw @args
exit $LASTEXITCODE
