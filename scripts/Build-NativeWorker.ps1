param(
    [ValidateSet('Vulkan','Cuda','Cpu')][string]$Backend='Vulkan',
    [switch]$Nvme,
    [switch]$LargeIo,
    [switch]$ResidencyCheck,
    [string]$Source,
    [string]$Build,
    [string]$RootsSource,
    [ValidateRange(1,32)][int]$Jobs=4
)
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent
$pin='8642541b255bfb5dc39cd351a178be09013a55d6'
$rootsPin=if($LargeIo){'8952f0063018c0e3b491a99db6fa0a61f2b810cc'}else{'47b8a58d5c988e0aa2dde0a1eed989b1da9eb5ae'}
$rootsShort=$rootsPin.Substring(0,7)
if($Nvme -and $Backend -ne 'Vulkan'){throw 'NVMe requires Vulkan.'}
if($LargeIo -and !$Nvme){throw 'LargeIo requires -Nvme.'}
if($ResidencyCheck -and !$Nvme){throw 'ResidencyCheck requires -Nvme.'}
$flavor=if($Nvme){"nvme-$rootsShort"}else{'stock'}
$root=Join-Path $env:LOCALAPPDATA 'Roots\intelligencefs'
if(!$Source){
    if($LargeIo){$Source=Join-Path $root "llama-li2-$rootsShort"}
    else{$Source=Join-Path $root "llama-b11960-$flavor-source"}
}
# Keep Visual Studio's nested shader-generator FileTracker paths short.
# Sources and the previous working worker remain in their original directories.
if(!$Build){
    if($LargeIo){$Build=Join-Path $root "li2-$rootsShort"}
    elseif($Nvme){$Build=Join-Path $root "nv-$rootsShort"}
    else{$Build=Join-Path $root ("worker-"+$Backend.ToLowerInvariant()+"-"+$flavor)}
}
if($Backend -eq 'Vulkan' -and ([System.IO.Path]::GetFullPath($Build)).Length -gt 65){
    Write-Warning 'Long Vulkan build path can cause MSBuild FTK1011. Use -Build with a short absolute directory if needed.'
}
function Check([string]$msg){if($LASTEXITCODE -ne 0){throw $msg}}
if(!(Test-Path $Source)){
    New-Item -ItemType Directory -Force (Split-Path $Source -Parent)|Out-Null
    git clone --depth 1 --branch b11960 https://github.com/ggml-org/llama.cpp.git $Source
    Check 'Clone failed'
}
$actual=git -C $Source rev-parse HEAD;Check 'Cannot inspect llama.cpp'
if($actual -ne $pin){throw 'Wrong llama.cpp revision; use separate pinned source.'}
$stamp=Join-Path $Source '.roots-intelligencefs-nvme'
if($Nvme){
    if(!$RootsSource){
        $RootsSource=Join-Path $root "roots-nvme-$rootsShort"
        if(!(Test-Path $RootsSource)){
            git clone --no-checkout --filter=blob:none --single-branch --branch feature/windows-native-gds https://github.com/bradgearon/roots.git $RootsSource
            Check 'Roots clone failed'
            git -C $RootsSource checkout --detach $rootsPin
            Check 'Roots checkout failed'
        }
    }
    $actualRoots=git -C $RootsSource rev-parse HEAD;Check 'Cannot inspect Roots'
    if($actualRoots -ne $rootsPin){throw "RootsSource must be at $rootsPin"}
    if(git -C $RootsSource status --porcelain){throw 'RootsSource must be clean.'}
    if(!(Test-Path $stamp)){
        if(git -C $Source status --porcelain){throw 'Use clean source for first patch application.'}
        & (Join-Path $RootsSource 'scripts/Apply-LlamaVulkanBar.ps1') -SourceDir $Source
        Set-Content -LiteralPath $stamp -Value $rootsPin -Encoding ascii
    }elseif((Get-Content $stamp -Raw).Trim() -ne $rootsPin){throw 'Wrong storage adapter stamp.'}
}else{
    if((Test-Path $stamp) -or (git -C $Source status --porcelain)){throw 'Stock build requires clean upstream source.'}
}
if($Nvme){
    $largeStamp=Join-Path $Source '.roots-large-io-v2'
    $oldLargeStamp=Join-Path $Source '.roots-large-io-v1'
    if($LargeIo){
        if(Test-Path $oldLargeStamp){throw 'Use a fresh v2 experimental source directory; the v1 build remains intact.'}
        & (Join-Path $PSScriptRoot 'Apply-LargeNvmeIo.ps1') -Source $Source -RootsSource $RootsSource
    }elseif((Test-Path $largeStamp) -or (Test-Path $oldLargeStamp)){throw 'Experimental source requires -LargeIo; use separate baseline source.'}
}
$large=if($LargeIo){'ON'}else{'OFF'}
$vulkan=if($Backend -eq 'Vulkan'){'ON'}else{'OFF'}
$cuda=if($Backend -eq 'Cuda'){'ON'}else{'OFF'}
$pool=if($Nvme){'ON'}else{'OFF'}
$queueTest=if($Nvme -and !$LargeIo){Join-Path $RootsSource 'native/windows-nvme-bar/overlapped-queue-check.cpp'}else{''}
cmake -S (Join-Path $repo 'native/runtime') -B $Build "-DLLAMA_SOURCE=$Source" "-DGGML_VULKAN=$vulkan" "-DGGML_CUDA=$cuda" "-DROOTS_NVME_POOL=$pool" "-DROOTS_LARGE_IO=$large" "-DROOTS_NVME_QUEUE_TEST_SOURCE=$queueTest" -DGGML_NATIVE=OFF -DBUILD_SHARED_LIBS=ON
Check 'Worker configuration failed'
cmake --build $Build --config Release --target roots-native-worker --parallel $Jobs
Check 'Worker build failed'
if($Nvme -and !$LargeIo){
    cmake --build $Build --config Release --target roots-nvme-queue-check --parallel $Jobs
    Check 'Pinned NVMe queue test build failed'
    $testExe=Join-Path $Build 'bin/Release/roots-nvme-queue-check.exe'
    if(!(Test-Path $testExe)){$testExe=Join-Path $Build 'bin/roots-nvme-queue-check.exe'}
    & $testExe
    Check 'Pinned NVMe queue test failed'
}
if($LargeIo){
    cmake --build $Build --config Release --target roots-large-io-check --parallel $Jobs
    Check 'Large IO queue test build failed'
    $testExe=Join-Path $Build 'bin/Release/roots-large-io-check.exe'
    if(!(Test-Path $testExe)){$testExe=Join-Path $Build 'bin/roots-large-io-check.exe'}
    & $testExe
    Check 'Large IO queue test failed'
}
if($ResidencyCheck){
    cmake --build $Build --config Release --target roots-vulkan-residency-check --parallel $Jobs
    Check 'Residency check build failed'
}
$exe=Join-Path $Build 'bin/Release/roots-native-worker.exe'
if(!(Test-Path $exe)){$exe=Join-Path $Build 'bin/roots-native-worker.exe'}
if(!(Test-Path $exe)){throw 'Worker executable not found'}
if($Nvme){Write-Host "Roots NVMe adapter: $rootsPin"}
Write-Host "Native worker: $exe"
Write-Host 'Keep matching backend DLLs beside it. No llama-server was built.'
