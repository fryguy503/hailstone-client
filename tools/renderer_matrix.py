#!/usr/bin/env python3
"""Combine renderer_parity.py captures and measurements for offline review.

python tools/renderer_matrix.py --input vulkan=VK --input dx12=DX --input opengl=GL \
    --extra MODELS --out REPORT

Repeat --input for disjoint scene sets. Use dx12@v3=OLD or dx12@v4=OLD
to compare archived Direct3D 12 runs alongside a current capture.
Optional MODELS contains one folder per scene with reference/screen.png and
one or more <renderer>/screen.png files.
Open REPORT/report.html locally. The report copies screenshots, never logs or
profiles. Keep it private because the captures contain the player's game art.
"""

import argparse
from html import escape
import json
import math
from pathlib import Path
import re
import struct
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import renderer_parity as parity  # noqa: E402


LABELS = {"vulkan": "Vulkan", "dx12@v3": "Direct3D 12 · v3", "dx12@v4": "Direct3D 12 · v4",
          "dx12": "Direct3D 12", "opengl": "OpenGL", "metal": "Metal"}


def column(renderer, report):
    """Distinguish archived DX12 comparisons without inferring versions from paths."""
    candidate = report["renderers"]["candidate"].lower()
    name, _, tag = renderer.partition("@")
    if name != ("vulkan" if candidate == "rhi_vulkan" else candidate):
        raise ValueError(f"{renderer} input was captured with {candidate}")
    if name != "dx12":
        return name
    api = report.get("candidate_api")
    if api is not None and (not isinstance(api, int) or api < 3 or (tag and tag != f"v{api}")):
        raise ValueError(f"{renderer} input has an incompatible candidate API")
    return f"dx12@v{api}" if api in (3, 4) else renderer


def probe_notes(renderer, name, scene):
    # A capture knows its fallbacks better than today's renderer does. Keep
    # those labels, even on archived draws from the experimental Metal module.
    for key in ("fallback", "detail"):
        if scene.get(key):
            return {key: scene[key]}
    if renderer == "metal":
        return {}  # native Metal uses the full scene
    if renderer == "dx12@v3":
        if name in ("taa", "fsr1", "fsr3", "smaa", "plates"):
            return {"fallback": f"Direct3D 12 v3 did not support the {name} probe."}
        return {}
    return parity.probe_notes(renderer.partition("@")[0], name)


def collect(inputs, extra):
    """Keep each candidate's own native image and timing baseline, even when captures vary between runs."""
    scenes, incomplete = {}, []

    def add(name, renderer, reference, candidate, capture=None):
        model = capture is None
        scene = scenes.setdefault(name, {"model": model, "pairs": {}})
        if scene["model"] != model or renderer in scene["pairs"]:
            raise ValueError(f"duplicate scene {name} for {renderer}")
        scene["pairs"][renderer] = (reference, candidate, capture)

    for item in inputs:
        renderer, sep, root = item.partition("=")
        if not sep or renderer not in LABELS or not root:
            raise ValueError("expected --input RENDERER=DIR for " + ", ".join(LABELS))
        root = Path(root)
        report = json.loads((root / "summary.json").read_text(encoding="utf-8"))
        renderer = column(renderer, report)
        if not report["complete"]:
            incomplete.append(renderer)
        for name, scene in report["scenes"].items():
            if not re.fullmatch(r"[a-zA-Z0-9_-]+", name):
                raise ValueError("invalid scene folder in summary.json")
            folder = root / name / "capture"
            add(name, renderer, folder / "reference/screen.png", folder / "candidate/screen.png", scene)

    if extra:
        added = 0
        for folder in sorted(extra.iterdir()):
            for renderer in LABELS:
                image = folder / renderer / "screen.png"
                if image.is_file():
                    add(folder.name, renderer, folder / "reference/screen.png", image)
                    added += 1
        if not added:
            raise ValueError("no model captures found under --extra")
    if not scenes:
        raise ValueError("no captured pairs to compare")
    return scenes, incomplete


