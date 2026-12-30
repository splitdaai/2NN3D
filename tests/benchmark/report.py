"""Build an offline comparison from one completed run.py output directory."""
import argparse
from base64 import b64encode
from hashlib import sha256
from html import escape
import json
from math import ceil, isfinite
from pathlib import Path
from statistics import geometric_mean, median

import strict
from consistency import ALL_SCENES as SCENES, ENGINES, RIVALS, comparisons, validate


def table(headers, rows):
    head = "".join(f'<th scope="col">{label}</th>' for label in headers)
    body = []
    for name, *values in rows:
        cells = "".join(f"<td>{v}</td>" for v in values)
        body.append(f'<tr><th scope="row">{name}</th>{cells}</tr>')
    return (f'<div class="scroll"><table><thead><tr>{head}</tr></thead>'
            f'<tbody>{"".join(body)}</tbody></table></div>')


def stats(trials, key):
    values = sorted(x for trial in trials for x in trial.get(key, []))
    if not values:
        return "—"
    return f"{median(values):.4f} <small>/ {values[ceil(.95*len(values))-1]:.4f}</small>"


def delta(value, rival, valid):
    if not valid or rival <= 0:
        return "Unranked"
    change = 100 * (value / rival - 1)
    if abs(change) <= 5:
        return f"Tie ({change:+.1f}%)"
    return f'<b class="{"loss" if change > 0 else "gain"}">{change:+.1f}%</b>'


def comparison(scenes, metric, scores, valid):
    rows = []
    reference = []
    for name in scenes:
        values = scores[name][metric]
        rival = min(RIVALS, key=values.get)
        reference.append(values[rival])
        rows.append([SCENES[name][0], *(f"{values[e]:.4f}" for e in ENGINES),
                     ENGINES[rival], delta(values["nn3d"], values[rival], valid)])
    if len(scenes) > 1:
        means = {e: geometric_mean(scores[s][metric][e] for s in scenes) for e in ENGINES}
        target = geometric_mean(reference)
        rows.append(["Geometric mean", *(f"{means[e]:.4f}" for e in ENGINES),
                     f"{target:.4f}", delta(means["nn3d"], target, valid)])
    return table(["Scene", *ENGINES.values(), "Best rival", "2NN3D vs rival"], rows)


def paced_table(summary, scene):
    if not summary:
        return ""
    rows = []
    for engine, label in ENGINES.items():
        f = summary["frames"][scene][engine]
        gpu = "—" if f["gpu95"] is None else f'{f["gpu95"]:.3f}'
        rows.append([label, f'{f["cpu95"]:.3f} / {f["cpu99"]:.3f}', gpu,
                     f'{f["gpu_samples"]}/{f["frames"]}',
                     f'{f["gap95"]:.2f} / {f["gap99"]:.2f}', f'{f["worst"]:.2f}',
                     f'{f["hitches"]}/{f["frames"]}', f["longest"]])
    return ("<h4>Individually paced frames · ms</h4>" +
            table(["Engine", "CPU p95 / p99", "GPU p95", "GPU samples",
                   "Gap p95 / p99", "Worst gap", "Hitches", "Longest streak"], rows))


