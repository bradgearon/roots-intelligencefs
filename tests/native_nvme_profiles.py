#!/usr/bin/env python3
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest
import importlib.util
root=pathlib.Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location("nvme_report",root/"scripts/native-nvme-report.py")
report=importlib.util.module_from_spec(spec)
spec.loader.exec_module(report)

class Profiles(unittest.TestCase):
    def test_profiles_and_backup(self):
        with tempfile.TemporaryDirectory() as tmp:
            d=pathlib.Path(tmp)
            old=d/"nv-8952f00/bin/Release/roots-native-worker.exe"
            new=d/"nv-47b8a58/bin/Release/roots-native-worker.exe"
            for p in (old,new):
                p.parent.mkdir(parents=True)
                p.touch()
            config=d/"native.json"
            original={"providers":{"vulkan-nvme":{"command":[str(old),"0"],"environment":{"WDS_NVME_TRACE":"1"}}},
                      "models":{"gemma":{"weights":"R:\\model.gguf"}},"needs":{"intelligence.chat":"gemma"}}
            config.write_text(json.dumps(original))
            def run(*args):
                return subprocess.run([sys.executable,str(root/"scripts/update-native-nvme.py"),"--config",str(config),*args],capture_output=True,text=True)
            for profile,depth,budget in (("baseline",4,64),("balanced",8,128),("tuned",16,256)):
                r=run("--profile",profile)
                self.assertEqual(r.returncode,0,r.stderr)
                result=json.loads(config.read_text())
                p=result["providers"]["vulkan-nvme"]
                self.assertEqual(p["command"],[str(new),"4096"])
                self.assertEqual(p["environment"]["WDS_NVME_QUEUE_DEPTH"],str(depth))
                self.assertEqual(p["environment"]["WDS_NVME_INFLIGHT_MIB"],str(budget))
                self.assertEqual(p["environment"]["WDS_NVME_CHUNK_KIB"],"16384")
                self.assertEqual(p["environment"]["WDS_LLAMA_VULKAN_BAR_VERIFY"],"1")
                self.assertEqual(result["models"],original["models"])
            self.assertEqual(run("--profile","tuned","--fast").returncode,0)
            self.assertEqual(json.loads(config.read_text())["providers"]["vulkan-nvme"]["environment"]["WDS_LLAMA_VULKAN_BAR_VERIFY"],"0")
            before=config.read_bytes()
            self.assertNotEqual(run("--profile","tuned","--depth","4").returncode,0)
            self.assertNotEqual(run("--chunk-kib","32768").returncode,0)
            self.assertNotEqual(run("--profile","tuned","--worker",str(old)).returncode,0)
            self.assertEqual(config.read_bytes(),before)
            self.assertEqual(len(list(d.glob("native.json.backup-*"))),4)
    def test_report(self):
        log="""WDS Vulkan NVMe timing: unbuffered_ms=0
WDS Vulkan NVMe queue: requests=0
WDS Vulkan storage v2: candidate_bytes=0
WDS Vulkan NVMe timing: unbuffered_ms=800
WDS Vulkan NVMe queue: configured_depth=16 chunk_bytes=16777216 effective_depth=16 effective_chunk_bytes=16777216 inflight_limit_bytes=268435456 inflight_budget_bytes=268435456 peak_pending_bytes=268435456
WDS Vulkan storage v2: candidate_bytes=4000000000 unbuffered_bytes=4000000000 verified_bytes=0 fallback_bytes=0
Roots native load_ms=1100
"""
        row,=report.parse(log.splitlines())
        self.assertEqual(row["speed"],5)
        self.assertTrue(row["valid"] and row["queue_ok"])
        self.assertFalse(report.parse(log.replace("fallback_bytes=0","fallback_bytes=1").splitlines())[0]["valid"])
        self.assertFalse(report.parse(log.replace("effective_depth=16","effective_depth=8").splitlines())[0]["queue_ok"])
        self.assertFalse(report.parse(log.replace("inflight_budget_bytes=268435456","").splitlines())[0]["queue_ok"])

if __name__=="__main__":unittest.main()
