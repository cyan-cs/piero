$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$registration=[IO.File]::ReadAllText((Join-Path $repo 'cmake/tests.cmake'))
$groups=[IO.File]::ReadAllText((Join-Path $repo 'cmake/ci_test_groups.cmake'))
$jobNames=@{
  gate='state_gate_mutations'
  # The standalone mutation driver exercises the registered dircache control.
  dircache='dircache'
}
$drivers=@(Get-ChildItem -LiteralPath $PSScriptRoot -Filter 'test_*_mutations.ps1')
$drivers+=Get-Item -LiteralPath (Join-Path $repo 'src/config/test_config_mutations.ps1')
foreach($driverFile in $drivers){
  $suite=$driverFile.BaseName -replace '^test_(.+)_mutations$','$1'
  $script=$driverFile.FullName
  if($suite -ne 'release'){
    $job=if($jobNames.ContainsKey($suite)){$jobNames[$suite]}else{"${suite}_mutations"}
    if($registration -notmatch "NAME\s+$job\s" -or $groups -notmatch "\b$job\b"){
      throw "Missing CTest registration or CI group for $suite"
    }
  }
  $source=[IO.File]::ReadAllText($script)
  foreach($driver in [regex]::Matches($source,'tests/[a-z0-9_]+\.c')){
    if(!(Test-Path -LiteralPath (Join-Path $repo $driver.Value) -PathType Leaf)){
      throw "Missing mutation driver $($driver.Value) in $suite"
    }
  }
  & $script -CheckOnly
}