def write_png(path, rows):
    """8-bit RGB, filter 0, as used by the viewer's screenshot writer."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", len(rows[0]) // 3, len(rows), 8, 2, 0, 0, 0)
    data = zlib.compress(b"".join(b"\0" + row for row in rows), 3)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", data) + chunk(b"IEND", b""))


def rgb(path):
    """Normalize screenshots to visible RGB, ignoring alpha for both the scores and the difference images."""
    w, h, channels, rows = parity.probe_test.read_png(path)
    if not w or not h or any(len(row) != w * channels for row in rows):
        raise ValueError(f"incomplete screenshot {path.name}")
    if channels == 4:
        clean = []
        for row in rows:
            line = bytearray(w * 3)
            for c in range(3):
                line[c::3] = row[c::4]
            clean.append(bytes(line))
        rows = clean
    return w, h, 3, rows


# Three by five glyphs keep exported sheets labelled without depending on fonts or an imaging library.
GLYPHS = {
    "A": "25755", "B": "65656", "C": "34443", "D": "65556", "E": "74647", "F": "74644", "G": "34553",
    "I": "72227", "K": "55655", "L": "44447", "N": "57775", "O": "25552", "P": "65644", "S": "34216",
    "T": "72222", "U": "55557", "V": "55552", "X": "55255", "1": "26227", "2": "71247", "4": "55711",
    "M": "57755", "3": "71717", " ": "00000",
}
BOOST = bytes(min(255, i * 4) for i in range(256))


def contact_sheet(path, pairs, width, height):
    """One row per module, with a consistently sampled native, candidate and amplified difference."""
    step = max(1, math.ceil(width / 448), math.ceil(height / 320))
    w = math.ceil(width / step)
    pad = b"\x10\x15\x1b"
    gap = pad * 6

    def tile(label, source, boost):
        size = max(150, w)
        empty = pad * size
        rows = [empty] * 8
        ink = b"\xff\xcf\x80" if boost else b"\xee\xf6\xff"
        for y in range(5):
            title = b"".join((ink if int(GLYPHS[c][y]) & mask else pad) * 2 for c in label for mask in (4, 2, 1, 0))
            rows.extend([pad * 5 + title + pad * (size - len(title) // 3 - 5)] * 2)
        rows += [empty] * 8
        for row in source[::step]:
            small = bytearray(w * 3)
            for c in range(3):
                small[c::3] = row[c::3 * step]
            rows.append((small.translate(BOOST) if boost else small) + pad * (size - w))
        return rows

    rows = []
    for name, (left, right, delta, fallback) in pairs.items():
        label = name.upper().replace("@", " ") + (" FALLBACK" if fallback else "")
        tiles = (tile("NATIVE", left, False), tile(label, right, False), tile("ABS X4", delta, True))
        rows.extend(gap + gap.join(triple) + gap for triple in zip(*tiles))
    write_png(path, rows)


def measurements(bench):
    """Only carry numeric benchmark fields into the sharable summary."""
    def row(data):
        result = {k: float(data[k]) for k in parity.perf_track.MEASURES if k in data}
        if any(not math.isfinite(v) or v < 0 for v in result.values()):
            raise ValueError("invalid benchmark measurement")
        return result

    runs = {r: [row(value) for value in bench["runs"][r]] for r in parity.ROLES}
    if not runs["reference"] or len(runs["reference"]) != len(runs["candidate"]):
        raise ValueError("missing paired benchmarks")
    medians = {r: row(bench["medians"][r]) for r in parity.ROLES}
    left, right = (medians[r] for r in parity.ROLES)
    delta = {k: (right[k] / v - 1) * 100 for k, v in left.items() if k.endswith("_ms") and v and k in right}
    return {"medians": medians, "runs": runs, "change_pct": delta}


def build_scene(out, key, name, scene):
    area = out / key
    area.mkdir()
    pairs, sheet, cache = {}, {}, {}
    size = None
    for renderer in LABELS:
        if renderer not in scene["pairs"]:
            continue
        reference, candidate, capture = scene["pairs"][renderer]
        images = []
        for role, path in zip(parity.ROLES, (reference, candidate)):
            # Reuse identical references, but never substitute a different native frame.
            content = path.read_bytes()
            filename = f"{key}/{renderer}-{role}.png"
            if content not in cache:
                (out / filename).write_bytes(content)
                cache[content] = filename, rgb(out / filename)
            elif role == "candidate":
                (out / filename).write_bytes(content)
            original, image = cache[content]
            images.append((filename if role == "candidate" else original, image))
        (left, native), (right, module) = images
        if size and native[:2] != size:
            raise ValueError(f"different capture sizes in {name}")
        size = native[:2]
        scores = parity.compare(native, module)
        difference = [bytes(abs(x - y) for x, y in zip(a, b)) for a, b in zip(native[3], module[3])]
        filename = f"{key}/{renderer}-difference.png"
        write_png(out / filename, difference)
        pair = pairs[renderer] = {"reference": left, "candidate": right, "difference": filename, "image": scores}
        if capture is not None:
            if capture.get("bench"):
                pair["bench"] = measurements(capture["bench"])
            pair.update(probe_notes(renderer, name, capture))
        sheet[renderer] = native[3], module[3], difference, "fallback" in pair
    contact_sheet(area / "sheet.png", sheet, *size)
    return {"title": name if scene["model"] else parity.TITLES.get(name, name), "size": size,
            "model": scene["model"], "sheet": f"{key}/sheet.png", "pairs": pairs}

STYLE = parity.REPORT_STYLE + """
body { background: #0e141b; color: #eef4fc }
h1 { margin-top: .35rem }
h3 { margin: 0 }
.kicker { color: var(--blue); font-size: .78rem; font-weight: bold; letter-spacing: .14em; text-transform: uppercase }
.summary { margin: 1.5rem 0; border: 1px solid var(--line); border-radius: .65rem; background: #141e29 }
.summary th, .summary td { padding: .7rem 1rem }
.summary td a { display: block; color: inherit; text-decoration: none }
.summary td a:hover { color: var(--blue); text-decoration: underline }
small { display: block; color: var(--muted); font-size: .8rem }
.ok { color: #87e8c3 }
.note { background: #322a20; border-left: 3px solid var(--gold); padding: .55rem .85rem; color: #ffe5bd }
.stats { margin-top: 1rem }
.stats tr[data-current] { background: #1d3043 }
button { appearance: none; border: 1px solid var(--line); color: var(--blue); background: #141e29;
         border-radius: .45rem; font: inherit; cursor: pointer; padding: .45rem .9rem }
button[aria-pressed=true] { color: #10151b; background: var(--blue) }
button:focus-visible { outline: 2px solid white; outline-offset: 3px }
.pickers { display: flex; flex-wrap: wrap; gap: .5rem; margin: 1.2rem 0 .7rem }
label { cursor: pointer }
.delta, .diff:checked ~ .pair { display: none }
.diff:checked ~ .delta { display: block; width: 100%; height: auto; filter: brightness(4) }
.pair, .delta { margin-top: .7rem }
section { scroll-margin-top: .5rem }
"""


def panel(key, title, renderer, pair, size):
    width, height = size
    label = LABELS[renderer]
    note = parity.probe_html(pair)
    timings = parity.timing_table(pair["bench"]) if "bench" in pair else ""
    return f"""<article data-panel="{renderer}">
{note}
<div class="links">
<a href="{pair['reference']}" target="_blank" rel="noopener">Native Vulkan · full PNG ↗</a>
<a href="{pair['candidate']}" target="_blank" rel="noopener">{label} · full PNG ↗</a>
<a href="{pair['difference']}" target="_blank" rel="noopener">Absolute RGB difference · 1× PNG ↗</a>
</div>
<input type="checkbox" class="diff" id="diff-{key}-{renderer}">
<label for="diff-{key}-{renderer}">Show absolute difference at 4× brightness</label>
<div class="pair">
<img loading="lazy" width="{width}" height="{height}" src="{pair['candidate']}" alt="{title}, {label}">
<img loading="lazy" width="{width}" height="{height}" src="{pair['reference']}" alt="{title}, native Vulkan">
<input type="range" min="0" max="100" value="50" aria-label="{title}, native share against {label}">
</div>
<img class="delta" loading="lazy" width="{width}" height="{height}" src="{pair['difference']}"
     alt="{title}, absolute RGB difference between native Vulkan and {label}, amplified four times">
{timings}</article>"""


def section(key, scene):
    title = escape(scene["title"])
    w, h = scene["size"]
    rows, buttons, panels = [], [], []
    for renderer, pair in scene["pairs"].items():
        label = LABELS[renderer]
        tag = "<small>Fallback</small>" if "fallback" in pair else ""
        m = pair["image"]
        rows.append(f"""<tr data-row="{renderer}"><th scope="row">{label}{tag}</th>
<td>{m['rgb_mae']:.4f}</td><td>{m['max_channel_difference']}</td><td>{m['p95']}</td><td>{m['p99']}</td>
<td>{m['exact_pct']:.3f}%</td><td>{m['within_2_pct']:.3f}%</td>
<td>{m['over_8_pct']:.3f}%</td><td>{m['over_16_pct']:.3f}%</td></tr>""")
        buttons.append(f'<button type="button" data-select="{renderer}">{label}</button>')
        panels.append(panel(key, title, renderer, pair, scene["size"]))
    return f"""<section id="{key}">
<div class="heading"><h2>{title}</h2><a href="#top">Back to matrix ↑</a></div>
<p>{w} × {h} · <a href="{scene['sheet']}">Contact sheet PNG ↗</a></p>
<div class="scroll stats"><table>
<thead><tr><th>Module</th><th>RGB MAE</th><th>Worst</th><th>P95</th><th>P99</th><th>Exact</th>
<th>Within 2</th><th>Over 8</th><th>Over 16</th></tr></thead><tbody>{''.join(rows)}</tbody>
</table></div>
<div class="pickers" role="group" aria-label="Compare {title}">{''.join(buttons)}</div>
{''.join(panels)}</section>"""


def cell(key, renderer, pair):
    if pair is None:
        return "<td>—</td>"
    score = pair["image"]
    if score["max_channel_difference"] == 0:
        summary = '<span class="ok">Exact RGB</span>'
    else:
        summary = f'{score["rgb_mae"]:.4f} MAE'
    if "fallback" in pair:
        summary = "<strong>Fallback</strong> · " + summary
    if "bench" in pair:
        bench = pair["bench"]
        delta = bench["change_pct"].get("mean_ms")
        change = f" ({delta:+.1f}%)" if delta is not None else ""
        a, b = (bench["medians"][role]["mean_ms"] for role in parity.ROLES)
        summary += f"<small>{a:.3f} → {b:.3f} ms{change}</small>"
        if a > 0 and b > 0:
            summary += f"<small>{1000 / a:.1f} → {1000 / b:.1f} FPS</small>"
    return f'<td><a href="#{key}" data-open="{renderer}">{summary}</a></td>'


def html(report):
    headers = "".join(f"<th>{LABELS[r]}</th>" for r in report["renderers"])
    notes = []
    for renderer in report["renderers"]:
        if renderer == "metal" or "@" in renderer:
            continue  # use the recorded probe notes for these runs
        info = parity.renderer_note(renderer)
        if info:
            notes.append(f"<li>{escape(info)}</li>")
    details = ""
    if notes:
        details = (f'<div class="note"><ul>{"".join(notes)}</ul>'
                   'The scene names describe requested settings. Lighting, shadows, foliage, reflections and '
                   'post-processing can differ even when a probe has no marked fallback.</div>')
    rows, sections = [], []
    for scene in report["scenes"].values():
        title = escape(scene["title"])
        cells = "".join(cell(scene["id"], r, scene["pairs"].get(r)) for r in report["renderers"])
        rows.append(f'<tr><th scope="row"><a href="#{scene["id"]}">{title}</a></th>{cells}</tr>')
        sections.append(section(scene["id"], scene))
    warning = ""
    if report["incomplete"]:
        warning = '<p class="note">Incomplete input runs · ' + ", ".join(report["incomplete"]) + "</p>"
    return f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Hailstone · Renderer matrix</title><style>{STYLE}</style></head><body id="top">
<header><div class="kicker">Hailstone · Offline review</div>
<h1>Renderer comparison</h1>
<p>{len(rows)} scenes · Native Vulkan reference · <a href="summary.json">Measurements JSON</a></p>
{warning}
<p>Choose a result to inspect the pair. The left image is the native reference supplied for that comparison.
Timings show the median of each build’s mean frame times and the equivalent FPS, native → module.
Positive time changes mean slower frames. A dash means no pair was supplied.</p>
{details}</header>
<div class="summary scroll"><table><thead><tr><th>Scene</th>{headers}</tr></thead>
<tbody>{''.join(rows)}</tbody></table></div>
<p>Drag the divider or use the arrow keys. Native Vulkan is on the left and the selected module on the right.
The contact sheets show native, module and a 4× difference in each row.</p>
<p>RGB MAE is the mean absolute channel error on a 0–255 scale. Worst, percentiles and pixel shares use
the largest channel difference per pixel. Alpha is excluded.</p>
<main>{''.join(sections)}</main>
<script>
function pick(scene, key) {{
    for (const button of scene.querySelectorAll('[data-select]'))
        button.setAttribute('aria-pressed', button.dataset.select === key);
    for (const row of scene.querySelectorAll('[data-row]'))
        row.toggleAttribute('data-current', row.dataset.row === key);
    for (const panel of scene.querySelectorAll('[data-panel]')) panel.hidden = panel.dataset.panel !== key;
}}
for (const scene of document.querySelectorAll('section')) {{
    for (const button of scene.querySelectorAll('[data-select]'))
        button.addEventListener('click', () => pick(scene, button.dataset.select));
    pick(scene, scene.querySelector('[data-select]').dataset.select);
}}
for (const link of document.querySelectorAll('[data-open]'))
    link.addEventListener('click', () => pick(document.querySelector(link.hash), link.dataset.open));
for (const slider of document.querySelectorAll('.pair input')) {{
    const update = () => slider.parentElement.style.setProperty('--split', slider.value + '%');
    slider.addEventListener('input', update);
    update();
}}
</script></body></html>
"""


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--input", action="append", required=True, metavar="RENDERER=DIR",
                        help="renderer_parity.py output for vulkan, dx12, opengl or metal. "
                             "Use dx12@v3=DIR or dx12@v4=DIR for archived runs.")
    parser.add_argument("--extra", type=Path, help="optional folder of model scenes")
    parser.add_argument("--out", required=True, type=Path, help="new or empty output folder")
    args = parser.parse_args(argv)
    out = args.out
    if out.exists() and (not out.is_dir() or any(out.iterdir())):
        parser.error("output directory must be empty")
    try:
        inputs, incomplete = collect(args.input, args.extra)
        renderers = [r for r in LABELS if any(r in s["pairs"] for s in inputs.values())]
        result = {"renderers": renderers, "complete": not incomplete, "incomplete": incomplete, "scenes": {}}
        out.mkdir(parents=True, exist_ok=True)
        for i, (name, scene) in enumerate(inputs.items(), 1):
            print(f"Comparing {name} ({i}/{len(inputs)})", flush=True)
            key = f"scene-{i:02d}"
            result["scenes"][name] = {"id": key, **build_scene(out, key, name, scene)}
        page = html(result)
        (out / "summary.json").write_text(json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        (out / "report.html").write_text(page, encoding="utf-8")
        print(out / "report.html")
    except (OSError, ValueError, TypeError, KeyError, AttributeError, IndexError, UnboundLocalError,
            struct.error, zlib.error) as error:
        print(f"renderer_matrix failed, {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
