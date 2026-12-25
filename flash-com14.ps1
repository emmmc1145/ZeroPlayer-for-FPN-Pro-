$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    . 'C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1'
    $env:PYTHONUTF8 = '1'
    idf.py -B build build
    if ($LASTEXITCODE -ne 0) { throw 'Build failed; flash cancelled.' }
    idf.py -B build -p COM14 -b 460800 app-flash
    if ($LASTEXITCODE -ne 0) { throw 'Flash failed.' }
} finally { Pop-Location }
