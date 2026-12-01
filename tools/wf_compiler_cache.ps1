# Match sccache server errors without treating compiler or linker errors as cache failures.
function Test-WfCacheServerFailure([string]$Output) {
  if ($Output -match '(?im)^(?!sccache: error:).*\b(?:fatal )?error(?: [A-Z]+\d+)?:') {
    return $false
  }
  $startup = '(?im)^sccache: error: (?:Server startup failed|Timed out waiting for server startup|failed to start server process|Connection to server timed out)\b'
  $request = '(?im)^sccache: error: failed to execute compile\r?\n(?:\r?\n)*Caused by:\r?\n\s*(?:\d+: )?'
  $transport = '(?:Failed to send data to or receive data from server|error reading compile response from server|unexpected response from server)\b'
  return $Output -match $startup -or $Output -match ($request + $transport)
}

function Get-WfCompilerCache {
  $cache = (Get-Command sccache -CommandType Application -ErrorAction SilentlyContinue |
    Select-Object -First 1).Source
  if (!$cache) {
    Write-Warning 'sccache is unavailable. Compiling without a cache.'
    return
  }
  $ErrorActionPreference = 'Continue'
  $PSNativeCommandUseErrorActionPreference = $false
  $global:LASTEXITCODE = 1
  $output = & $cache --start-server 2>&1
  if (!$LASTEXITCODE) { return $cache }
  if (($output -join "`n") -match '(?m)^sccache: error: Server startup failed: Address in use\s*$') {
    $global:LASTEXITCODE = 1
    $output = & $cache --show-stats 2>&1
    if (!$LASTEXITCODE) { return $cache }
  }
  $output | ForEach-Object { Write-Host $_ }
  Write-Warning 'The sccache server is unavailable. Compiling without a cache.'
}

function Invoke-WfCMakeBuild([string]$Source, [string]$Build, [string[]]$Options) {
  $ErrorActionPreference = 'Continue'
  $PSNativeCommandUseErrorActionPreference = $false
  $global:LASTEXITCODE = 1
  & cmake --build $Build @Options 2>&1 | Tee-Object -Variable output | ForEach-Object { Write-Host $_ }
  $code = $LASTEXITCODE
  if (!$code) { return $code }

  # Ninja prints each failed command with its own output. A cache failure in
  # one job must not hide a simultaneous compiler or linker failure in another.
  $log = $output -join "`n"
  if (!(Test-WfCacheServerFailure $log)) { return $code }
  $blocks = $log -split '(?m)^FAILED:[^\r\n]*(?:\r?\n|$)'
  if ($blocks.Count -lt 2) { return $code }
  foreach ($block in $blocks[1..($blocks.Count - 1)]) {
    if (!(Test-WfCacheServerFailure $block)) { return $code }
  }

  Write-Warning 'The sccache server failed during the build. Compiling without a cache.'
  Remove-Item Env:\PIERO_COMPILER_CACHE -ErrorAction SilentlyContinue
  $global:LASTEXITCODE = 1
  & cmake -S $Source -B $Build '-DCMAKE_C_COMPILER_LAUNCHER:STRING=' 2>&1 |
    ForEach-Object { Write-Host $_ }
  if ($LASTEXITCODE) { return $LASTEXITCODE }
  $global:LASTEXITCODE = 1
  & cmake --build $Build @Options 2>&1 | ForEach-Object { Write-Host $_ }
  return $LASTEXITCODE
}
