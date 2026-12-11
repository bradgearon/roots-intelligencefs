param([Parameter(Mandatory=$true)][string]$Source,[Parameter(Mandatory=$true)][string]$RootsSource)
$ErrorActionPreference='Stop'
$path=Join-Path $Source 'src/wds-overlapped-read.h'
$stamp=Join-Path $Source '.roots-large-io-v1'
function Normalize([string]$s){return $s.Replace("`r`n","`n")}
$upstream=Normalize ([IO.File]::ReadAllText((Join-Path $RootsSource 'native/windows-nvme-bar/wds-overlapped-read.h')))
function Replace-Exact([string]$s,[string]$old,[string]$new){
    $old=Normalize $old
    $new=Normalize $new
    if(!$s.Contains($old)){throw "Large IO patch anchor missing: $old"}
    return $s.Replace($old,$new)
}
$s=Replace-Exact $upstream 'constexpr size_t max_inflight=64*MiB;' @'
constexpr size_t max_inflight=64*MiB;
constexpr size_t experimental_max_inflight=128*MiB;
constexpr size_t experimental_max_chunk=64*MiB;
'@
$s=Replace-Exact $s '    size_t chunk=MiB;' @'
    size_t chunk=MiB;
    size_t budget=max_inflight;
'@
$s=Replace-Exact $s @'
    const size_t chunk=env_uint("WDS_NVME_CHUNK_KIB",8192,4,16*1024)*1024;
    return {env_uint("WDS_NVME_QUEUE_DEPTH",std::min(max_depth,max_inflight/chunk),1,max_depth),chunk};
'@ @'
    const size_t budget=env_uint("WDS_NVME_INFLIGHT_MIB",64,64,128)*MiB;
    const size_t chunk=env_uint("WDS_NVME_CHUNK_KIB",8192,4,64*1024)*1024;
    return {env_uint("WDS_NVME_QUEUE_DEPTH",std::min(max_depth,budget/chunk),1,max_depth),chunk,budget};
'@
$s=Replace-Exact $s @'
inline size_t bounded_depth(size_t requested,size_t chunk,size_t needed) noexcept {
    return chunk?std::min({requested,max_depth,max_inflight/chunk,needed}):0;
}
'@ @'
inline size_t bounded_depth(size_t requested,size_t chunk,size_t needed,size_t budget=max_inflight) noexcept {
    return chunk && budget>=max_inflight && budget<=experimental_max_inflight
        ?std::min({requested,max_depth,budget/chunk,needed}):0;
}
'@
$s=Replace-Exact $s '            !cfg.chunk || cfg.chunk>16*MiB) {' @'
            !cfg.chunk || cfg.chunk>experimental_max_chunk ||
            cfg.budget<max_inflight || cfg.budget>experimental_max_inflight ||
            cfg.chunk>cfg.budget) {
'@
$s=Replace-Exact $s 'const size_t depth=bounded_depth(cfg.depth,chunk,needed);' 'const size_t depth=bounded_depth(cfg.depth,chunk,needed,cfg.budget);'
$current=Normalize ([IO.File]::ReadAllText($path))
if($current -cne $upstream -and $current -cne $s){throw 'Unexpected queue header; use a fresh experimental source checkout.'}
if($current -cne $s){[IO.File]::WriteAllText($path,$s,[Text.UTF8Encoding]::new($false))}
Set-Content -LiteralPath $stamp -Value 'large-io-v1' -Encoding ascii
Write-Host 'Experimental packed queue: up to 64 MiB/read and 128 MiB outstanding; default remains 64 MiB outstanding.'
