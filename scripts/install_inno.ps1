# SPDX-License-Identifier: Apache-2.0
# Portable compiler, pinned to the upstream release digest. No file associations.
[CmdletBinding()]
param([string]$Destination = 'build/inno7')
$ErrorActionPreference = 'Stop'
$dest = $PSCmdlet.GetUnresolvedProviderPathFromPSPath($Destination)
$file = Join-Path (Split-Path $dest -Parent) 'innosetup-7.1.1-x64.exe'
New-Item -ItemType Directory -Force -Path (Split-Path $file -Parent) | Out-Null
Invoke-WebRequest -UseBasicParsing -Uri 'https://github.com/jrsoftware/issrc/releases/download/is-7_1_1/innosetup-7.1.1-x64.exe' -OutFile $file
if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne '8a5a6711c3766a6e5fb74f280ba0e3551e719ce94538d901fdbd1f8f9920b3f0') {
    throw 'Unexpected Inno Setup download.'
}
$argsLine = '/CURRENTUSER /PORTABLE=1 /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR="' + $dest + '"'
$process = Start-Process -FilePath $file -ArgumentList $argsLine -WindowStyle Hidden -Wait -PassThru
if ($process.ExitCode -or -not (Test-Path -LiteralPath "$dest\ISCC.exe")) { throw 'Inno Setup compiler installation failed.' }
