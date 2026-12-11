param([Parameter(Mandatory=$true)][string]$Source,[Parameter(Mandatory=$true)][string]$RootsSource)
$ErrorActionPreference='Stop'
$path=Join-Path $Source 'src/wds-overlapped-read.h'
$stamp=Join-Path $Source '.roots-large-io-v2'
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
constexpr size_t experimental_max_inflight=256*MiB;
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
    const size_t budget=env_uint("WDS_NVME_INFLIGHT_MIB",64,64,256)*MiB;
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
$s=Replace-Exact $s 'size_t peak_pending=0, effective_depth=0, chunk_bytes=0, peak_ranges=0;' 'size_t peak_pending=0, effective_depth=0, chunk_bytes=0, peak_ranges=0, peak_pending_bytes=0;'
$s=Replace-Exact $s 'size_t next=0, within=0, pending=0, active_regions=0;' 'size_t next=0, within=0, pending=0, active_regions=0, pending_bytes=0;'
$s=Replace-Exact $s 's.active=false; --pending;' 's.active=false; --pending; pending_bytes-=s.size;'
$s=Replace-Exact $s '                    const BOOL ok=ReadFile(file,static_cast<unsigned char *>(r.destination)+within,s.size,nullptr,&s.ov);' @'
                    if (s.size>cfg.budget-pending_bytes) { out.error=ERROR_INVALID_PARAMETER;return abort(); }
                    const BOOL ok=ReadFile(file,static_cast<unsigned char *>(r.destination)+within,s.size,nullptr,&s.ov);
'@
$s=Replace-Exact $s 's.active=true; ++pending; ++out.requests;' 's.active=true; ++pending; ++out.requests; pending_bytes+=s.size;'
$s=Replace-Exact $s 'out.peak_pending=std::max(out.peak_pending,pending);' @'
out.peak_pending=std::max(out.peak_pending,pending);
                        out.peak_pending_bytes=std::max(out.peak_pending_bytes,pending_bytes);
'@
$current=Normalize ([IO.File]::ReadAllText($path))
if($current -cne $upstream -and $current -cne $s){throw 'Unexpected queue header; use a fresh experimental source checkout.'}
if($current -cne $s){[IO.File]::WriteAllText($path,$s,[Text.UTF8Encoding]::new($false))}
# Report the configured cap and observed peak bytes from the actual model
# reader, rather than inferring them from requested queue depth.
$loader=Join-Path $Source 'src/wds-vulkan-bar-loader.cpp'
$original=Normalize ([IO.File]::ReadAllText((Join-Path $RootsSource 'native/llama-vulkan-bar/wds-vulkan-bar-loader.cpp')))
$l=Replace-Exact $original 'effective_chunk=0, inflight_limit_bytes=0;' 'effective_chunk=0, inflight_limit_bytes=0, peak_pending_bytes=0;'
$l=Replace-Exact $l 'inflight_limit_bytes=%zu packed_defaults=%d\n",' 'inflight_limit_bytes=%zu packed_defaults=%d inflight_budget_bytes=%zu peak_pending_bytes=%zu\n",'
$l=Replace-Exact $l 'effective_depth,effective_chunk,inflight_limit_bytes,int(packed_defaults));' 'effective_depth,effective_chunk,inflight_limit_bytes,int(packed_defaults),config.budget,peak_pending_bytes);'
$l=Replace-Exact $l '        effective_depth=std::max(effective_depth,stats.effective_depth);' @'
        effective_depth=std::max(effective_depth,stats.effective_depth);
        peak_pending_bytes=std::max(peak_pending_bytes,stats.peak_pending_bytes);
'@
$currentLoader=Normalize ([IO.File]::ReadAllText($loader))
if($currentLoader -cne $original -and $currentLoader -cne $l){throw 'Unexpected model reader; use the fresh v2 experimental source checkout.'}
if($currentLoader -cne $l){[IO.File]::WriteAllText($loader,$l,[Text.UTF8Encoding]::new($false))}
Set-Content -LiteralPath $stamp -Value 'large-io-v2' -Encoding ascii
Write-Host 'Experimental packed queue v2: up to 64 MiB/read and 256 MiB outstanding; default remains 64 MiB outstanding.'
