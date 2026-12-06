#!/usr/bin/env python3
"""Run the proximity alert report benchmarks and save a shareable ZIP."""

import argparse
import hashlib
import json
import math
import os
import platform
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path
from urllib.error import URLError
from urllib.request import ProxyHandler, build_opener


ROOT = Path(__file__).resolve().parents[1]
PROFILE = "OpenFHE 1.6.1 BinFHE MEDIUM"
PROFILE_HANDSHAKE = "OpenFHE-1.6.1-BinFHE-MEDIUM"
REPORT_CASES = ("demo", "boundaries", "boundary-noise", "step-test", "outside", "moving-victim")
TIMING_FIELDS = ("evaluation_ms", "total_ms")

# The UI sets the frame time, stage and progress together during render().
BROWSER_PROBE = """
() => {
  const get = id => document.getElementById(id);
  const progress = get('progress');
  const benchmark = { started: null, frames: [], error: null };
  window.proximityBenchmark = benchmark;
  get('play').addEventListener('click', () => {
    benchmark.started = performance.now();
  }, { capture: true, once: true });
  new MutationObserver(() => {
    if (benchmark.started === null) return;
    const stage = get('status').dataset.stage;
    if (stage === 'error') {
      benchmark.error = get('error').textContent || '평가 실패';
      return;
    }
    const count = progress.value;
    if (!count || count === benchmark.frames.at(-1)?.completed) return;
    benchmark.frames.push({
      completed: count,
      elapsed_ms: performance.now() - benchmark.started,
      sample_ms: Math.round(parseFloat(get('frame-time').textContent) * 1000),
      stage,
      victim_visible: get('victim').textContent !== '비공개',
      response_directions_visible: !get('directions').hidden
    });
  }).observe(get('status'), { attributes: true, attributeFilter: ['data-stage'] });
}
"""


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def command_output(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def hardware():
    cpu = platform.processor()
    os_version = platform.release()
    if sys.platform == "darwin":
        cpu = command_output("sysctl", "-n", "machdep.cpu.brand_string")
        os_version = platform.mac_ver()[0]
    elif sys.platform == "linux":
        try:
            os_version = platform.freedesktop_os_release().get("PRETTY_NAME", os_version)
        except OSError:
            pass
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if line.startswith("model name"):
                cpu = line.partition(":")[2].strip()
                break
    return {
        "cpu": cpu or platform.machine(),
        "logical_cpus": os.cpu_count(),
        "architecture": platform.machine(),
        "os": platform.system(),
        "kernel": platform.release(),
        "os_version": os_version,
        "python": platform.python_version(),
    }


def build_metadata(build):
    prefixes = ("CMAKE_BUILD_TYPE:", "CMAKE_GENERATOR:", "CMAKE_CXX_COMPILER:",
                "CMAKE_CXX_FLAGS:", "CMAKE_CXX_FLAGS_RELEASE:", "FETCHCONTENT_SOURCE_DIR_OPENFHE:",
                "WITH_OPENMP:", "NATIVE_SIZE:", "WITH_NATIVEOPT:")
    settings = {}
    for line in (build / "CMakeCache.txt").read_text().splitlines():
        if line.startswith(prefixes):
            key, value = line.split("=", 1)
            settings[key.split(":")[0]] = value
    if settings.get("CMAKE_BUILD_TYPE") != "Release":
        raise ValueError("CMake Release 빌드를 사용하세요.")
    openfhe = Path(settings.get("FETCHCONTENT_SOURCE_DIR_OPENFHE") or build / "_deps/openfhe-src")
    return {"cmake": command_output("cmake", "--version").splitlines()[0],
            "compiler": command_output(settings["CMAKE_CXX_COMPILER"], "--version").splitlines()[0],
            "openfhe_commit": command_output("git", "-C", str(openfhe), "rev-parse", "HEAD")
            if (openfhe / ".git").exists() else None,
            "cache": settings}


def select_cases(mode):
    catalog = {case["id"]: case for case in read_json(ROOT / "scenarios/index.json")}
    step = catalog["step-test"]
    samples = step["offender"]["samples_m"]
    offsets = [[120 + 11 * i, -210 + 7 * i] for i in range(len(samples))]
    catalog["moving-victim"] = {
        **step, "id": "moving-victim", "title": "원점 밖에서 이동하는 피해자",
        "description": "두 위치를 같은 양만큼 이동시켜 급변 입력과 상대 거리를 맞춘다.",
        "source": "급변 입력을 프레임별로 평행이동한 합성 좌표",
        "victim": {"samples_m": offsets},
        "offender": {"samples_m": [[x + dx, y + dy] for (x, y), (dx, dy) in zip(samples, offsets)]},
    }
    if mode == "smoke":
        return [{
            **step, "id": "benchmark-smoke", "title": "벤치마크 실행 확인",
            "duration_ms": 3000, "offender": {"samples_m": [samples[i] for i in (0, 1, 2, 3)]},
        }]
    cases = [catalog[case] for case in REPORT_CASES]
    if mode == "extended":
        cases.append({**catalog["demo"], "id": "demo-1s", "title": "강남 도로 접근 1초 표본", "sample_ms": 1000})
        noisy = catalog["boundary-noise"]
        cases.append({**noisy, "id": "boundary-clean-paired", "title": "잡음 경계의 무잡음 대조", "sigma_m": 0})
        for sigma in (3, 10):
            for seed in (224, 225, 226):
                if (sigma, seed) != (3, 224):
                    cases.append({**noisy, "id": f"noise-{sigma}m-{seed}", "title": f"경계 잡음 {sigma}m 시드 {seed}",
                                  "sigma_m": sigma, "seed": seed})
    return cases


@contextmanager
def logged_process(command, log, env):
    with log.open("w", encoding="utf-8") as stream:
        process = subprocess.Popen(command, cwd=ROOT, env=env, stdout=stream,
                                   stderr=subprocess.STDOUT, start_new_session=True)
        try:
            yield process
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()


def run_logged(command, log, env, timeout):
    start = time.monotonic()
    with logged_process(command, log, env) as process:
        exit_code = process.wait(timeout=timeout)
    if exit_code:
        raise RuntimeError(f"{command[0]} 종료 코드 {exit_code}. 로그 {log}")
    return (time.monotonic() - start) * 1000


def prepare_inputs(output, cases, existing, env, timeout):
    config = output / "config"
    shutil.copytree(ROOT / "scenarios", config)
    write_json(config / "index.json", cases)
    inputs = output / "inputs"
    if existing:
        # Copy the run's actual CSVs so hosts and standard libraries use identical input bytes.
        shutil.copytree(existing, inputs)
    else:
        run_logged(["./scripts/run", "generate", str(config / "index.json"), str(inputs)],
                   output / "generate.log", env, timeout)
    hashes = {}
    for case in cases:
        case_id = case["id"]
        generated = inputs / "verification" / case_id / "generation.json"
        if read_json(generated) != case:
            raise ValueError(f"재사용한 {case_id} 입력의 설정이 현재 실험 계획과 다릅니다.")
        for directory, filename in (("private", "victim_gps.csv"), ("public", "offender_gps.csv"),
                                    ("verification", "truth.csv")):
            path = inputs / directory / case_id / filename
            hashes[path.relative_to(inputs).as_posix()] = sha256(path)
    write_json(output / "input-sha256.json", hashes)


def summarize_times(values):
    ordered = sorted(values)
    return {
        "mean_ms": statistics.fmean(ordered),
        "p50_ms": ordered[math.ceil(0.50 * len(ordered)) - 1],
        "p95_ms": ordered[math.ceil(0.95 * len(ordered)) - 1],
        "max_ms": ordered[-1],
    }


def verify_case(case, repeat, output, env, timeout):
    case_id = case["id"]
    name = f"{case_id}-{repeat:02}"
    path = output / "verify" / name
    elapsed = run_logged(["./scripts/run", "verify", case_id, str(path.with_suffix(".html"))],
                         path.with_suffix(".log"), env, timeout)
    if PROFILE_HANDSHAKE not in path.with_suffix(".log").read_text(encoding="utf-8"):
        raise ValueError(f"{name}의 암호 프로필이 예상과 다릅니다.")
    raw = read_json(path.with_suffix(".json"))
    frames = raw["frames"]
    interval = case.get("sample_ms", 1000)
    if raw["id"] != case_id or [frame["t_ms"] for frame in frames] != list(range(0, case["duration_ms"] + 1, interval)):
        raise ValueError(f"{name} 시나리오 또는 프레임 시각 불일치")
    decisions = [(row["t_ms"], row["disclosed"], row["server_100m"]) for row in frames]
    for row in frames:
        if (row["disclosed"] != row["reference_1km"]
                or bool(row["server_100m"]) != row["reference_100m"]
                or (row["server_100m"] is not None) != row["disclosed"]):
            raise ValueError(f"{name} 프레임 {row['t_ms']}의 판정 불일치")
    disclosed = sum(row["disclosed"] for row in frames)
    if case_id == "outside" and disclosed:
        raise ValueError("outside 시나리오에서 피해자 위치가 공개됐습니다.")
    total_times = [row["total_ms"] for row in frames]
    summary = {
        "scenario": case_id, "repeat": repeat, "frame_count": len(frames),
        "sample_interval_ms": interval, "disclosed_count": disclosed,
        "urgent_count": sum(row["server_100m"] is True for row in frames),
        "command_elapsed_ms": elapsed, "verification": raw["summary"],
        "timing": {field: summarize_times([row[field] for row in frames]) for field in TIMING_FIELDS},
        "frames_within_ms": {str(limit): sum(value <= limit for value in total_times)
                             for limit in sorted({1000, 8000, interval})},
        "serial_frames_per_second": len(frames) * 1000 / sum(total_times),
    }
    return summary, decisions


def wait_for_server(base, process):
    opener = build_opener(ProxyHandler({}))
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline and process.poll() is None:
        try:
            with opener.open(f"{base}/api/state", timeout=1) as response:
                if json.load(response)["phase"] == "ready":
                    return
        except (URLError, TimeoutError):
            time.sleep(0.1)
    raise RuntimeError("관제 서버가 준비되지 않았습니다. browser/*.log를 확인하세요.")


def measure_browser(browser, case_id, repeat, decisions, output, env, timeout):
    path = output / "browser" / f"{case_id}-{repeat:02}"
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    base = f"http://127.0.0.1:{port}"
    started = time.monotonic()
    expected_stages = ["urgent" if urgent else "response" if disclosed else "normal"
                       for _, disclosed, urgent in decisions]
    with logged_process(["./scripts/run", "serve", str(port)], path.with_suffix(".log"), env) as process:
        wait_for_server(base, process)
        startup_ms = (time.monotonic() - started) * 1000
        page = browser.new_page(viewport={"width": 1440, "height": 1050})
        errors = []
        try:
            page.on("pageerror", lambda error: errors.append(str(error)))
            page.route("https://tile.openstreetmap.org/**", lambda route: route.abort())
            page.goto(base)
            page.wait_for_function("() => !document.querySelector('#play').disabled")
            if page.locator("#scenario").input_value() != case_id:
                page.locator("#scenario").select_option(case_id)
                page.wait_for_function("() => !document.querySelector('#play').disabled")
            page.evaluate(BROWSER_PROBE)
            page.locator("#play").click()
            page.wait_for_function(
                "count => !!window.proximityBenchmark.error || "
                "window.proximityBenchmark.frames.at(-1)?.completed === count",
                arg=len(decisions), timeout=timeout * 1000,
            )
            captured = page.evaluate("window.proximityBenchmark")
            state = page.request.get(f"{base}/api/state").json()
        finally:
            page.close()
    first = {}
    for frame in captured["frames"]:
        first.setdefault(frame["stage"], frame)
    record = {
        "scenario": case_id, "repeat": repeat, "chromium": browser.version,
        "map_tiles": "blocked", "server_ready_ms": startup_ms,
        "frames": captured["frames"], "first_stage": first,
        "server_events": state["events"], "server_phase": state["phase"],
        "page_errors": errors, "ui_error": captured["error"],
    }
    write_json(path.with_suffix(".json"), record)
    if errors or captured["error"] or state["phase"] != "ended" or state["scenario"]["id"] != case_id:
        raise ValueError(f"브라우저 재생 오류를 확인하세요. {path.with_suffix('.json')}")
    for frame in record["frames"]:
        index = frame["completed"] - 1
        sample, disclosed, _ = decisions[index]
        entry = disclosed and (not index or not decisions[index - 1][1])
        if (frame["stage"], frame["sample_ms"], frame["victim_visible"], frame["response_directions_visible"]) != (
                expected_stages[index], sample, disclosed, entry):
            raise ValueError(f"검증기와 브라우저 프레임이 일치하지 않습니다. {path.with_suffix('.json')}")
    for stage in set(expected_stages):
        if stage not in first or first[stage]["completed"] != expected_stages.index(stage) + 1:
            raise ValueError(f"{stage} 최초 표시 프레임을 관측하지 못했습니다. {path.with_suffix('.json')}")
    return {
        "scenario": case_id, "repeat": repeat, "server_ready_ms": startup_ms,
        "observed_frames": len(record["frames"]), "last_frame_elapsed_ms": record["frames"][-1]["elapsed_ms"],
        "first_stage": first,
    }


def summarize_repeats(result, primary):
    grouped = {}
    for field in TIMING_FIELDS:
        for metric in ("p50_ms", "p95_ms", "max_ms", "mean_ms"):
            grouped[f"{field}.{metric}"] = [run["timing"][field][metric]
                                            for run in result["verify"] if run["scenario"] == primary]
    for stage in ("normal", "response", "urgent"):
        grouped[f"display.{stage}"] = [run["first_stage"][stage]["elapsed_ms"] for run in result["browser"]
                                        if stage in run["first_stage"]]
    grouped["display.server_ready"] = [run["server_ready_ms"] for run in result["browser"]]
    return {metric: {"runs": len(values), "min_ms": min(values), "median_ms": statistics.median(values),
                     "max_ms": max(values)}
            for metric, values in grouped.items() if values}


def write_summary(output, result):
    write_json(output / "summary.json", result)
    info = result["metadata"]
    text = ["# 근접 경보 벤치마크", "", f"실행 상태 **{result['status']}**",
            f"장비 {info.get('hardware', {}).get('cpu', '미확인')} · {PROFILE}",
            f"소스 {info.get('commit', '미확인')} · 프로필 {info['mode']}", ""]
    if result["status"] != "complete":
        text += [f"중단 사유 `{result.get('error', '미완료')}`", ""]
    text += ["## 검증기", "",
             "| 시나리오 | 회차 | 전체 / 공개 / 긴급 | OpenFHE p50 / p95 / 최대 (초) | 프레임 p50 / p95 / 최대 (초) | 1초 / 8초 내 프레임 수 | 격자 불일치 1km / 100m | 참거리 오탐·미탐 1km / 100m |",
             "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for run in result["verify"]:
        timing = [" / ".join(f"{run['timing'][field][key] / 1000:.3f}"
                             for key in ("p50_ms", "p95_ms", "max_ms")) for field in TIMING_FIELDS]
        counts = f"{run['frame_count']} / {run['disclosed_count']} / {run['urgent_count']}"
        limits = run["frames_within_ms"]
        v = run["verification"]
        text.append(f"| {run['scenario']} | {run['repeat']} | {counts} | {timing[0]} | {timing[1]} | "
                    f"{limits['1000']} / {limits['8000']} | {v['disclosure_mismatches']} / {v['emergency_mismatches']} | "
                    f"{v['fp_1km']}·{v['fn_1km']} / {v['fp_100m']}·{v['fn_100m']} |")
    text += ["", "## 브라우저에서 재생 클릭 후 최초 표시까지", "",
             "| 회차 | 처음 평상시 (초) | 처음 1km 대응 (초) | 처음 100m 긴급 (초) | 마지막 프레임 (초) |",
             "| ---: | ---: | ---: | ---: | ---: |"]
    for run in result["browser"]:
        stages = [run["first_stage"].get(key) for key in ("normal", "response", "urgent")]
        times = " | ".join(f"{stage['elapsed_ms'] / 1000:.3f}" if stage else "—" for stage in stages)
        text.append(f"| {run['repeat']} | {times} | {run['last_frame_elapsed_ms'] / 1000:.3f} |")
    text += ["", "## 대표 시나리오의 실행별 최소 · 중앙값 · 최대", "",
             "| 지표 | 실행 수 | 최소 / 중앙값 / 최대 (초) |", "| --- | ---: | ---: |"]
    for field, values in result["primary_repeats"].items():
        times = " / ".join(f"{values[key] / 1000:.3f}" for key in ("min_ms", "median_ms", "max_ms"))
        text.append(f"| {field} | {values['runs']} | {times} |")
    (output / "summary.md").write_text("\n".join(text) + "\n", encoding="utf-8")


def run_suite(args, output, result, chromium):
    build = args.build_dir.resolve()
    env = dict(os.environ, PROXIMITY_BUILD_DIR=str(build), PROXIMITY_DATA_DIR=str(output / "inputs"))
    print(f"Release 빌드 · 결과 폴더 {output}", flush=True)
    run_logged(["cmake", "-S", str(ROOT), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release"],
               output / "configure.log", env, args.timeout)
    run_logged(["cmake", "--build", str(build), "--config", "Release", "--parallel", str(args.jobs)],
               output / "build.log", env, args.timeout)
    result["metadata"]["build"] = build_metadata(build)
    cases = select_cases(args.mode)
    prepare_inputs(output, cases, args.inputs, env, args.timeout)
    run_logged([str(build / "proximity_verify"), "--comparator-test"],
               output / "comparator.log", env, args.timeout)
    result["metadata"]["comparator_test"] = "passed"
    for directory in ("verify", "browser"):
        (output / directory).mkdir()

    primary = cases[0]
    previous = {}
    schedule = [(case, 1) for case in cases[1:]]
    schedule += [(primary, repeat) for repeat in range(1, args.repeats + 1)]
    for case, repeat in schedule:
        case_id = case["id"]
        print(f"검증 {case_id} · {repeat}회차", flush=True)
        summary, decisions = verify_case(case, repeat, output, env, args.timeout)
        result["verify"].append(summary)
        comparison = "step-test" if case_id == "moving-victim" else case_id
        if comparison in previous and decisions != previous[comparison]:
            raise ValueError(f"{case_id}의 판정이 짝 비교 또는 반복 실행과 일치하지 않습니다.")
        if case_id == "demo" and "demo-1s" in previous:
            coarse_times = {row[0] for row in decisions}
            if [row for row in previous["demo-1s"] if row[0] in coarse_times] != decisions:
                raise ValueError("1초와 8초 도로 입력의 공통 표본에서 판정이 일치하지 않습니다.")
        previous[case_id] = decisions
        if chromium and case_id == primary["id"]:
            print(f"브라우저 {case_id} · {repeat}회차", flush=True)
            browser = chromium.launch()
            try:
                result["browser"].append(measure_browser(browser, case_id, repeat, decisions, output, env, args.timeout))
            finally:
                browser.close()
    result["status"] = "complete"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("report", "extended", "smoke"), default="report")
    parser.add_argument("--repeats", type=int, help="대표 시나리오 검증기와 브라우저 반복 수 (기본 report/extended 3, smoke 1)")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help="빌드 병렬 작업 수")
    parser.add_argument("--timeout", type=int, default=2700, help="각 빌드 또는 측정의 최대 시간 (초)")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-benchmark")
    parser.add_argument("--output", type=Path, help="새 결과 디렉터리 경로")
    parser.add_argument("--inputs", type=Path, help="같은 모드로 만든 다른 결과의 inputs 디렉터리")
    parser.add_argument("--skip-browser", action="store_true", help="CLI 검증만 실행하고 브라우저 측정은 생략")
    args = parser.parse_args()
    if args.repeats is None:
        args.repeats = 1 if args.mode == "smoke" else 3
    if min(args.repeats, args.jobs, args.timeout) < 1:
        parser.error("--repeats, --jobs, --timeout은 양의 정수여야 합니다.")
    if os.name != "posix":
        parser.error("Linux, macOS 또는 Windows의 WSL2에서 실행하세요.")
    if not args.skip_browser:
        try:
            from playwright.sync_api import sync_playwright
        except ImportError:
            parser.error("Playwright 설치 명령은 docs/05-benchmark-plan.md를 참고하세요.")

    if args.output:
        output = args.output.resolve()
        if output.with_suffix(output.suffix + ".zip").exists():
            parser.error("같은 이름의 ZIP이 이미 존재합니다.")
        output.mkdir(parents=True)
    else:
        reports = ROOT / "reports"
        reports.mkdir(exist_ok=True)
        output = Path(tempfile.mkdtemp(prefix="benchmark-", dir=reports))
    info = {"mode": args.mode, "repeats": args.repeats, "browser_enabled": not args.skip_browser,
            "started_utc": datetime.now(timezone.utc).isoformat(), "crypto_profile": PROFILE,
            "inputs_reused": args.inputs is not None}
    result = {"status": "failed", "metadata": info, "verify": [], "browser": []}
    try:
        info.update(hardware=hardware(), commit=command_output("git", "rev-parse", "HEAD"),
                    tracked_tree_modified=bool(command_output("git", "status", "--porcelain", "-uno")),
                    runner_sha256=sha256(Path(__file__)))
        if args.skip_browser:
            run_suite(args, output, result, None)
        else:
            with sync_playwright() as engine:
                engine.chromium.launch().close()
                run_suite(args, output, result, engine.chromium)
    except (Exception, KeyboardInterrupt) as error:
        result["status"] = "failed"
        result["error"] = str(error) or type(error).__name__
        print(f"벤치마크 중단 · {result['error']}", file=sys.stderr)
    finally:
        primary = "benchmark-smoke" if args.mode == "smoke" else "demo"
        result["primary_repeats"] = summarize_repeats(result, primary)
        write_summary(output, result)
        archive = shutil.make_archive(str(output), "zip", output.parent, output.name)
        print(f"결과 ZIP {archive}", flush=True)
    return 0 if result["status"] == "complete" else 1


if __name__ == "__main__":
    sys.exit(main())
