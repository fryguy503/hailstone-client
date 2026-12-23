#!/usr/bin/env python3
"""Compare two local client builds in fixed 1280x720 viewer windows.

  python tools/renderer_parity.py --reference OLD --candidate NEW --game-dir EQ --out RESULTS
  python tools/renderer_parity.py --reference OLD --candidate NEW --game-dir EQ --out TIMED \
      --renderer metal --scene hills --scene crowd --bench 1600 --repeat 3

Needs a GPU and a display. The reference uses its default Vulkan path, including
clients predating --renderer. Each launch has an empty, disposable data folder.
On Retina displays both builds must produce the same physical pixel dimensions.
Open report.html in RESULTS to review captures and timings offline. The report
uses relative links, so keep the scene folders and summary.json beside it.
Keep RESULTS private. Screenshots contain art from the player's game folder.

summary.json records differences on the 0..255 RGB bytes. Percentiles and
percentages use each pixel's largest absolute channel difference. Timings
come from separate runs without screenshot readback. Compare on the same
machine with the same assets. A positive time change means a slower candidate.
Time and memory regressions use the nightly performance thresholds. Exit status
0 means the comparison finished, 2 means it was incomplete.
"""

import argparse
from html import escape
import json
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import perf_track  # noqa: E402
import probe_test  # noqa: E402


SIZE = (1280, 720)
SCENES = {
    "hills": "--zone qeytoqrg --pos 0 0 300 --stand --look 35 -7 --time 8",
    "harbor": "--zone oasis --pos 0 0 24 --look 45 -9 --time 16",
    "water": "--zone oasis --pos 0 0 140 --look 45 -28 --time 13",
    "rain": "--zone qeytoqrg --pos 0 0 300 --stand --look 35 -7 --time 8 --weather rain 6",
    "crowd": "--zone bazaar --sky 0 --pos -440.2 84.4 13.9 --look 180 -34 --crowd 12 --crowd-lights 4",
    "spell": "--zone qeytoqrg --pos 0 0 300 --stand --look 35 0 --time 21 --spell-effect 13",
    "fire": "--zone oasis --pos 0 0 16 --look 45 -16 --time 21 --fire 22 17 0 14 6 --spell-bolt 477",
    "ui": "--ui-demo game",
}
# Keep the default set comparable across all backends. Select the native feature
# probes explicitly. The moving views exercise temporal history, not just resolve.
DEFAULT_SCENES = tuple(SCENES)
# Fixed overlook across the city. Standing at the zone origin puts the camera against a wall.
POK = "--zone poknowledge --pos -220 -220 50 --look 45 -12 --time 12 --no-dither"
SCENES.update({
    "pok": POK, "pok_1x": POK, "pok_depth": POK, "pok_smooth": POK,
    "taa": SCENES["rain"] + " --pan 6",
    "fsr1": SCENES["harbor"] + " --pan 6",
    "fsr3": SCENES["harbor"] + " --pan 6",
    "smaa": SCENES["water"],
    "classic": SCENES["hills"],
    "plates": SCENES["hills"] + " --plate-test",
    "crowd_still": SCENES["crowd"] + " --no-dither",
})
DEFAULT_OPTIONS = "--lighting modern --msaa 4 --shadows 2048"
POK_1X = "--lighting modern --msaa 1 --shadows 0 --light-shadows 0"
OPTIONS = {
    "pok_1x": POK_1X,
    "pok_depth": POK_1X + " --depth-prepass",
    "pok_smooth": "--lighting smooth --msaa 1",
    "taa": "--lighting modern --msaa 1 --shadows 2048 --upscaler taa",
    "fsr1": "--lighting modern --msaa 1 --shadows 2048 --upscaler fsr1 --render-scale 67",
    "fsr3": "--lighting modern --msaa 1 --shadows 2048 --upscaler fsr3 --render-scale 67",
    "smaa": "--lighting modern --msaa 1 --shadows 2048 --smaa ultra --depth-prepass --zone-light 1x1 --no-ao-half",
    "classic": "--lighting classic --msaa 4",
}
QUALITY = {"HAILSTONE_LIGHTING_PLUS": "1", "HAILSTONE_WORLD_LIGHT": "1", "HAILSTONE_WORLD_FX": "1"}
ROLES = ("reference", "candidate")
TITLES = {"hills": "Qeynos Hills", "harbor": "Oasis coastline", "water": "Shoreline",
          "pok": "Plane of Knowledge · Modern, 4× MSAA",
          "pok_1x": "Plane of Knowledge · Modern, MSAA and shadows off",
          "pok_depth": "Plane of Knowledge · Modern, MSAA and shadows off, depth pre-pass on",
          "pok_smooth": "Plane of Knowledge · Smooth, MSAA off",
          "rain": "Rain over Qeynos Hills", "crowd": "Bazaar crowd", "spell": "Spell at night",
          "fire": "Fire and bolt", "ui": "Game UI", "taa": "Rain · TAA in motion",
          "fsr1": "Coast · FSR 1 at 67% in motion",
          "fsr3": "Coast · FSR 3 at 67% in motion", "smaa": "Water · SMAA Ultra and depth prepass",
          "classic": "Hills · Classic lighting", "plates": "Nameplate depth", "crowd_still": "Crowd · dither off"}

