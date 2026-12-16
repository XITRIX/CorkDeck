#!/usr/bin/env python3
"""Exercise GameNative's mixed load ordering in the patched FEX dispatcher."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
core = src / "FEXCore/Source/Interface/Core"
header = (core / "OpcodeDispatcher.h").read_text()
dispatch = (core / "Core.cpp").read_text()
start = dispatch.index("bool BlockInForceTSOValidRange")
assert dispatch.index("ResetMetadataLoadOrder(BlockInForceTSOValidRange)", start) < dispatch.index("SetForceTSO(", start)
for call in ("OrderMetadataLoad(IsTSOEnabled(Class));", "OrderMetadataLoad(AtomicTSO);", "OrderMetadataLoad(false);"):
    assert call in header, call


def method(name):
    start = header.index("  void " + name + "(")
    return header[start:header.index("\n  }", start) + 4]


test = """
#include <cassert>
enum class ForceTSOMode { NoOverride, ForceEnabled, ForceDisabled };
enum class FenceType { Load };
struct Dispatcher {
  int fences = 0;
  bool MetadataPlainLoadPending = false;
  ForceTSOMode ForceTSO = ForceTSOMode::NoOverride;
  void _Fence(FenceType type) { assert(type == FenceType::Load); ++fences; }
""" + method("ResetMetadataLoadOrder") + method("OrderMetadataLoad") + """
};
int main() {
  Dispatcher d;
  d.ResetMetadataLoadOrder(false);
  d.OrderMetadataLoad(false);
  d.OrderMetadataLoad(true);
  assert(d.fences == 0);
  d.ResetMetadataLoadOrder(true);
  d.ForceTSO = ForceTSOMode::ForceEnabled;
  d.OrderMetadataLoad(true);
  d.OrderMetadataLoad(true);
  assert(d.fences == 1);
  d.ForceTSO = ForceTSOMode::ForceDisabled;
  d.OrderMetadataLoad(false);
  d.OrderMetadataLoad(false);
  assert(d.fences == 1);
  d.ForceTSO = ForceTSOMode::ForceEnabled;
  d.OrderMetadataLoad(true);
  d.OrderMetadataLoad(true);
  assert(d.fences == 2);
  d.ResetMetadataLoadOrder(true);
  d.ResetMetadataLoadOrder(false);
  d.OrderMetadataLoad(true);
  assert(d.fences == 2);
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-x", "c++", "-", "-o", "order"],
                   cwd=work, input=test, text=True, check=True)
    subprocess.run(["./order"], cwd=work, check=True)
print("FEX load ordering for mixed metadata, consecutive ordered loads and block reset passed")
