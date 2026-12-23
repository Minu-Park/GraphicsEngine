"""Shared helpers for the Linux and Windows RHI-only validation lanes."""

import os
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

REPO_ROOT = Path(__file__).resolve().parents[2]
ROSTER = Path(__file__).with_name("rhi-tests.txt")
QT_VERSION = "6.12.0"

PROBE = "GeNativeViewerValueProbe"
DRAW_CORE = "GraphicsRhiDrawCoreTests"
PROBE_IDENTITY = "One actual Viewer backend for this process: RHI"
TEST_CLASSES = {
    PROBE: "ExperimentalNativeViewerValueProbe",
    DRAW_CORE: "GraphicsRhiDrawCoreTests",
}

# One witness list for both lanes. Every row must pass in the QtTest report.
WITNESSES = {
    PROBE: (
        "startupSelectorPinsOneProductBackend()",
        "fileCapabilityControlsTheActualViewerOpenAndSave()",
        "scalarImageReadsTheActuallySubmittedFrame(parallel)",
        "scalarImageReadsTheActuallySubmittedFrame(perspective)",
        "derivedRangeReadsOriginalCalibrationAndRejectsAMaskedHole(parallel)",
        "derivedRangeReadsOriginalCalibrationAndRejectsAMaskedHole(perspective)",
        "detachedRangeDrawsAfterDetachNewFrameAndAttachBack()",
        "refitsClipDepthWithoutChangingTheCurrentPose()",
        "largeRangeOffsetsPreserveLocalGeometryAndExactSamples(surface)",
        "largeRangeOffsetsPreserveLocalGeometryAndExactSamples(point-cloud)",
        "orbitRefitsClipDepthForAFlatRange(first-frame)",
        "orbitRefitsClipDepthForAFlatRange(after-live-bounds-change)",
        "perspectiveDollyRefitsClipDepthAfterAnExplicitCamera()",
        "directGeometryPicksFrontOriginalVertex(point cloud)",
        "directGeometryPicksFrontOriginalVertex(triangle mesh)",
    ),
    DRAW_CORE: (
        "meshVertexPickReturnsOriginalSample()",
        "pointCloudPickReturnsOriginalSample()",
        "calibratedRangeSurfacePickReturnsOriginalSample()",
        "scalarImagePickReturnsOriginalPixel()",
        "stagedFrameIsNotPickableUntilSubmitted()",
        "resetGraphicsOnNewDeviceRedrawsWithoutResubmitting()",
        "workerPackingObservesCancellation()",
        "surfaceAppearance()",
    ),
}

# Explicitly allowed platform-dependent probe skips of the manual Linux script on
# an Xvfb software display. Every other skipped row fails the lane.
ALLOWED_PROBE_SKIPS = frozenset((
    "rhiMinimizedWindowSettlesAndRestoreDrawsNewestContent",
    "liveStreamFinishesWhileMinimizedAndAfterRestore",
    "rhiEmbeddedWidgetSettlesWhileMinimized",
    "rhiEmbeddedWidgetSettlesWhileCovered",
    "rhiReparentedAncestorSettlesInSecondWindow",
    "liveStreamFinishesWhileCoveredAndAfterUncover",
))

# Report file (executable) -> (QtTest class, method) rows that must pass.
REQUIRED_QT_ROWS = {
    "GraphicsEngineGeometryPreviewTests": (
        ("GraphicsGeometryPreviewTests", "meshProjectsToAutomaticGridWithRainbowRange"),
    ),
    "GraphicsEngineImageViewBackendRoiTests": (
        ("ImageViewBackendRoiTests", "packedBayerKeepsFixedPixelsAtPreviewThreshold"),
    ),
    "GraphicsEngineSceneFileLoaderTests": (
        ("GraphicsSceneFileLoaderTests", "scalarTiffTypesAndByteOrderAreExact"),
    ),
    DRAW_CORE: (("GraphicsRhiDrawCoreTests", "surfaceAppearance"),),
}
PROBE_MESSAGES = {
    "image": "2D viewport pixels verified for both revisions",
    "surface": "Calibrated surface geometry and RHI framebuffer verified for both revisions",
}
XVFB_PREFIX = ("xvfb-run", "-a", "-s", "-screen 0 1280x1024x24 -nolisten tcp")

