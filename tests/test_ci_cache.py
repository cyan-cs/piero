"""Cache misses, verified hits, tampering and single-source compile routing."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(sys.platform == 'win32', 'Windows PowerShell cache helpers')
class CacheTests(unittest.TestCase):
    def setUp(self):
        parent = ROOT / 'out/ci-cache-tests'
        parent.mkdir(parents=True, exist_ok=True)
        self.folder = Path(tempfile.mkdtemp(dir=parent)).resolve()

    def run_ps(self, body, *arguments):
        script = self.folder / 'driver.ps1'
        script.write_text("param([string]$Repo,[string]$Directory)\n"
                          "$ErrorActionPreference='Stop'\n" + body, encoding='utf-8-sig')
        result = subprocess.run(['powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass',
                                 '-File', str(script), str(ROOT), str(self.folder), *arguments],
                                capture_output=True, env={k: v for k, v in os.environ.items()
                                                         if k != 'PIERO_COMPILER_CACHE'})
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors='replace'))
        return json.loads(result.stdout.decode().split('RESULT_JSON:')[-1])

    def test_miss_downloads_hit_verifies_and_corruption_is_rejected(self):
        digest = hashlib.sha256(b'release fixture').hexdigest()
        result = self.run_ps("""
. (Join-Path $Repo 'tools/wf_download.ps1')
$script:downloads=0
function Invoke-WebRequest($Uri,$OutFile,[switch]$UseBasicParsing){
 $script:downloads++
 [IO.File]::WriteAllText($OutFile,'release fixture')
}
$archive=Join-Path $Directory 'release.tar.zst'
Get-WfVerifiedDownload 'https://example.invalid/release' $archive 'DIGEST' | Out-Null
Get-WfVerifiedDownload 'https://example.invalid/release' $archive 'DIGEST' | Out-Null
[IO.File]::WriteAllText($archive,'damaged')
$rejected=$false
try {Get-WfVerifiedDownload 'https://example.invalid/release' $archive 'DIGEST' | Out-Null}
catch {$rejected=$_.Exception.Message -like '*checksum mismatch*'}
'RESULT_JSON:'+ (ConvertTo-Json -Compress @{downloads=$script:downloads;rejected=$rejected})
""".replace('DIGEST', digest))
        self.assertEqual(result, {'downloads': 1, 'rejected': True})

    def test_cache_wraps_each_source_but_never_linking_and_compile_failure_stops(self):
        # The fixture logs arguments, avoiding network or an installed sccache.
        (self.folder / 'compiler.ps1').write_text("""
$args | ConvertTo-Json -Compress | Add-Content -LiteralPath $env:PROBE_CALLS
if($args -contains $env:PROBE_FAIL_SOURCE){$global:LASTEXITCODE=17}else{$global:LASTEXITCODE=0}
""", encoding='utf-8-sig')
        (self.folder / 'cache.ps1').write_text("""
$compiler=$args[0]
$forward=@($args | Select-Object -Skip 1)
if($forward -notcontains '/c'){throw 'Link command entered the compiler cache'}
if($env:PROBE_CACHE_DOWN){
 'sccache: error: Server startup failed'
 'ServerBusy: Egress is over the account limit.'
 $global:LASTEXITCODE=1
 return
}
& $compiler @forward
""", encoding='utf-8-sig')
        result = self.run_ps("""
