#!/usr/bin/env python3
"""Summarize serial native worker loads from journalctl -o cat on stdin."""
import re
import sys
import statistics
from collections import defaultdict

def fields(line):
    return dict(re.findall(r"(\w+)=([^\s]+)",line))

def number(d,k):
    return int(d.get(k,"0"))

def parse(lines):
    timing=queue=storage=None
    records=[]
    for line in lines:
        if "WDS Vulkan NVMe timing:" in line:
            timing=fields(line)
            queue=storage=None
        elif "WDS Vulkan NVMe queue:" in line:
            queue=fields(line)
        elif "WDS Vulkan storage v2:" in line:
            s=fields(line)
            if number(s,"candidate_bytes")>0:
                storage=s
        elif "Roots native load_ms=" in line:
            if timing and queue and storage:
                ms=float(timing["unbuffered_ms"])
                n=number(storage,"unbuffered_bytes")
                cand=number(storage,"candidate_bytes")
                verified=number(storage,"verified_bytes")
                depth=number(queue,"effective_depth")
                chunk=number(queue,"effective_chunk_bytes")
                limit=number(queue,"inflight_limit_bytes")
                budget=number(queue,"inflight_budget_bytes")
                peak=number(queue,"peak_pending_bytes")
                # Old log formats have no explicit budget/peak. Keep
                # throughput visible, but do not call their queue qualified.
                valid=(ms>0 and n==cand and not any(number(storage,k) for k in
                    ("buffered_bytes","edge_bytes","fallback_bytes","shared_memory_bytes",
                     "skipped","unbuffered_failures","buffered_failures")))
                queue_ok=(budget>0 and depth==number(queue,"configured_depth")
                    and chunk==number(queue,"chunk_bytes") and limit<=budget
                    and peak<=limit and peak>0)
                records.append(dict(speed=n/ms/1e6 if ms>0 else 0,storage_ms=ms,
                    native_ms=float(fields(line)["load_ms"]),chunk=chunk//1024,
                    depth=depth,budget=budget//1048576,peak=peak/1048576,
                    verification="verified" if verified==cand else "fast" if verified==0 else "partial",
                    valid=valid,queue_ok=queue_ok))
            timing=queue=storage=None
    return records

def main():
    rows=parse(sys.stdin)
    groups=defaultdict(list)
    for r in rows:
        status="coverage+queue OK" if r["valid"] and r["queue_ok"] else "not qualified"
        print(f'{r["chunk"]} KiB QD{r["depth"]} budget={r["budget"] or "unknown"} MiB '
              f'peak={r["peak"]:.1f} MiB {r["verification"]}: '
              f'{r["speed"]:.3f} GB/s storage={r["storage_ms"]:.1f} ms '
              f'native={r["native_ms"]:.1f} ms [{status}]')
        if r["valid"] and r["queue_ok"] and r["verification"]!="partial":
            groups[(r["chunk"],r["depth"],r["budget"],r["verification"])].append(r)
    for key,rs in groups.items():
        chunk,depth,budget,verify=key
        print(f'Median {chunk} KiB QD{depth}/{budget} MiB {verify} n={len(rs)}: '
              f'{statistics.median(r["speed"] for r in rs):.3f} GB/s; '
              f'{statistics.median(r["native_ms"] for r in rs):.1f} ms native')
    if not rows:print("No complete native load records found.",file=sys.stderr)
    print("Coverage/queue checks are not a token-parity or physical DMA test.",file=sys.stderr)
    return 0 if rows else 1
if __name__=="__main__":raise SystemExit(main())
