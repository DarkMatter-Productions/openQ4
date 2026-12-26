#!/usr/bin/env python3
"""Static checks for the no-macOS-runtime local validation track."""

from __future__ import annotations

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PLAN = "docs/dev/archive/2026-10-18/plans/2026-06-30-apple-support-no-macos-access.md"
DOC = "docs/dev/macos-local-validation-track.md"


def read(relative_path: str) -> str:
    path = ROOT / relative_path
    if not path.is_file():
        raise AssertionError(f"Required file not found: {path}")
    return path.read_text(encoding="utf-8")


def require(haystack: str, needle: str, context: str) -> None:
    if needle not in haystack:
        raise AssertionError(f"Missing {needle!r} in {context}")


def validate_runner_profile() -> None:
    runner = read("tools/validation/openq4_validate.py")

    for token in (
        '"macos-static"',
        "MACOS_STATIC_PROFILE",
        "MACOS_STATIC_SHELL_SYNTAX_FILES",
        "validate_macos_static.sh",
        "openq4-macos-bootstrap.sh",
        "openq4-macos-install-quake4-assets.sh",
        "openq4-macos-sync-build-test.sh",
        "MACOS_STATIC_DRY_RUN_PROFILES",
        "run_macos_static_shell_syntax_checks",
        "run_macos_static_dry_run_profiles",
        "run_macos_static_validation_track",
        '"--skip-python-tests"',
        '"--skip-build"',
        '"--no-install"',
        '"--dry-run"',
        "if args.runtime and host_is_macos()",
        "must not run openQ4 on macOS",
        "Run renderer self-test binaries only on available non-macOS hosts",
        'args.profile == MACOS_STATIC_PROFILE',
    ):
        require(runner, token, "macos-static validation profile")

    for token in (
        "macos_apple_gl21_arb2_corridor.py",
        "macos_metal_bridge.py",
        "macos_package_robustness.py",
        "macos_signoff_archive.py",
        "macos_gamelibs_alignment.py",
        "macos_local_validation_track.py",
    ):
        require(runner, token, "macos-static Python static/policy test set")


def validate_wrappers_and_docs() -> None:
    ps1 = read("tools/validation/validate_macos_static.ps1")
    sh = read("tools/validation/validate_macos_static.sh")
    building = read("BUILDING.md")
    doc = read(DOC)

    for source, context in (
        (ps1, "PowerShell macos-static wrapper"),
        (sh, "POSIX macos-static wrapper"),
    ):
        require(source, "macos-static", context)
        require(source, "openq4_validate.py", context)

    for source, context in (
        (building, "building guide"),
        (doc, "macOS local validation track doc"),
    ):
        require(source, "tools/validation/validate_macos_static.ps1", context)
        require(source, "tools/validation/validate_macos_static.sh", context)
        require(source, "python tools/validation/openq4_validate.py macos-static", context)
        require(source, "does not run openQ4 on macOS", context)
        require(source, "renderer-default-safety-selftest", context)
        require(source, "non-macOS", context)

    for token in (
        "macos_apple_gl21_arb2_corridor.py",
        "macos_signoff_archive.py",
        "macos_metal_bridge.py",
        "macos_package_robustness.py",
        "validate_push.sh --dry-run",
        "validate_pr.sh --dry-run",
        "Synthetic Apple GL 2.1",
        "Synthetic macOS package/archive fixtures",
    ):
        require(doc, token, "macOS local validation track doc coverage")


def validate_phase9_plan_and_release_notes() -> None:
    plan = read(PLAN)
    release_completion = read("docs/dev/release-completion.md")
    release_notes = read("docs/dev/releases/v0.6.5.md")

    for token in (
        "## Phase 9: Local Validation Track",
        "- [x] Run Python static/policy tests on Windows or Linux after plan work changes",
        "- [x] Run renderer self-test binaries only on available non-macOS hosts when the",
        "- [x] Use synthetic driver/capability tests to model Apple GL 2.1 behavior.",
        "- [x] Use archive/package fixture tests with synthetic macOS payloads.",
        "- [x] Use CI/workflow linting and dry-run validation for release matrix changes.",
        "- [x] Do not mark a checkbox complete merely because hosted macOS compiled; this",
        "Phase 9 implementation status",
        "tools/validation/validate_macos_static.ps1",
        "tools/tests/macos_local_validation_track.py",
        "No macOS platform testing is required or claimed for Phase 9.",
        "- [x] No checklist item in this document requires the maintainer to run or test",
    ):
        require(plan, token, "Phase 9 checklist and definition of done")

    for source, context in (
        (release_completion, "release completion notes"),
        (release_notes, "curated release notes"),
    ):
        require(source, "macOS no-runtime validation track", context)
        require(source, "macos-static", context)
        require(source, "synthetic Apple GL 2.1", context)
        require(source, "synthetic macOS package/archive", context)