# The device lines of the Qt 6.12 D3D11 and Vulkan backends (qrhid3d11.cpp, qrhivulkan.cpp).
# Each selection line follows directly after the line of the selected device.
D3D11_ADAPTER = re.compile(
    r"^.*qt\.rhi\.general: Adapter \d+: '([^'\r\n]+)' "
    r"\(vendor 0x([0-9a-f]+) device 0x[0-9a-f]+ flags 0x([0-9a-f]+)\)\r?\n"
    r"[^\r\n]*qt\.rhi\.general:\s+using this adapter\s*$",
    re.MULTILINE | re.IGNORECASE,
)
D3D11_SELECTED = re.compile(r"^.*qt\.rhi\.general:\s+using this adapter\s*$", re.MULTILINE)
VULKAN_DEVICE = re.compile(
    r"^.*qt\.rhi\.general: Physical device \d+: '([^'\r\n]+)' \d+\.\d+\.\d+ "
    r"\(api \d+\.\d+\.\d+ vendor 0x[0-9a-f]+ device 0x[0-9a-f]+ type (\d+)\)\r?\n"
    r"[^\r\n]*qt\.rhi\.general:\s+using this physical device\s*$",
    re.MULTILINE | re.IGNORECASE,
)
VULKAN_SELECTED = re.compile(
    r"^.*qt\.rhi\.general:\s+using this physical device\s*$", re.MULTILINE)
VULKAN_CPU_DEVICE = 4  # VK_PHYSICAL_DEVICE_TYPE_CPU
SKIP = re.compile(r"^SKIP\s*:\s*([A-Za-z_]\w*)::([^\s(]+)(?:\([^)]*\))?")


def expected_tests():
    return [
        line.strip() for line in ROSTER.read_text(encoding="utf-8").splitlines()
        if line.strip() and not line.lstrip().startswith("#")
    ]


def tests(backend):
    return {
        PROBE: (TEST_CLASSES[PROBE], PROBE_IDENTITY, WITNESSES[PROBE]),
        DRAW_CORE: (TEST_CLASSES[DRAW_CORE],
                    f"GraphicsRhiDrawCoreTests backend {backend}", WITNESSES[DRAW_CORE]),
    }


def run(*args, capture=False, env=None, timeout=None, cwd=None):
    command = tuple(str(argument) for argument in args)
    display = subprocess.list2cmdline(command) if os.name == "nt" else " ".join(command)
    print("+", display, flush=True)
    return subprocess.run(
        command, cwd=REPO_ROOT if cwd is None else cwd, check=True, env=env, text=True,
        encoding="utf-8", errors="replace",
        stdout=subprocess.PIPE if capture else None, timeout=timeout,
    ).stdout


def check_registration(expected, names):
    """Require every listed test. A change may add tests, but never drop one."""
    duplicates = sorted({name for name in names if names.count(name) > 1})
    missing = sorted(set(expected) - set(names))
    if duplicates or missing:
        raise ValueError(f"CTest registration: missing={missing}, duplicates={duplicates}")
    added = sorted(set(names) - set(expected))
    if added:
        print(f"Tests not in the required list yet; they must pass as well: {added}", flush=True)


def check_results(cases, registered):
    """Require exactly one unskipped pass for every registered test, listed or new."""
    names = [case.attrib["name"] for case in cases]
    if sorted(names) != sorted(registered):
        raise ValueError(
            f"CTest results do not match the registration: missing={sorted(set(registered) - set(names))}, "
            f"unexpected={sorted(set(names) - set(registered))}, got {len(names)} of {len(registered)}"
        )
    for case in cases:
        if any(case.find(tag) is not None for tag in ("skipped", "failure", "error")):
            raise ValueError(f"CTest did not pass: {case.attrib['name']}")