# These describe the renderer paths requested by the probes. An image alone
# cannot tell us which optional hardware features were active at runtime.
NOTES = {"dx12": {
    "taa": {"detail": "TAA uses camera motion and depth. It lacks per-object motion and a reactive mask."},
    "fsr1": {"detail": "FSR 1 scales the 67% scene to output size with EASU and RCAS."},
    "fsr3": {"fallback": "The FSR 3 request uses TAA upscaling at 67% with camera motion and depth."},
    "smaa": {"detail": "SMAA Ultra is available. The depth prepass and separate zone-light pass are omitted."},
    "plates": {"fallback": "The nameplate depth probe is unavailable. The scene omits the test plates."},
}, "opengl": {
    "taa": {"fallback": "There is no TAA. The scene has one sample, with an edge filter."},
    "fsr1": {"fallback": "The scene is drawn at full size: there is no upscaling."},
    "fsr3": {"fallback": "The scene is drawn at full size: there is no upscaling."},
    "smaa": {"fallback": "An edge filter stands in for SMAA. The depth prepass and separate zone-light pass are omitted."},
    "plates": {"fallback": "The nameplate depth probe is unavailable. The scene omits the test plates."},
}}


def probe_notes(renderer, scene):
    return NOTES.get(renderer, {}).get(scene, {})


def probe_html(entry):
    if "fallback" in entry:
        return f'<p class="note"><strong>Intentional fallback</strong> · {escape(entry["fallback"])}</p>'
    if "detail" in entry:
        return f'<p>{escape(entry["detail"])}</p>'
    return ""


def renderer_note(renderer):
    if renderer == "metal":
        return ("Metal on macOS. Each run checks the selected renderer, Metal presentation "
                "and the scene settings reported by both clients.")
    if renderer == "opengl":
        return ("OpenGL is experimental. It has no hardware MSAA, TAA or upscaling: one sample and an edge filter. "
                "Sky, clouds and water are simpler.")
    if renderer != "dx12":
        return ""
    return ("Direct3D 12 is experimental. Hardware MSAA depends on GPU support. "
            "TAA uses camera motion only. FSR 3 requests use TAA upscaling.")


