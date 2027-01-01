# Spaceship assets

## Flight route

[route.txt](route.txt) lists six gate centers in meters for the local example. Use one
`gate x y z fx fy fz` record per line, with a centre and the direction of forward travel. Blank lines
and `#` comments are allowed. Each line may contain up to 256 bytes before its newline.
The renderer and the pilot read the same route.

## Meshes

[body.obj](meshes/body.obj) and [wings.obj](meshes/wings.obj) share the same local space.
The multipart uploader appends the arrowhead body first and the two-sided winglets second.
Neutral part tints let the local and remote pilots share the same geometry with their
own blue and magenta finishes. To colour just the winglets, supply a different tint
on their `render_parts_append` call. Both use a single drawable per pilot.

The [asset compiler](../../../docs/compilation.md) packages both parts for the compact
web build. The [desktop preview](#desktop-preview) loads [hull.obj](meshes/hull.obj) as
a single mesh. Keep its ten triangles in the same draw order when editing either part.

[rail.obj](meshes/rail.obj) is a cube scaled to form the gate rails and windsock bands.
At load time the course batches eight rails into one mesh shared by the six gates.
Each gate uses its own route centre and facing. The windsock bands move independently.

The six gate positions and the meshes
come from [splitdaai's original Spaceship example](https://github.com/splitdaai/2NN3D/blob/46819b86c1324f5e4cf8b1601e62fb745bc74967/examples/spaceship/course.c#L8-L24).
They use the [project MIT licence](../../../LICENSE).

[folding.gltf](meshes/folding.gltf) uses the same hull vertices and faces with two
wingtip morph targets and looping hover and cruise weight clips. Regenerate this
project-licensed variation with `python3 examples/spaceship/tools/folding.py` from
the repository root.

## Grayscale effect

[grayscale.frag](grayscale.frag) contains Alex Lewis's
[Rover luminance shader](https://github.com/StealthDobie/2NN3D/commit/5fa50ab3b039a97b9e5dd92dd1ef9fd4314c4086)
under the [project MIT licence](../../../LICENSE). Spaceship loads it for `--grayscale`.

## Desktop preview

[hull.material](hull.material) uses nine whitespace-separated numbers for the linear tint
RGB, emissive RGB, emission strength, metallic and roughness. Metallic and roughness range
from 0 to 1. The other values must be finite and nonnegative.
[preview.frag](preview.frag) copies the scene unchanged. Its active uniforms can include
`float u_time` and `vec2 u_resolution` alongside the required `sampler2D u_scene`. Write
to `out vec4 f_color` and omit the GLSL version line. Both files were created for this
example under the [project MIT licence](../../../LICENSE).

## Camera cue

`switch.wav` is the [original nn3d camera cue](https://github.com/StealthDobie/2NN3D/commit/b3cfbad17326cc9d0b8f075aa88ee2c0f3b6ecbc)
by Alex Lewis, distributed under the [project MIT licence](../../../LICENSE).
The file contains a 660 Hz tone tapered with a squared sine envelope.
To reproduce it, run this from the repository root.

```sh
python3 - <<'PY'
import math
import struct
import wave

rate = 22050
frames = rate // 8
with wave.open("examples/spaceship/assets/switch.wav", "wb") as clip:
    clip.setparams((1, 2, rate, frames, "NONE", "not compressed"))
    samples = (int(7000 * math.sin(math.pi * i / frames) ** 2
                   * math.sin(math.tau * 660 * i / rate)) for i in range(frames))
    clip.writeframes(b"".join(struct.pack("<h", sample) for sample in samples))
PY
```