def test_labels(test):
    for prop in test.get("properties", []):
        if prop.get("name") == "LABELS":
            return set(prop.get("value", []))
    return set()


def registered_names(registry):
    return [test["name"] for test in registry["tests"]]


def native_display_names(registry):
    return {
        test["name"] for test in registry["tests"]
        if "native-display" in test_labels(test)
    }


def check_registry(registry, expected, excluded_prefixes=("GeWorkbench",)):
    """Check the RHI tree registry and return the offscreen CTest names."""
    names = [
        name for name in registered_names(registry)
        if not any(name.startswith(prefix) for prefix in excluded_prefixes)
    ]
    check_registration(expected, names)
    native = native_display_names(registry) & set(names)
    if native != {PROBE}:
        # The lanes run only the probe on the native display and leave this label out
        # of the offscreen run, so any other test with the label would never run.
        raise ValueError(
            f"Only {PROBE} must have the native-display label, got {sorted(native)}")
    return [name for name in names if name not in native]


def skip_rows(text):
    rows = []
    for line in text.splitlines():
        if not (line.startswith("SKIP ") or line.startswith("SKIP:")):
            continue
        match = SKIP.match(line)
        rows.append((match.group(1), match.group(2)) if match else None)
    return rows


def selected_adapters(text, device, selection, expected):
    selected = device.findall(text)
    if not selected or len(selected) != len(selection.findall(text)):
        raise ValueError(f"Expected every RHI device to log its selected adapter: {expected}")
    return selected


def verify_adapters(text, adapter, context):
    if adapter == "warp":
        selected = selected_adapters(text, D3D11_ADAPTER, D3D11_SELECTED, "D3D11 WARP")
        if any(int(vendor, 16) != 0x1414 or not (int(flags, 16) & 0x2)
               for _, vendor, flags in selected):
            raise ValueError(
                f"Expected explicitly selected Microsoft D3D11 software adapter (WARP): {context}"
            )
    elif adapter == "lavapipe":
        selected = selected_adapters(
            text, VULKAN_DEVICE, VULKAN_SELECTED, "Vulkan on Mesa lavapipe")
        if any(int(device_type) != VULKAN_CPU_DEVICE
               or not any(token in name.lower() for token in ("llvmpipe", "lavapipe"))
               for name, device_type in selected):
            raise ValueError(
                f"Expected Mesa lavapipe Vulkan adapter "
                f"({', '.join(name for name, _ in selected)}): {context}"
            )
    else:
        raise ValueError(f"Unknown adapter policy: {adapter}")
    return {device[0] for device in selected}


def verify_rhi_log(name, text, *, test_class, identity, witnesses, adapter,
                   allowed_skips=()):
    qt = re.escape(QT_VERSION)
    config = rf"^Config: Using QtTest library {qt}, Qt {qt}(?:[ \t]|$)"
    if not re.search(config, text, re.MULTILINE) or identity not in text:
        raise ValueError(f"Missing pinned Qt or production RHI identity: {name}")
    totals = re.findall(r"^Totals: (\d+) passed, 0 failed, (\d+) skipped", text, re.MULTILINE)
    if len(totals) != 1 or int(totals[0][0]) < len(witnesses) + 2:
        raise ValueError(f"{name} failed, skipped or ran fewer rows than required")
    skipped = int(totals[0][1])
    rows = skip_rows(text)
    allowed = set(allowed_skips)
    if skipped == 0 and not rows:
        pass
    elif not allowed:
        raise ValueError(f"{name} failed, skipped or ran fewer rows than required")
    else:
        if len(rows) != skipped:
            raise ValueError(f"{name} skip rows do not match its skipped total")
        for row in rows:
            if row is None:
                raise ValueError(f"Unexpected skipped RHI row in {name}")
            row_class, method = row
            if row_class != test_class or method not in allowed:
                raise ValueError(f"Unexpected skipped RHI row in {name}: {row_class}::{method}")
            print(f"Allowed {name} skip: {row_class}::{method}", flush=True)
    for witness in witnesses:
        if not re.search(rf"^PASS\s*: {re.escape(test_class)}::" + re.escape(witness) + r"\s*$",
                         text, re.MULTILINE):
            raise ValueError(f"Missing passing RHI witness: {witness}")
    return verify_adapters(text, adapter, name)