def compare(reference, candidate):
    """Compare decoded probe_test images. Alpha does not affect presentation."""
    w, h, a, left = reference
    w2, h2, b, right = candidate
    if (w, h) != (w2, h2) or w < 1 or h < 1:
        raise ValueError("screenshot dimensions differ or are empty")
    if len(left) != h or len(right) != h or a not in (3, 4) or b not in (3, 4):
        raise ValueError("expected two complete RGB or RGBA screenshots")
    hist = [0] * 256
    total = 0
    for row, other in zip(left, right):
        if len(row) != w * a or len(other) != w * b:
            raise ValueError("incomplete screenshot row")
        for i, j in zip(range(0, len(row), a), range(0, len(other), b)):
            r = abs(row[i] - other[j])
            g = abs(row[i + 1] - other[j + 1])
            blue = abs(row[i + 2] - other[j + 2])
            total += r + g + blue
            hist[max(r, g, blue)] += 1
    n = w * h

    def percentile(p):
        seen = 0
        for difference, count in enumerate(hist):
            seen += count
            if 100 * seen >= p * n:
                return difference

    return {"rgb_mae": total / (3 * n), "max_channel_difference": percentile(100),
            "p95": percentile(95), "p99": percentile(99),
            "exact_pct": 100 * hist[0] / n, "within_2_pct": 100 * sum(hist[:3]) / n,
            "over_8_pct": 100 * sum(hist[9:]) / n, "over_16_pct": 100 * sum(hist[17:]) / n}


def read_capture(path):
    try:
        image = probe_test.read_png(path)
    except (OSError, ValueError, IndexError, UnboundLocalError, struct.error, zlib.error) as error:
        raise ValueError("missing or unreadable screenshot") from error
    # SDL reports window sizes in points on macOS. Keep the original pixels
    # at either density. Resampling would mask real differences.
    if image[:2] not in (SIZE, tuple(2 * side for side in SIZE)):
        raise ValueError(f"expected a {SIZE[0]}x{SIZE[1]} window at 1x or 2x, got {image[0]}x{image[1]}")
    return image


def check_renderer(text, renderer, role):
    # Missing modules fall back to Vulkan with exit status zero. Require a
    # positive identification even when a fallback produces a valid picture.
    names = re.findall(r"(?:^|\[info\] )Renderer: ([a-z0-9_]+)$", text, re.MULTILINE)
    presentation = "Metal presentation:" in text
    if not names and role == "reference" and not presentation:
        # Pre-module builds have no Renderer line and only support Vulkan.
        if re.search(r"(?:^|\[info\] )GPU: .+ \(Vulkan \d+\.\d+\.\d+\)", text, re.MULTILINE):
            return
    if names != [renderer]:
        raise ValueError(f"could not confirm renderer {renderer}")
    if presentation != (renderer == "metal"):
        raise ValueError(f"unexpected presentation path for {renderer}")


def active_scene(text, scene):
    # VkContext::set_scene_options logs the effective values after device
    # limits, including the size before upscaling and any FSR 3 fallback.
    matches = re.findall(r"(?:^|\[info\] )scene: (\d+x MSAA, upscaler (\w+), render scale "
                         r"[\d.]+ \(\d+x\d+\), tonemap \d+, exposure [+-]?[\d.]+ EV, shadows \d+, "
                         r"light shadows \d+ x \d+, grade [+-]?[\d.]+ / [\d.]+ / [\d.]+, SMAA \w+)$",
                         text, re.MULTILINE)
    if not matches:
        raise ValueError("missing active scene settings")
    settings, upscaler = matches[-1]
    if scene in ("taa", "fsr1", "fsr3") and upscaler != scene:
        raise ValueError(f"requested {scene} upscaler was unavailable")
    return settings


def benchmark(text, scene, frames):
    row = perf_track.parse_bench(text)
    args = SCENES[scene].split()
    label = args[args.index("--zone") + 1] if "--zone" in args else "unnamed"
    if not row or row.get("label") != label or row.get("frames") != frames:
        raise ValueError(f"expected a completed {frames}-frame benchmark for {label}")
    required = ("mean_ms", "p50_ms", "p95_ms", "p99_ms", "max_ms", "hitches")
    for key in perf_track.MEASURES:
        if key in required or key in row:
            value = row.get(key)
            if not isinstance(value, float) or not math.isfinite(value) or value < 0:
                raise ValueError(f"missing or invalid benchmark field {key}")
    return {k: row[k] for k in perf_track.MEASURES if k in row}