def validate_workflow_wiring() -> None:
    commit = read(".github/workflows/commit-validation.yml")
    push = read(".github/workflows/push-verification.yml")
    macos_debug = read(".github/workflows/macos-debug.yml")

    for workflow, context in (
        (commit, "commit validation workflow"),
        (push, "push verification workflow"),
    ):
        require(workflow, "tools/tests/macos_local_validation_track.py", context)
        require(workflow, "python tools/tests/macos_local_validation_track.py", context)
        require(workflow, "bash -n tools/validation/validate_macos_static.sh", context)

    require(macos_debug, "python tools/tests/macos_local_validation_track.py", "macOS debug static guards")
    require(macos_debug, "bash -n tools/validation/validate_macos_static.sh", "macOS debug static guards")

    guards = macos_debug.split("- name: Static macOS guards", 1)[1].split("\n      - name:", 1)[0]
    require(guards, "inputs.bridge != 'both' || matrix.bridge == 'opengl'", "shared debug checks")
    require(guards, "inputs.source_checks == 'all'", "full source validation by default")
    require(macos_debug, "inputs.source_checks == 'workflow'", "targeted workflow contract retry")
    require(macos_debug, "python tools/tests/validation_hardening.py", "workflow contract retry")
    require(guards, "openq4_validate.py push --skip-build --no-install", "source validation")
    if macos_debug.count("openq4_validate.py push --skip-build --no-install") != 1:
        raise AssertionError("Debug builds must run the source suite only once per dispatch")
    staged = macos_debug.split("- name: Validate staged payload", 1)[1].split("\n      - name:", 1)[0]
    require(staged, "push --skip-build --skip-python-tests --install --build-dir builddir", "debug payload checks")

    retry = push.split("\n  macos-metal:\n", 1)[1].split("\n  windows-build:", 1)[0]
    require(retry, "github.event_name == 'workflow_dispatch' && inputs.only_jobs == 'macos-metal'", "Metal retry")
    for alias in ("env: *posix-env", "- *macos-metal", "steps: *posix-steps"):
        require(retry, alias, "Metal retry reuses the full push job")
    require(push, "- &macos-metal\n            name: macOS Metal Push Verification", "Metal matrix entry")


def validate_debug_probes() -> None:
    from unittest.mock import patch
    from renderer_validation_matrix import common_args

    with patch("sys.platform", "darwin"):
        modern = common_args(ROOT, "renderer-modern-visible-selftest", "", ROOT, True)
        startup = common_args(ROOT, "tier-auto", "", ROOT, True)
    assert modern[modern.index("r_glTier") + 1] == "gl41"
    assert modern[modern.index("r_glCoreProfileFirst") + 1] == "1"
    assert startup[startup.index("r_glTier") + 1] == "auto" and "r_glCoreProfileFirst" not in startup
    workflow = read(".github/workflows/macos-debug.yml")
    require(workflow, "source tools/validation/macos_vulkan_validation.sh", "Mac validation layer")
    for case in ("renderer-modern-visible-selftest", "renderer-vk-clear-startup"):
        require(workflow, f"inputs.source_checks == 'renderer' && '{case}' ||", "single renderer retry")
    retry = workflow.split("\n  retry-probes:", 1)[1]
    for gate in ("failed renderer renderer-modern-visible-selftest", "failed moltenvk renderer-vk-clear-startup"):
        require(retry, gate, "archived probe selection")
    assert "meson_setup" not in retry


def main() -> None:
    validate_runner_profile()
    validate_wrappers_and_docs()
    validate_phase9_plan_and_release_notes()
    validate_workflow_wiring()
    validate_debug_probes()
    print("macos_local_validation_track: ok")


if __name__ == "__main__":
    main()