. (Join-Path $Repo 'tools/p0/wf_compile.ps1')
$compiler=Join-Path $Directory 'compiler.ps1'
$env:PIERO_COMPILER_CACHE=Join-Path $Directory 'cache.ps1'
$env:PROBE_CALLS=Join-Path $Directory 'calls.jsonl'
$a=Join-Path $Directory 'same.c'
$b=Join-Path $Directory 'nested/same.c'
$arguments=@('/nologo','/MDd','/DTEST',"/Fo$Directory/",('/Fe'+(Join-Path $Directory 'test.exe')),$a,$b,'/link','library.lib')
$ok=Invoke-WfMutationBuild $compiler $arguments $Directory
$calls=[IO.File]::ReadAllLines($env:PROBE_CALLS)
$env:PROBE_CALLS=Join-Path $Directory 'failed-calls.jsonl'
$env:PROBE_FAIL_SOURCE=$b
$failed=Invoke-WfMutationBuild $compiler $arguments $Directory
$failureCalls=@(Get-Content -LiteralPath $env:PROBE_CALLS)
$env:PROBE_CALLS=Join-Path $Directory 'fallback-calls.jsonl'
$env:PROBE_CACHE_DOWN='1'
$fallbackFailed=Invoke-WfMutationBuild $compiler $arguments $Directory
$fallbackCalls=@(Get-Content -LiteralPath $env:PROBE_CALLS)
$cacheDisabled=!$env:PIERO_COMPILER_CACHE
$cacheErrorLogged=(Get-Content -LiteralPath (Join-Path $Directory 'build.log') -Raw) -match 'Egress is over'
$env:PROBE_CALLS=Join-Path $Directory 'recovered-calls.jsonl'
Remove-Item Env:PROBE_FAIL_SOURCE
$env:PIERO_COMPILER_CACHE=Join-Path $Directory 'cache.ps1'
$recovered=Invoke-WfMutationBuild $compiler $arguments $Directory
$recoveredCalls=[IO.File]::ReadAllLines($env:PROBE_CALLS)
'RESULT_JSON:'+ (ConvertTo-Json -Depth 5 -Compress @{
 ok=$ok;failed=$failed;calls=$calls;failure_calls=$failureCalls.Count
 fallback_failed=$fallbackFailed;fallback_calls=$fallbackCalls.Count
 cache_disabled=$cacheDisabled;cache_error_logged=$cacheErrorLogged
 recovered=$recovered;recovered_calls=$recoveredCalls
})
""")
        self.assertEqual((result['ok'], result['failed'], result['failure_calls']), (0, 17, 2))
        a, b, link = [json.loads(call) for call in result['calls']]
        self.assertIn('/MDd', a)
        self.assertIn('/DTEST', b)
        self.assertTrue(any(x.endswith('0-same.obj') for x in a))
        self.assertTrue(any(x.endswith('1-same.obj') for x in b))
        self.assertNotIn('/c', link)
        self.assertIn('library.lib', link)
        self.assertEqual(sum(x.endswith('.obj') for x in link), 2)
        self.assertEqual((result['fallback_failed'], result['fallback_calls']), (17, 2))
        self.assertTrue(result['cache_disabled'])
        self.assertTrue(result['cache_error_logged'])
        self.assertEqual(result['recovered'], 0)
        self.assertEqual([json.loads(call) for call in result['recovered_calls']], [a, b, link])

    def test_publication_falls_back_only_for_cache_failures(self):
        for name in ('validate_publication.ps1', 'wf_compiler_cache.ps1'):
            shutil.copyfile(ROOT / 'tools' / name, self.folder / name)
        (self.folder / 'wf_toolchain.ps1').write_text('function Initialize-WfToolchain {}')
        (self.folder / 'wf_vs.ps1').write_text("""
function Find-WfVisualStudio { '.' }
function Find-WfNinja { 'ninja.exe' }
function Find-WfCompiler { 'clang-cl.exe' }
""")
        (self.folder / 'sccache.cmd').write_text("""
@echo off
if not "%CACHE_CASE%"=="startup" exit /b 0
echo sccache: error: Server startup failed 1>&2
echo ServerBusy: Egress is over the account limit. 1>&2
exit /b 1
""".lstrip())
        result = self.run_ps("""