def window_options():
    if os.name != "nt":
        return {}
    info = subprocess.STARTUPINFO()
    info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    info.wShowWindow = subprocess.SW_HIDE
    return {"startupinfo": info, "creationflags": subprocess.CREATE_NO_WINDOW}


def launch(args, scene, role, repetition=0, expected=None):
    phase = f"bench-{repetition:02d}" if repetition else "capture"
    folder = args.out / scene / phase / role
    folder.mkdir(parents=True)
    renderer = args.renderer if role == "candidate" else "vulkan"
    command = [str(getattr(args, role))]
    if role == "candidate":
        command.extend(["--renderer", renderer])
    command.extend(["--game-dir", str(args.game_dir), "--window-size", f"{SIZE[0]}x{SIZE[1]}", "--no-audio",
                    *SCENES[scene].split(), *OPTIONS.get(scene, DEFAULT_OPTIONS).split(),
                    "--frame-dt", "0.0166667", "--no-vsync"])
    shot = folder / "screen.png"
    if repetition:
        command.extend(["--bench", str(args.bench)])
    else:
        command.extend(["--frames", "28" if scene == "fire" else "120", "--screenshot", str(shot)])

    # The viewer needs the display and driver environment, never live login
    # settings. Keep raw output and the client's profile out of saved reports.
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("HAILSTONE_", "EQ_"))}
    env.update(QUALITY)
    tag = f"{scene}/{phase}/{role} ({renderer})"
    print(f"Running {tag}", flush=True)
    with (folder / "run.log").open("w", encoding="utf-8") as log:
        print(tag, file=log)
        try:
            with tempfile.TemporaryDirectory(dir=folder) as profile:
                env["HAILSTONE_DATA_DIR"] = profile
                result = subprocess.run(command, cwd=profile, env=env, stdin=subprocess.DEVNULL,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, errors="replace", timeout=300, **window_options())
            if result.returncode:
                raise ValueError(f"client exited with status {result.returncode}")
            check_renderer(result.stdout, renderer, role)
            settings = active_scene(result.stdout, scene) if args.renderer == "metal" else None
            if settings:
                print(settings, file=log)
                if expected is not None and settings != expected:
                    raise ValueError("active scene settings differ from the reference capture")
            if repetition:
                row = benchmark(result.stdout, scene, args.bench)
                print(" ".join(f"{k}={v}" for k, v in row.items()), file=log)
                return row, settings
            image = read_capture(shot)
            print(f"screen.png {image[0]}x{image[1]}", file=log)
            return image, settings
        except (OSError, ValueError, subprocess.TimeoutExpired) as error:
            if isinstance(error, subprocess.TimeoutExpired):
                reason = f"timeout after {error.timeout} seconds"
            elif isinstance(error, OSError):
                reason = error.strerror or type(error).__name__
            else:
                reason = str(error)
            print(reason, file=log)
            raise ValueError(f"{tag} failed, {reason}") from error


def timings(args, scene, settings):
    runs = {role: [] for role in ROLES}
    for number in range(1, args.repeat + 1):
        for role in ROLES if number % 2 else reversed(ROLES):
            row, _ = launch(args, scene, role, number, settings)
            runs[role].append(row)
    medians = {role: perf_track.combine(rows) for role, rows in runs.items()}
    delta = {k: 100 * (medians["candidate"][k] / value - 1)
             for k, value in medians["reference"].items()
             if k.endswith("_ms") and value and k in medians["candidate"]}
    label = f"viewer:{scene}"
    history = [dict(row, scene=label) for row in runs["reference"]]
    _, changes = perf_track.compare(history, label, medians["candidate"], window=args.repeat, least=1)
    return {"runs": runs, "medians": medians, "change_pct": delta,
            "regressions": [key for key, _, _ in changes]}