def verify_named_report(xml, texts, names, *, tests_map, adapter,
                        allowed_skips=None, context="RHI"):
    cases = list(ET.fromstring(xml).iter("testcase"))
    if (sorted(case.get("name") for case in cases) != sorted(names)
            or any(case.find(tag) is not None for case in cases
                   for tag in ("failure", "error", "skipped"))):
        raise ValueError(f"Missing or unsuccessful actual {context} CTest")
    allowed = allowed_skips or {}
    adapters = set()
    for name in names:
        test_class, identity, witnesses = tests_map[name]
        adapters |= verify_rhi_log(
            name, texts[name], test_class=test_class, identity=identity,
            witnesses=witnesses, adapter=adapter,
            allowed_skips=allowed.get(name, ()))
    return ", ".join(sorted(adapters))


def check_witnesses(reports, required=None):
    for executable, rows in (REQUIRED_QT_ROWS if required is None else required).items():
        path = reports / f"{executable}.txt"
        if not path.is_file():
            raise ValueError(f"Missing QtTest report: {executable}")
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        for test_class, method in rows:
            witness = f"{test_class}::{method}("
            passed = [line for line in lines
                      if line.startswith("PASS") and witness in line]
            skipped = [line for line in lines
                       if line.startswith("SKIP") and witness in line]
            if len(passed) != 1 or skipped:
                raise ValueError(f"Missing passing QtTest witness: {executable}::{witness}")
            print(passed[0], flush=True)


def print_skips(reports):
    skips = [line for file in sorted(reports.glob("*.txt"))
             for line in file.read_text(encoding="utf-8", errors="replace").splitlines()
             if line.startswith("SKIP ") or line.startswith("SKIP:")]
    print(f"QtTest row skips (not claimed as verification): {len(skips)}", flush=True)
    for skip in skips:
        print(skip, flush=True)


def run_workbench_probe(executable, mode, env, *, adapter=None, prefix=(), timeout=60):
    quit_ms = "25000" if mode == "surface" else "15000"
    command = (
        *prefix, str(executable), "--verify-pixels", mode, "--quit-after-ms", quit_ms,
    )
    print("+", subprocess.list2cmdline(command), flush=True)
    probe_env = dict(env)
    # Qt suppresses qInfo on Windows when a GUI process has no console window.
    probe_env.setdefault("QT_FORCE_STDERR_LOGGING", "1")
    result = subprocess.run(
        command, cwd=Path(executable).parent, env=probe_env, text=True,
        encoding="utf-8", errors="replace", stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, timeout=timeout,
    )
    print(result.stdout.encode(sys.stdout.encoding or "utf-8", errors="replace").decode(
        sys.stdout.encoding or "utf-8", errors="replace"), flush=True)
    if result.returncode != 0:
        raise ValueError(f"{mode} Workbench pixel probe failed: {result.returncode}")
    if PROBE_MESSAGES[mode] not in result.stdout:
        raise ValueError(f"{mode} Workbench pixel probe did not report its strict verification")
    if mode == "surface":
        if not adapter:
            raise ValueError("Surface Workbench probe requires an adapter policy")
        verify_adapters(result.stdout, adapter, f"Workbench {mode} probe")
    return result.stdout