def strict_table(summary, cfg, error):
    if not summary:
        return f"<p><b>Strict comparison unavailable.</b> {escape(error)}</p>"
    rows = []
    checks = summary["checks"]
    for item in checks:
        scene, rival = item["scene"], item["rival"]
        reasons = ", ".join(item["reasons"])
        status = f'<b class="loss">{reasons}</b>' if reasons else '<b class="gain">Pass</b>'
        gpu = item["gpu_p95_ratio"]
        rows.append([SCENES[scene][0], ENGINES[rival],
                     f'{item["median_ratio"]-1:+.1%}', f'{item["p95_ratio"]-1:+.1%}',
                     "—" if gpu is None else f"{gpu-1:+.1%}",
                     f'{item["wins"]}/{summary["rounds"]}', status])
    passed = sum(not c["reasons"] for c in checks)
    frames = cfg["groups"] * cfg["batch"] * len(cfg["scenes"])
    paced = cfg["pacing"] * len(cfg["scenes"])
    return (f'<h2>Strict comparison · {passed} of {len(checks)} passed</h2>'
            f'<p>Exact RGBA replay matched all four renderers across {frames:,} timed frames '
            f'and {paced:,} paced frames replayed from the start of each scene. '
            'A pass requires at least 5% faster median throughput both overall within that scene '
            'and in seven of every eight paired rounds. Batch and individual GPU p95 must stay '
            'within 5% of the rival or improve. GPU coverage must reach 90%. '
            'The hitch rate may rise by at most one percentage point.</p>'
            f'<p>Hitches are callback gaps above {1.5 * summary["interval"]:.2f} ms, '
            '1.5 times the observed median browser interval. Scene details show the longest '
            'streak and per-frame costs. Negative changes mean less time.</p>'
            '<section>' + table(["Scene", "Rival", "Median", "Batch p95", "GPU p95",
                                "Margin wins", "Missed conditions"], rows) + '</section>')


def panel(scene, trials, images, summary):
    rows, memory = [], []
    for e, label in ENGINES.items():
        runs = trials[scene, e]
        rows.append([label, *(stats(runs, key) for key in ("wall", "submit", "gpuMs", "raf", "input"))])
        heap = [median(t["heap"][key] for t in runs) for key in ("usedSize", "backingStorageSize")]
        wasm = median(t["wasmBytes"] for t in runs)
        record = next(a for a in runs[0]["audit"] if a["frame"] == 1)
        memory.append([label, f'{median(t["startup"] for t in runs):.2f}',
                       *(f"{v/2**20:.2f}" for v in [*heap, wasm]),
                       f'{record["draws"]:,}', f'{record["uploads"]:,}'])
    title, detail = SCENES[scene]
    sample = trials[scene, "nn3d"][0]
    picture = b64encode(images[scene]).decode()
    timing = table(["Engine", "Wall", "CPU submit", "GPU elapsed", "rAF interval", "Key → readback"], rows)
    storage = table(["Engine", "First draw · ms", "JS heap · MiB", "Backing · MiB",
                     "Wasm · MiB", "Draws", "Upload · B"], memory)
    return f"""
    <article id="{scene}">
      <div class="preview">
        <img src="data:image/png;base64,{picture}" alt="{title} rendered by 2NN3D at frame 61">
        <div><h3>{title}</h3><p>{detail}</p>
          <p>{sample["expected"]:,} triangles per frame<br>2NN3D · Frame 61</p></div>
      </div>
      {paced_table(summary, scene)}
      <h4>Time in milliseconds · Median <small>/ p95</small></h4>{timing}
      <h4>Startup and retained memory · Median &nbsp; / &nbsp; Draws and uploads · Frame 1</h4>{storage}
    </article>"""


def paired(data):
    if data["manifest"].get("shader") == "white-vs-solid":
        return "<p>Shaders differ. Diagnostic timings only.</p>"
    cfg = data["config"]
    if cfg["repeats"] < 4 or ("orbit" not in cfg["scenes"] and len(cfg["scenes"]) < 5):
        return ""
    try:
        samples, _ = validate(data)
    except (ValueError, KeyError, TypeError, IndexError):
        return "<p>Incomplete or inconsistent evidence. No paired verdict.</p>"
    results = list(comparisons([samples]))
    won = sum(status == "PASS" for *_, status in results)
    rows = []
    for key in dict.fromkeys(row[0] for row in results):
        name = SCENES[key][0] if key in SCENES else "Geometric mean"
        row = [name]
        for scene, rival, _, _, _, _, ratio, wins, count, status in results:
            if key == scene:
                text = {"PASS": "Win", "BEHIND": "Behind", "INCONCLUSIVE": "Inconclusive"}[status]
                row.extend([f"{wins}/{count}", f"{(ratio - 1)*100:+.1f}%", text])
        rows.append(row)
    headings = ["Scene", "vs Three.js", "Change", "Result", "vs Babylon.js", "Change", "Result"]
    verdict = "Throughput target met" if won == len(results) else "Throughput target missed"
    return (f"<h2>Throughput only</h2><p><b>{verdict}.</b> A win requires at least 5% lower "
            "median wall time and a faster median in at least 75% of paired rounds. "
            "Every comparison must pass against both rivals. "
            "Counts show rounds won. Changes compare pooled medians.</p>" + table(headings, rows))