REPORT_STYLE = """
:root { color-scheme: dark; --gold: #ffcf80; --blue: #80d7ff; --line: #36404a; --muted: #b2bfce }
* { box-sizing: border-box }
body { max-width: 1344px; margin: auto; padding: clamp(14px, 3vw, 32px); background: #10151b;
       color: #f2f5f7; font: 16px/1.5 system-ui, sans-serif; font-variant-numeric: tabular-nums }
h1, h2 { margin: 0; line-height: 1.2; letter-spacing: -.025em }
h1 { font-size: clamp(1.9rem, 5vw, 3rem) }
h2 { font-size: clamp(1.4rem, 3vw, 2rem) }
p, dt, caption, th { color: var(--muted) }
p { max-width: 90ch; margin: .7rem 0 }
a { color: var(--blue); text-underline-offset: 4px }
a:hover, a:focus { color: white }
nav, .links, .heading { display: flex; align-items: baseline; gap: .6rem 1.4rem; flex-wrap: wrap }
nav { margin-top: 1.4rem }
.links, .heading { justify-content: space-between }
.links { margin: 1rem 0 .6rem; font-size: .92rem }
.links a:first-child, strong { color: var(--gold) }
section { margin-top: 2rem; border-top: 1px solid var(--line); padding-top: 1.5rem }
.pair { --split: 50%; position: relative; display: grid; overflow: hidden; border-radius: 8px }
.pair img { grid-area: 1 / 1; width: 100%; height: auto; background: #171f27 }
.pair img:last-of-type { clip-path: inset(0 calc(100% - var(--split)) 0 0) }
.pair::before, .pair::after { position: absolute; left: var(--split); transform: translateX(-50%);
                              z-index: 1; pointer-events: none; background: white; color: #10151b }
.pair::before { content: ""; top: 0; bottom: 0; width: 2px; box-shadow: 0 0 3px black }
.pair::after { content: "↔"; top: calc(50% - 18px); width: 36px; border-radius: 50%;
               text-align: center; line-height: 36px; font-size: 21px; box-shadow: 0 1px 8px #0008 }
.pair input { position: absolute; inset: 0; width: 100%; height: 100%; margin: 0;
              opacity: 0; cursor: ew-resize }
.pair:focus-within { outline: 3px solid var(--blue); outline-offset: 3px }
dl { display: grid; grid-template-columns: repeat(8, 1fr); background: #1b232c;
     margin: .7rem 0; padding: 1rem; border-radius: 8px; gap: .7rem }
dt { font-size: .83rem }
dd { margin: 0; font-weight: 600 }
.scroll { overflow-x: auto }
table { border-collapse: collapse; width: 100%; white-space: nowrap; font-size: .93rem }
caption, th:first-child { text-align: left }
caption { padding: .8rem 0; white-space: normal }
th, td { padding: .38rem .75rem; text-align: right; border-bottom: 1px solid var(--line) }
th { font-weight: 500 }
.up { color: #ffb6a4 }
.down { color: #8fdfbe }
@media (max-width: 950px) { dl { grid-template-columns: repeat(4, 1fr) } }
@media (max-width: 480px) { dl { grid-template-columns: repeat(2, 1fr) } }
"""


