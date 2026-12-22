#!/usr/bin/env python3
"""Exercise the v11 GUI surface reader and range copies without a graphics device."""

from pathlib import Path
import os
import shutil
import subprocess
import tempfile

from filesystem_case_segments import function_body

ROOT = Path(__file__).resolve().parents[2]


def production() -> str:
    source = (ROOT / "src/renderer/GuiModel.cpp").read_text(encoding="utf-8")
    parts = [function_body(source, signature) for signature in (
        "template< class type >\nstatic void R_ReserveGuiModelList(",
        "template< class type >\nstatic void R_AppendGuiRange(",
        "static bool R_IsFiniteGuiDemoDrawVert(",
        "static bool R_IsFiniteGuiDemoColor(",
        "static bool R_RejectGuiModelDemo(",
        "idGuiModel::idGuiModel()",
        "void idGuiModel::AdvanceSurf(",
        "void idGuiModel::Clear(",
        "void idGuiModel::Swap(",
        "bool idGuiModel::ReadSurfacesFromDemo(",
    )]
    # Keep the same limit checks while making exact and over-budget cases small.
    parts[-1] = parts[-1].replace("1 << 20", "12").replace("1 << 21", "24")
    return "\n\n".join(parts)


def main() -> None:
    compiler = next((path for name in ("clang++", "g++", "c++") if (path := shutil.which(name))), None)
    if not compiler:
        raise RuntimeError("A C++17 compiler is required")
    scratch = ROOT / ".tmp"
    scratch.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="gui-demo-", dir=scratch) as folder:
        work = Path(folder)
        (work / "GuiDemo.inc").write_text(production(), encoding="utf-8")
        binary = work / ("gui-demo.exe" if os.name == "nt" else "gui-demo")
        fixture = ROOT / "tools/tests/native/RendererGuiDemoTest.cpp"
        subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-I", str(ROOT), "-I", str(work),
                        str(fixture), "-o", str(binary)], cwd=work, check=True)
        subprocess.run([str(binary)], cwd=work, check=True, timeout=30)


if __name__ == "__main__":
    main()