def report(folder):
    data = json.loads((folder / "results.json").read_text())
    cfg, build = data["config"], data["manifest"]
    scenes = cfg["scenes"]
    orbit = "orbit" in scenes
    full = build.get("pipeline") == "full-scene-v1"
    if orbit or full:
        validate(data, smoke=True)
    summary, error = None, ""
    try:
        summary = strict.evaluate(folder / "results.json")
    except FileNotFoundError:
        error = "Run replay.py to verify the full image sequence."
    except (ValueError, KeyError, IndexError, TypeError, OverflowError) as exc:
        error = str(exc)
    trials, scores, images = {}, {}, {}
    needed = set()
    for s in scenes:
        scores[s] = {"wall": {}, "submit": {}}
        for e in ENGINES:
            runs = [t for t in data["trials"] if t["name"] == s and t["engine"] == e]
            if sorted(t["repeat"] for t in runs) != list(range(cfg["repeats"])):
                raise ValueError(f"Incomplete trials for {s} / {e}")
            trials[s,e] = runs
            for key in scores[s]:
                values = [v for t in runs for v in t[key]]
                if len(values) != cfg["groups"]*cfg["repeats"] or not all(map(isfinite, values)):
                    raise ValueError(f"Invalid {key} samples for {s} / {e}")
                scores[s][key][e] = median(values)
            for sample in runs[0]["audit"]:
                frame = sample["frame"]
                if e == "stream":
                    needed.update((s, rival, frame) for rival in ENGINES if rival != e)
                if frame == 61 and e == "nn3d":
                    images[s] = (folder / f"{s}-nn3d-61.png").read_bytes()
                    if sha256(images[s]).hexdigest() != sample["sha256"]:
                        raise ValueError(f"Frame changed after the run for {s}")
    passed = {(c["name"], c["engine"], c["frame"]) for c in data["parity"] if c["worst"] == 0}
    valid = bool(needed) and needed == passed and len(data["parity"]) == len(needed)
    quality = f"{len(needed)} exact RGB matches" if valid else "Visual parity failed or incomplete"
    shaders = {
        "solid": "All three use the same opaque shader.",
        "white-vs-solid": "2NN3D detects the 1×1 white texture and skips sampling it. "
                          "Three.js and Babylon.js use the original textured shader.",
        "shared-white": "All three use the same optimized shader with no white texture lookup.",
        "shared-grit": "All three sample the same 512 × 512 sRGB terrain tile and white truck "
                       "texture with trilinear filtering. Each adapter passed the texture readback.",
    }[build["shader"]]
    if orbit and build.get("rigid") == "grouped":
        shaders += " All three group adjacent truck and terrain parts by pose."
    elif orbit and build.get("rigid") == "separate":
        shaders += " All four submit the original parts separately."
    if not orbit and build.get("faceIndices") == "shared":
        shaders += " All three share eligible flat-face indices."
    elif not orbit and build.get("faceIndices") == "renderer":
        shaders += " Only the C renderer reuses eligible flat-face indices."
    versions = build["versions"]
    buttons = "".join(f'<button data-scene="{s}">{SCENES[s][0]}</button>' for s in scenes)
    sizes = [[label, *(f'{sum(p[k] for p in build["bundles"][e])/1024:.1f}'
                        for k in ("raw", "gzip"))] for e, label in ENGINES.items()]
    title = SCENES["orbit"][0] if orbit else "Renderer comparison"
    averaging = ("The last row weights scenes equally and compares geometric means against the "
                 "best rival in each scene. " if len(scenes) > 1 else "")
    scope = (f'The shared Orbit Rush input is excluded from adapter sizes. '
             f'Pack SHA-256 · <code>{build["bundles"]["orbit"][0]["sha256"]}</code>. '
             "The recorded drive measures rendering only. It excludes gameplay "
             "simulation, UI and the original game’s complete material pipeline." if orbit else
             "The arena and physics scenes replay motion without live networking or a full physics solver.")
    if build["shader"] == "shared-grit":
        title += " · Textured terrain"
        scope += f' Tile SHA-256 · <code>{build["bundles"]["grit"][0]["sha256"]}</code>.'
    workload = "One instance pass in 2NN3D compared with optimized scene renders in Three.js"
    if full:
        title += " · Matched full scene"
        workload = ("Each engine draws a 2048² shadow map and an HDR colour view. A shared "
                    "WebGL pass filters shadows, tone maps and presents. The workloads compare "
                    "2NN3D instance draws with scene renders in Three.js")
    baseline = escape(build.get("baseline") or "same build, streaming path")
    gpu = escape(data["trials"][0]["gpu"])
    return f"""<!doctype html>
<html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>2NN3D · {title}</title>
<style>{CSS}</style>
<header><strong>2NN3D &nbsp; / &nbsp; WebGL 2</strong><strong>{cfg["width"]} × {cfg["height"]}</strong></header>
<main>
<h1>{title}</h1>
<p>{escape(cfg["channel"].title())} {escape(data["browser"])} · {gpu}</p>
<p class="badge">{quality}</p>
<p>{workload}
{escape(versions["three"])} and Babylon.js {escape(versions["@babylonjs/core"])}.
All three use the same geometry and camera paths. {shaders}
The streaming baseline uses its original shader. Results apply to these workloads and this device.</p>
{strict_table(summary, cfg, error)}
<h2>Batch throughput <span>amortized ms per frame</span></h2>
{comparison(scenes, "wall", scores, valid)}
{paired(data)}
<h2>CPU submission <span>ms per draw sequence</span></h2>
{comparison(scenes, "submit", scores, valid)}
<p>Lower is better. Each row compares 2NN3D with the faster JS renderer for that scene and metric.
Negative numbers indicate less time. {averaging}The ±5% tie band is a practical threshold.
It does not establish statistical significance.</p>
<h2>Scene details</h2>
<nav>{buttons}</nav>
{"".join(panel(s, trials, images, summary) for s in scenes)}
<h2>Adapter size <span>KiB</span></h2>
{table(["Build", "Raw", "Gzip"], sizes)}
<p>Includes bundled renderer code, adapter, shaders and any Wasm binary. The common harness and
generated scene data are excluded. Full games load additional code and assets.</p>
<h2>How to read the run</h2>
<p>Each adapter ran in a fresh page, rotating order over {cfg["repeats"]} rounds.
After {cfg["warmup"]} warmup frames each round recorded {cfg["groups"]} groups of
{cfg["batch"]} frames. Medians pool samples across rounds. The 95th percentile uses nearest rank.</p>
<p><b>Wall</b> includes updates, draws and a blocking pixel read at the end of each group, divided by group
size. CPU submission samples the first draw sequence in each group after its scene update.
GPU queries measure elapsed time across the group, including possible idle gaps, divided by group size.
Missing samples appear as a dash. These intervals overlap.</p>
<p><b>Paced frames</b> render once per browser callback without a blocking read in the timed loop.
CPU includes update and submission. Per-frame GPU results exclude unavailable and disjoint queries.
Gaps measure actual callback starts. Browser and OS scheduling affect them. The synthetic
key event triggers a camera advance at the next callback, timed through readback.
Neither measures physical display latency. The first draw includes local module loading,
scene construction, compilation and readback. Browser caches can persist across pages.</p>
<p><b>Memory</b> shows used JS heap and backing storage from Chromium after garbage collection.
Wasm reports linear memory capacity separately. These counters should not be added and exclude
GPU allocations. Uploads count vertex buffer writes from frame 0 to frame 1 outside timing.</p>
<p><b>Parity</b> checks every RGB channel of each sampled frame against the streaming reference.
The strict test also requires a separate full replay. {scope}</p>
<footer>Base · {baseline}<br>{escape(build["compiler"])}</footer>
</main>
<script>
const tabs = document.querySelectorAll('button');
function select(button) {{
    for (const tab of tabs) tab.setAttribute('aria-pressed', String(tab === button));
    for (const panel of document.querySelectorAll('article')) panel.hidden = panel.id !== button.dataset.scene;
}}
for (const tab of tabs) tab.onclick = () => select(tab);
select(tabs[0]);
</script></html>"""


