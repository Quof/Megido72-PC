# Ghidra 12.2 headless wrapper: JDK 25 + space-free settings/cache dirs (avoids a Felix OSGi cache error).
# usage: tools\ghidra_headless.ps1 <projectDir> <projectName> [analyzeHeadless args...]
$Root = Split-Path -Parent $PSScriptRoot
$env:JAVA_HOME = Join-Path $Root 'tools\jdk25\jdk-25.0.5.1+2'
$env:XDG_CONFIG_HOME = Join-Path $env:USERPROFILE 'm72_ghidra\cfg'
$env:XDG_CACHE_HOME = Join-Path $env:USERPROFILE 'm72_ghidra\cache'
New-Item -ItemType Directory -Force $env:XDG_CONFIG_HOME, $env:XDG_CACHE_HOME | Out-Null
$bat = Join-Path $Root 'tools\ghidra_12.2_PUBLIC\support\analyzeHeadless.bat'
& $bat @args
