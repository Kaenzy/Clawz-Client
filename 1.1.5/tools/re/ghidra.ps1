param([string]$Script = "Decompile.java", [Parameter(ValueFromRemainingArguments = $true)][string[]]$Addresses)
# Run a Ghidra headless script against the saved MC115 project and print only the script's output.
# Scripts (Decompile.java, Xrefs.java, DecompileRange.java) are in E:\Tools\ghidra_scripts.
$env:MAXMEM = "16G"
$out = & E:\Tools\ghidra_12.1.4_PUBLIC\support\analyzeHeadless.bat E:\Tools\ghidra_projects MC115 -process Minecraft.Windows.exe -noanalysis -readOnly -scriptPath E:\Tools\ghidra_scripts -postScript $Script @Addresses 2>&1
$print = $false
foreach ($line in $out) {
    $l = "$line"
    if ($l -match '^INFO\s+\w+\.java>\s?(.*)$') { $print = $true; $Matches[1] -replace '\s*\(GhidraScript\)\s*$', ''; continue }
    if ($l -match '^(INFO|WARN|ERROR)\s') { $print = $false; continue }
    if ($print) { $l -replace '\s*\(GhidraScript\)\s*$', '' }
}