def timing_table(bench):
    medians = bench["medians"]
    count = len(bench["runs"]["reference"])
    frames = medians["reference"]["frames"]
    fields = (("mean_ms", "Mean"), ("p50_ms", "P50"), ("p95_ms", "P95"), ("p99_ms", "P99"),
              ("max_ms", "Maximum"), ("hitches", "Hitches"), ("resident_mib", "Resident MiB"),
              ("commit_mib", "Committed MiB"), ("gpu_mib", "GPU MiB"))
    rows = []
    if all(medians[role]["mean_ms"] > 0 for role in ROLES):
        fps = [1000 / medians[role]["mean_ms"] for role in ROLES]
        rows.append(f'<tr><th scope="row">FPS from mean time</th><td>{fps[0]:.1f}</td><td>{fps[1]:.1f}</td>'
                    '<td>—</td></tr>')
    for key, label in fields:
        if not any(key in medians[role] for role in ROLES):
            continue
        time = key.endswith("_ms")
        flag = ' <strong>Regression</strong>' if key in bench.get("regressions", ()) else ''
        cells = [f'<th scope="row">{label}{" (ms)" if time else ""}{flag}</th>']
        for role in ROLES:
            value = medians[role].get(key)
            text = "—" if value is None else (f"{value:.3f}" if time else f"{value:g}")
            cells.append(f"<td>{text}</td>")
        delta = bench["change_pct"].get(key)
        if delta is None:
            cells.append("<td>—</td>")
        else:
            style = "up" if delta > 0 else "down" if delta < 0 else ""
            cells.append(f'<td class="{style}">{delta:+.2f}%</td>')
        rows.append("<tr>" + "".join(cells) + "</tr>")
    return f"""<div class="scroll"><table>
<caption>Median of {count} run{"s" if count != 1 else ""} per build · {frames:g} timed frames per run.
Positive changes mean slower frames.</caption>
<thead><tr><th>Measurement</th><th>Reference</th><th>Candidate</th><th>Time change</th></tr></thead>
<tbody>{"".join(rows)}</tbody></table></div>"""


def report_html(report):
    """Use local image links and inline the interaction so file:// needs no server."""
    width, height = report["size"]
    reference, candidate = (escape(report["renderers"][role]) for role in ROLES)
    renderer_info = renderer_note(report["renderers"]["candidate"])
    if renderer_info:
        renderer_info = f'<p>{escape(renderer_info)}</p>'
    nav, sections = [], []
    for name, data in report["scenes"].items():
        title = escape(TITLES[name])
        nav.append(f'<a href="#{name}">{title}</a>')
        left, right = (f"{name}/capture/{role}/screen.png" for role in ROLES)
        metrics = data["image"]
        values = (("RGB MAE", "rgb_mae"), ("Worst channel", "max_channel_difference"),
                  ("P95", "p95"), ("P99", "p99"), ("Exact", "exact_pct"), ("Within 2", "within_2_pct"),
                  ("Over 8", "over_8_pct"), ("Over 16", "over_16_pct"))
        entries = []
        for label, key in values:
            value = metrics[key]
            text = f"{value:.3f}%" if key.endswith("_pct") else f"{value:.4f}" if key == "rgb_mae" else str(value)
            entries.append(f"<div><dt>{label}</dt><dd>{text}</dd></div>")
        bench = timing_table(data["bench"]) if "bench" in data else ""
        sections.append(f"""<section id="{name}">
<div class="heading"><h2>{title}</h2><a href="#top">Back to scenes</a></div>
<p><code>{escape(OPTIONS.get(name, DEFAULT_OPTIONS))} {escape(SCENES[name])}</code></p>
{probe_html(data)}
<div class="links">
<a href="{left}" target="_blank" rel="noopener">Reference · {reference} · Full PNG ↗</a>
<a href="{right}" target="_blank" rel="noopener">Candidate · {candidate} · Full PNG ↗</a></div>
<div class="pair">
<img loading="lazy" width="{width}" height="{height}" src="{right}" alt="{title}, candidate">
<img loading="lazy" width="{width}" height="{height}" src="{left}" alt="{title}, reference">
<input type="range" min="0" max="100" value="50" aria-label="{title} reference share in percent">
</div>
<dl>{"".join(entries)}</dl>
{bench}</section>""")
    warning = "" if report["complete"] else "<p><strong>Incomplete run. Only captured pairs are shown.</strong></p>"
    return f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Hailstone renderer comparison</title><style>{REPORT_STYLE}</style></head>
