# dev.ps1 <version>: development build + hot reload into the running game of that version. Prints compile errors and the
# injector result; the client log is %LOCALAPPDATA%\Clawz\<version>\clawz.log.
param([Parameter(Mandatory)][string]$Version)
$root = "$PSScriptRoot\..\..\$Version"
$ErrorActionPreference = "Continue"
cmd /c "$root\Dll\build.bat" dev > "$root\Dll\build.log" 2>&1
if ($LASTEXITCODE -ne 0) {
    Select-String -Path "$root\Dll\build.log" -Pattern "error|fatal" | Select-Object -First 30 | ForEach-Object { $_.Line }
    "BUILD FAILED"
    exit 1
}
"build ok"
& (Get-ChildItem "$root\bin\ClawzInjector*.exe").FullName | Out-String
