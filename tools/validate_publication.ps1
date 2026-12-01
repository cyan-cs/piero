# Local development validation only. Never publishes, sweeps fixtures or changes gates.
param(
  [ValidateSet('clang','msvc')][string]$Toolchain = 'clang',
  [ValidateSet('Debug','Release')][string]$Configuration = 'Release',
  [switch]$Sanitize,
  [switch]$Analyze,
  [switch]$CompilerCache,
  [switch]$BuildOnly,
  [switch]$SafeOnly,
  [string]$JUnit,
  [string]$BuildDirectory = 'out/pub-clang',
  [ValidateRange(1,64)][int]$BuildJobs = 6, # lower both on a machine short of memory
  [ValidateRange(1,64)][int]$TestJobs = 2,
  [ValidateSet('core','integration','mutation-a','mutation-b','mutation-state','crash-recovery')][string]$TestGroup
)
$ErrorActionPreference = 'Stop'
if ($TestGroup -and ($SafeOnly -or $BuildOnly)) { throw 'TestGroup requires a full run of the selected group' }
if ($TestGroup -eq 'crash-recovery') { $TestJobs = 1 }
. (Join-Path $PSScriptRoot 'wf_toolchain.ps1')
Initialize-WfToolchain
. (Join-Path $PSScriptRoot 'wf_vs.ps1')
. (Join-Path $PSScriptRoot 'wf_compiler_cache.ps1')
$ninja = Find-WfNinja (Find-WfVisualStudio)
$compiler = Find-WfCompiler $Toolchain
$compiler = $compiler.Replace('\', '/')
$cachePath = Join-Path $BuildDirectory 'CMakeCache.txt'
if (Test-Path -LiteralPath $cachePath) {
  $cached = Select-String -LiteralPath $cachePath -Pattern '^CMAKE_C_COMPILER:[^=]+=(.+)$'
  if ($cached) {
    $previous = $cached.Matches[0].Groups[1].Value.Replace('\', '/')
    if ([IO.Path]::IsPathRooted($previous)) {
      if (![string]::Equals($previous, $compiler, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Compiler differs from the existing build. Use a fresh build directory.'
      }
      # Preserve CMake's spelling/case to avoid needless compiler-cache resets.
      $compiler = $previous
    }
  }
}
if ($Sanitize -and $Toolchain -ne 'clang') { throw 'Sanitizers require clang-cl' }
Remove-Item Env:\PIERO_COMPILER_CACHE -ErrorAction SilentlyContinue
$launcher = ''
if ($CompilerCache) {
  $launcher = [string](Get-WfCompilerCache)
  if ($launcher) { $env:PIERO_COMPILER_CACHE = $launcher }
}
$args0 = @('-S','.', '-B',$BuildDirectory, '-G','Ninja',
  "-DCMAKE_MAKE_PROGRAM=$ninja", "-DCMAKE_C_COMPILER=$compiler",
  "-DCMAKE_C_COMPILER_LAUNCHER:STRING=$launcher",
  "-DCMAKE_BUILD_TYPE=$Configuration", "-DWF_SANITIZE=$($Sanitize.IsPresent.ToString().ToUpper())",
  "-DWF_ANALYZE=$($Analyze.IsPresent.ToString().ToUpper())")
& cmake @args0
if ($LASTEXITCODE) { throw 'Configure failed' }
if ($TestGroup) {
  & python (Join-Path $PSScriptRoot 'ci_test_groups.py') inventory $BuildDirectory $TestGroup
  if ($LASTEXITCODE) { throw 'CTest inventory validation failed' }
}
$buildExit = Invoke-WfCMakeBuild . $BuildDirectory @('-j', $BuildJobs)
if ($buildExit) { throw 'Build failed' }
if (!$BuildOnly) {
  $testArgs = @('--test-dir', $BuildDirectory, '--output-on-failure', '-j', $TestJobs)
  if ($JUnit) { $testArgs += @('--output-junit', [IO.Path]::GetFullPath($JUnit)) }
  if ($SafeOnly) { $testArgs += @('-L', 'non-destructive') }
  if ($TestGroup) { $testArgs += @('-L', "^ci-group-$TestGroup$") }
  & ctest @testArgs
  if ($LASTEXITCODE) { throw 'CTest failed; preserve evidence and report FAIL' }
}
