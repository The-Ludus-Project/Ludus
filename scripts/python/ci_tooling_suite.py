#!/usr/bin/env python3
"""Run the CI initialization, qualification and analysis contract tests."""

import unittest


TEST_MODULES = (
    "test_ci",
    "test_batch_ci",
    "test_batch_evidence",
    "test_batch_replay",
    "test_batch_start",
    "test_batch_outcome",
    "test_develop_health",
    "test_kanban_dependencies",
    "test_quality",
    "test_windows_qualification",
    "test_ray_reference",
    "test_compare_ray_opacity",
    "test_render_power",
    "test_runtime_profile",
    "test_performance_retry",
    "test_pull_request_tests",
    "test_ctest_headroom",
    "test_ctest_shard",
    "test_ctest_rerun_compiler_failures",
    "test_ci_checks",
    # Prebuilt SDK publication for promoted main commits.
    "test_sdk_release",
    # The physical GPU suite device lane that consumes those SDKs.
    "test_gpu_device_lane",
    # The host luslc that browser builds and their CI jobs lower LUSL shaders with.
    "test_host_luslc",
    # Upgrading and rolling back the pinned browser SDK in an existing checkout.
    "test_web_sdk",
    # GPU coverage ledger rows from ctest logs and the uniform capability skip.
    "test_gpu_coverage",
    "test_terrain_layers_trial",
    "test_reference_targets",
    # The generated brushed surfaces and analytic response that qualify World and SDK anisotropy.
    "test_controlled_surfaces",
    # The open-world landscape budget baseline record (docs/architecture/world-budgets.md).
    "test_world_budget_baseline",
    # The planetary terrain PC0 curvature measurement and decision tool (docs/architecture/planetary-terrain.md).
    "test_planetary_curvature_study",
    # The advisory churn review pilot's history extraction and offline reports.
    "test_churn_pilot",
)


if __name__ == "__main__":
    suite = unittest.defaultTestLoader.loadTestsFromNames(TEST_MODULES)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    raise SystemExit(0 if result.wasSuccessful() else 1)