$env:PATH="$Directory;$env:SystemRoot/System32"
function cmake {
 if($args[0] -eq '-S'){
  $setting=@($args | Where-Object {$_ -like '-DCMAKE_C_COMPILER_LAUNCHER:STRING=*'})
  if($setting.Count -ne 1){throw 'Missing explicit CMake launcher setting'}
  $global:cacheProbeLauncher=($setting[0] -split '=',2)[1]
  if([bool]$global:cacheProbeLauncher -ne [bool]$env:PIERO_COMPILER_CACHE){throw 'Launcher and environment disagree'}
  $global:cacheProbeCalls+='configure:'+([bool]$global:cacheProbeLauncher)
  $global:LASTEXITCODE=0
  return
 }
 if($args[0] -ne '--build'){throw 'Unexpected CMake command'}
 $global:cacheProbeCalls+='build:'+([bool]$global:cacheProbeLauncher)
 $global:LASTEXITCODE=0
 if($global:cacheProbeLauncher -and $env:CACHE_CASE -in 'build','mixed','uncached_error','ctest_error','request_error','connect_error'){
  'FAILED: [code=1] a.obj'
  'sccache clang-cl.exe /c a.c'
  if($env:CACHE_CASE -eq 'request_error'){
   'sccache: error: failed to execute compile'
   ''
   'Caused by:'
   '    0: Failed to send data to or receive data from server'
   '    1: connection reset'
  } elseif($env:CACHE_CASE -eq 'connect_error'){
   'sccache: error: Connection to server timed out: connection refused'
  } else {
   'sccache: error: Server startup failed'
   'ServerBusy: Egress is over the account limit.'
  }
  $global:LASTEXITCODE=1
 }
 if($env:CACHE_CASE -eq 'mixed' -or (!$global:cacheProbeLauncher -and $env:CACHE_CASE -eq 'uncached_error')){
  'FAILED: [code=1] b.obj'
  'clang-cl.exe /c b.c'
  'b.c(1): error C2143: syntax error'
  $global:LASTEXITCODE=1
 }
}
function python {
 if($args[1] -ne 'inventory' -or $args[3] -ne 'core'){throw 'CTest inventory changed'}
 $global:cacheProbeCalls+='inventory'
 $global:LASTEXITCODE=0
}
function ctest {
 if($args -notcontains '^ci-group-core$' -or $args -notcontains '--output-junit'){throw 'CTest arguments changed'}
 $global:cacheProbeCalls+='ctest:'+([bool]$env:PIERO_COMPILER_CACHE)
 $global:LASTEXITCODE=[int]($env:CACHE_CASE -eq 'ctest_error')
}
$cases=@{}
foreach($case in 'no_cache','healthy','startup','build','mixed','uncached_error','ctest_error','request_error','connect_error'){
 $global:cacheProbeCalls=@()
 $env:CACHE_CASE=$case
 $env:PIERO_COMPILER_CACHE='stale-launcher'
 $failure=''
 try {
  & (Join-Path $Directory 'validate_publication.ps1') -CompilerCache:($case -ne 'no_cache') -TestGroup core `
   -BuildDirectory (Join-Path $Directory $case) -JUnit (Join-Path $Directory "$case.xml")
 } catch {$failure=$_.Exception.Message}
 $cases[$case]=@{calls=$global:cacheProbeCalls;failure=$failure}
}
'RESULT_JSON:'+ (ConvertTo-Json -Depth 6 -Compress $cases)
""")
        cached = ['configure:True', 'inventory', 'build:True']
        uncached = ['configure:False', 'inventory', 'build:False']
        fallback = cached + ['configure:False', 'build:False']
        self.assertEqual(result['healthy'], {'calls': cached + ['ctest:True'], 'failure': ''})
        self.assertEqual(result['startup'], {'calls': uncached + ['ctest:False'], 'failure': ''})
        self.assertEqual(result['no_cache'], result['startup'])
        self.assertEqual(result['build'], {'calls': fallback + ['ctest:False'], 'failure': ''})
        self.assertEqual(result['request_error'], result['build'])
        self.assertEqual(result['connect_error'], result['build'])
        self.assertEqual(result['mixed'], {'calls': cached, 'failure': 'Build failed'})
        self.assertEqual(result['uncached_error'], {'calls': fallback, 'failure': 'Build failed'})
        self.assertEqual(result['ctest_error']['calls'], fallback + ['ctest:False'])
        self.assertIn('CTest failed', result['ctest_error']['failure'])


if __name__ == '__main__':
    unittest.main()
