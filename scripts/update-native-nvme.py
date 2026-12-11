#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Update an existing trusted native-worker catalog without replacing model paths."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import tempfile

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--config",type=Path,default=Path.home()/".config/roots-intelligence/native-worker.json")
    p.add_argument("--provider",default="vulkan-nvme")
    p.add_argument("--worker",type=Path,help="Explicit Linux-visible path to the new Windows executable")
    p.add_argument("--fast",action="store_true",help="Disable optional GPU readback after hardware qualification")
    p.add_argument("--pool-mib",type=int,default=0,help="Explicit bounded idle allocation pool (0 disables)")
    p.add_argument("--chunk-kib",type=int,choices=(1024,2048,4096,8192,16384,32768,65536),default=8192)
    p.add_argument("--depth",type=int,default=None)
    p.add_argument("--large-io",action="store_true",help="Select separately built experimental worker")
    p.add_argument("--inflight-mib",type=int,choices=(64,128,256),default=64)
    a=p.parse_args()
    if not 0<=a.pool_mib<=65536:p.error("pool-mib must be 0..65536")
    if not a.large_io and (a.chunk_kib>16384 or a.inflight_mib!=64):p.error("large requests or a larger budget require --large-io")
    budget=a.inflight_mib*1024
    depth=a.depth if a.depth is not None else min(32,budget//a.chunk_kib)
    if not 1<=depth<=32 or depth*a.chunk_kib>budget:p.error("queue exceeds selected in-flight budget")
    if a.config.is_symlink() or not a.config.is_file():p.error("configuration must be an existing regular file")
    cfg=json.loads(a.config.read_text(encoding="utf-8-sig"))
    provider=cfg["providers"][a.provider]
    old=provider["command"]
    if len(old)>2:p.error("custom provider command: edit manually")
    if a.worker is None:
        # Only rewrite a known IntelligenceFS build directory.
        path,count=re.subn(r"/(?:worker-vulkan-nvme(?:-[0-9a-f]{7})?|(?:nv|li|li2)-[0-9a-f]{7})/", "/li2-8952f00/" if a.large_io else "/nv-8952f00/",old[0],count=1)
        if count!=1:p.error("custom executable path: supply --worker")
        a.worker=Path(path)
    if not a.worker.is_absolute() or not a.worker.is_file():
        p.error(f"new worker not found: {a.worker}; build first or supply --worker")
    provider["command"]=[str(a.worker),str(a.pool_mib)]
    provider.setdefault("environment",{}).update({
        "WDS_LLAMA_VULKAN_BAR":"1",
        "WDS_LLAMA_VULKAN_BAR_VERIFY":"0" if a.fast else "1",
        "WDS_NVME_SECTOR_LAYOUT":"1",
        "WDS_NVME_STREAM":"1",
        "WDS_NVME_PACK_SECTORS":"1",
        "WDS_NVME_COALESCE":"1",
        "WDS_NVME_CHUNK_KIB":str(a.chunk_kib),
        "WDS_NVME_QUEUE_DEPTH":str(depth),
        "WDS_NVME_INFLIGHT_MIB":str(a.inflight_mib),
        "WDS_NVME_METADATA_CACHE":"1",
        "WDS_NVME_TRACE":"0",
    })
    # Keep every model path and capability mapping unchanged. Save rollback
    # without overwriting an earlier backup.
    with tempfile.NamedTemporaryFile(prefix=a.config.name+".backup-",dir=a.config.parent,delete=False) as f:
        backup=Path(f.name)
        with a.config.open("rb") as source:shutil.copyfileobj(source,f)
    tmp=None
    try:
        with tempfile.NamedTemporaryFile(mode="w",encoding="utf-8",dir=a.config.parent,delete=False) as f:
            tmp=Path(f.name);json.dump(cfg,f,indent=2,ensure_ascii=False);f.write("\n")
            f.flush();os.fsync(f.fileno())
        os.replace(tmp,a.config)
    finally:
        if tmp and tmp.exists():tmp.unlink()
    print(f"Updated {a.config}; backup={backup}")
    print(f"Worker={a.worker}; chunk={a.chunk_kib} KiB, QD={depth}, pool={a.pool_mib} MiB, budget={a.inflight_mib} MiB, verify={not a.fast}")
    print("Restart the broker to apply. No model was loaded.")
if __name__=="__main__":main()