CSS = """
*{box-sizing:border-box}body{margin:0 auto;max-width:1080px;padding:26px clamp(16px,4vw,56px);
background:#f8f8f5;color:#152e2a;font:16px/1.5 system-ui,sans-serif}
header,nav,.preview{display:flex;gap:12px}header{justify-content:space-between;border-bottom:2px solid;
padding-bottom:10px;letter-spacing:.04em}h1,h2,h3,h4{line-height:1.15;letter-spacing:-.035em}
h1{font-size:clamp(38px,6vw,66px);margin:38px 0 6px}h2{font-size:28px;margin:36px 0 12px}
h3{font-size:28px;margin:0}h4{margin:22px 0 8px;letter-spacing:0}span,small,footer{color:#5b6e68;
font-size:14px;font-weight:400;letter-spacing:0}p{max-width:90ch;color:#425b55;margin:10px 0}
.badge{font-weight:700;color:#164e42;background:#dfebdf;width:fit-content;padding:5px 12px;border-radius:5px}
.scroll{overflow:auto}table{border-collapse:collapse;width:100%;white-space:nowrap;font-variant-numeric:tabular-nums;
font-size:15px}th,td{text-align:right;padding:10px 8px;border-bottom:1px solid #d0dcd7}
thead th{background:#e3eae6;color:#33544d;font-size:13px}th:first-child{text-align:left}
main>.scroll tr:last-child,article tbody tr:first-child{background:#edf3ee;font-weight:650}
.loss{color:#9b4028}.gain{color:#00744d}nav{flex-wrap:wrap;gap:6px;margin-bottom:12px}
button{cursor:pointer;font:inherit;background:none;padding:6px 15px;border:1px solid #b4c5bc;
color:inherit;border-radius:32px}button:hover{background:#e3eae6}
button[aria-pressed=true]{background:#143832;color:white;border-color:#143832}
.preview{background:#143832;color:white;align-items:center;gap:0;border-radius:10px;overflow:hidden}
.preview img{width:62%;display:block}.preview div{padding:26px}.preview p{color:#d1e9e0}
code{overflow-wrap:anywhere}footer{overflow-wrap:anywhere;margin-top:32px;padding:16px 0;border-top:1px solid}
@media(max-width:720px){.preview{display:block}.preview img{width:100%}.preview div{padding:16px}
table,small{font-size:13px}th:first-child{position:sticky;left:0;background:#e3eae6}}
@media print{nav{display:none}article[hidden]{display:block}article{break-before:page}
table,small{font-size:10px}body{padding:0}.preview{color:black}.preview p{color:inherit}}
"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    folder = parser.parse_args().folder
    (folder / "report.html").write_text(report(folder), encoding="utf-8")