<body id="top"><header>
<h1>Renderer comparison</h1>
<p>Hailstone · {width} × {height} · Fixed simulation clock · <a href="summary.json">Raw measurements</a></p>
{warning}
{renderer_info}
<p>Drag the divider or use the arrow keys. The reference is on the left and the candidate is on the right.
Home shows the candidate alone. End shows the reference alone.</p>
<p>RGB MAE averages absolute channel differences from 0 to 255. Percentiles and pixel shares use
each pixel’s largest channel difference. Alpha is excluded.</p>
<nav aria-label="Scenes">{"".join(nav)}</nav></header>
<main>{"".join(sections)}</main>
<script>
for (const control of document.querySelectorAll('.pair input')) {{
    const update = () => control.parentElement.style.setProperty('--split', control.value + '%');
    control.addEventListener('input', update);
    update();
}}
</script></body></html>
"""


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--reference", required=True, type=Path, help="previous client executable (default Vulkan)")
    parser.add_argument("--candidate", required=True, type=Path, help="new client executable")
    parser.add_argument("--game-dir", required=True, type=Path, help="read-only asset folder")
    parser.add_argument("--out", required=True, type=Path, help="new or empty directory for report.html and captures")
    parser.add_argument("--renderer", default="vulkan",
                        help="candidate renderer, vulkan (default), metal (macOS), dx12 or opengl")
    parser.add_argument("--scene", type=str.lower, choices=SCENES, action="append",
                        help="repeat to select scenes (default: the eight cross-backend scenes)")
    parser.add_argument("--bench", type=int, metavar="N", help="also time N frames per run")
    parser.add_argument("--repeat", type=int, default=3, help="benchmark pairs, alternating launch order (default 3)")
    args = parser.parse_args(argv)
    if (args.bench is not None and args.bench < 1) or args.repeat < 1:
        parser.error("--bench and --repeat must be positive")
    if not re.fullmatch("[a-z0-9_]+", args.renderer):
        parser.error("invalid candidate renderer name")
    args.reference, args.candidate = args.reference.resolve(), args.candidate.resolve()
    args.game_dir, args.out = args.game_dir.resolve(), args.out.resolve()
    if not args.reference.is_file() or not args.candidate.is_file() or not args.game_dir.is_dir():
        parser.error("expected two client executable files and a game directory")
    if args.out == args.game_dir or args.game_dir in args.out.parents:
        parser.error("output must be outside the read-only game folder")
    if args.out.exists() and (not args.out.is_dir() or any(args.out.iterdir())):
        parser.error("output directory must be empty")

    report = {"size": SIZE, "renderers": {"reference": "vulkan", "candidate": args.renderer},
              "quality": QUALITY, "scenes": {}, "complete": False}
    try:
        args.out.mkdir(parents=True, exist_ok=True)
        try:
            for scene in dict.fromkeys(args.scene or DEFAULT_SCENES):
                reference, settings = launch(args, scene, "reference")
                if report["scenes"] and report["size"] != reference[:2]:
                    raise ValueError("display density changed between captures")
                report["size"] = reference[:2]
                candidate, _ = launch(args, scene, "candidate", expected=settings)
                stats = compare(reference, candidate)
                entry = report["scenes"][scene] = {"image": stats}
                if settings:
                    entry["active_scene"] = settings
                print(f"{scene} RGB MAE {stats['rgb_mae']:.4f}, max {stats['max_channel_difference']}, "
                      f"p95 {stats['p95']}, p99 {stats['p99']}, within 2 {stats['within_2_pct']:.3f}%")
                if args.bench:
                    entry["bench"] = timings(args, scene, settings)
                    for role, row in entry["bench"]["medians"].items():
                        print(f"{scene} {role} median mean {row['mean_ms']:.3f} ms, p95 {row['p95_ms']:.3f} ms, "
                              f"p99 {row['p99_ms']:.3f} ms")
                    if entry["bench"]["regressions"]:
                        print(f"{scene} above nightly thresholds: {', '.join(entry['bench']['regressions'])}")
            report["complete"] = True
        finally:
            for scene, entry in report["scenes"].items():
                entry.update(probe_notes(args.renderer, scene))
            (args.out / "summary.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n",
                                                   encoding="utf-8")
            (args.out / "report.html").write_text(report_html(report), encoding="utf-8")
    except (ValueError, OSError) as error:
        print(f"renderer_parity failed, {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
