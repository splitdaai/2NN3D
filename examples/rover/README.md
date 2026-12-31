# Rover

Follow the [build instructions](../../README.md#build-and-test), then launch the game from the repository root.

```sh
./build/examples/rover/rover
```

Run `ctest --test-dir build -R rover_compare_test -V` with a display to compare color and grayscale.
The [run spec](compare.json) maps the shared push-jump fixture to forward, strafe and jump
(actions 0, 1 and 5). [Save the captures and measurements](../../docs/run-comparison.md)
to recheck all 300 ticks without a display.

## Controls

| Input | Action |
| --- | --- |
| W A S D or arrows | Drive, or fly in free camera |
| Mouse or right stick | Turn and tilt the chase boom, or look in free flight |
| Left stick | Drive or fly |
| South button | Tap for a short jump or hold for a high jump |
| West or 9, East or 0 | Request a half-strength pulse, or stop it with zero scale |
| Enter | Print a frame of input to the console |
| Space | Tap for a short jump, hold for a high jump, or rise in free camera |
| Left Ctrl | Descend in free camera |
| C or North (Y) | Switch between chase camera and free flight, with a short audio cue |
| F1 | Draw colliders |
| F2 | Preview the next easing curve with a crosswind |
| F3 | Switch between nearest and filtered shadows |
| F4 | Toggle the impact pause, trigger gate and physics readout |
| V or F5 | Cycle fixed shadows, camera-fitted cascades and cascade tint |
| F7 | Cycle exposure, tone mapping and the bright-light comparison described below |
| F8 | Cycle bloom, add a vignette, show stage times, then turn the effects off |
| F9 | Cycle off, 4x MSAA, FXAA and 8x terrain anisotropy within hardware limits |
| M | Toggle a metallic finish on the rover |
| L | Toggle a warm point light and a cool spotlight over the starting lane |
| G | Toggle grass and stones |
| H | Toggle a moving sun, sky and height fog |
| Y | Toggle the draw queue preview |
| B | Show or hide the animated trail flag |
| Tab or Start | Pause or resume in solo play. Tab switches seats in multiplayer |
| R or RB | Reset |
| Esc | Quit |

In solo play the lower HUD shows the current **Camera** and **Reset** bindings.
Rebind either in the pause menu and the prompt updates when you resume.

The **Crate** readout shows how many degrees to turn left or right from the
camera's heading to face the push crate. **Ahead** means it is straight ahead.

Use F9 to compare the edges of the rover and distant ridges with MSAA and FXAA.
Look across the ground at a shallow angle to see the texture detail with ANISO.
The HUD shows N/A when a mode is unavailable. Press F9 again to return to the
unfiltered view and clear the label.

To see the glow, use F7 to select AUTO LIGHT 4X and press F8 once. Look along the
ridge against the sky or the sunlit edges of the crates. Press F8 again
to darken the corners with a vignette. This still works on an 8-bit target. The timing view
reports the most recent GPU times for bloom, display output and game effects in milliseconds.
N/A means no measurement is available for that group.

Run `rover --grayscale`, select FXAA with F9 and the vignette with F8 to use
`reuse_stage_targets`. The vignette writes to the colour texture that FXAA
finished reading. Grayscale reads that result before the HUD is drawn.

F7 begins at neutral output. Press it to double exposure, then compare ACES and AgX
at the same exposure. The next two views return to neutral exposure with ACES and
four times the direct, ambient and sky light. Compare highlights in AUTO LIGHT 4X
with RGBA8 LIGHT 4X, which forces the 8-bit path. They match when float targets are
unavailable. The next press restores the original view.

Press **M** to see the metal finish. Orbit the camera to catch highlights on the
raised edges of the blue panels. A normal map shapes those edges. A packed map
alternates polished and rough metal and keeps the yellow stripe painted. Its red
channel darkens ambient light along panel seams. The polished surfaces reflect the
sky cubemap, with rougher surfaces using blurrier mip levels. The reflection
follows the selected sky intensity. The daylight preview supplies its own
ambient light. Three amber bars use an emissive map and stay lit in shadow.
Press **M** again to restore the original finish.

Run `./build/examples/rover/rover --vehicle=cybertruck --ibl` or use
`?vehicle=cybertruck&ibl=1` in the browser to prefilter the sky at startup.
Compare the roof and side panels at grazing angles with the same drive without
`--ibl`. The roughest reflections now gather light from the whole facing hemisphere.
The moving daylight preview still uses its own sky.

## Proxy lighting

Start with one flag at a time or combine them. In a browser use the matching query
parameters, for example `?baked-bounce=1&live-bounce=1&local-reflections=1`.

```sh
./build/examples/rover/rover --baked-bounce
./build/examples/rover/rover --vehicle=cybertruck --probe-bounce
./build/examples/rover/rover --live-bounce
./build/examples/rover/rover --local-reflections
./build/examples/rover/rover --baked-bounce --live-bounce --local-reflections
```

The bake adds amber light to the left of the starting lane. Live bounce puts a cool patch
ahead and a warm patch around the push crate that moves with it. Use **H** to vary the
sun on the crate. Local reflections start with the metal finish enabled. Orbit the camera
to follow the cool highlight across the roof or use **M** to compare the matte finish.
The lamp and crate approximations only affect lighting.

With `--probe-bounce` or `?vehicle=cybertruck&probe-bounce=1`, drive towards the
push crate. A white work light moves with the vehicle. The orange proxy for the crate
bounces that light onto nearby meshes in the starting lane. Move the crate or drive
away to see the reflected light change. Three of the 27 probes update per draw.
Adding `--baked-bounce` includes the amber emitter in the same starting-lane grid.

For a wet course, run `./build/examples/rover/rover --wet-track`. The terrain receives
a blue water tint and moving ripples. The rover keeps its paint response. Lane lamps
and scattered props start enabled. Toggle **L** to check the light on the ground and
stones, **G** to hide ground cover, and **M** to inspect the paint under the same light.
The preset changes presentation only. Omit the flag for the usual dry course.

Run `./build/examples/rover/rover --vehicle=cybertruck --grain` or open
`rover.html?vehicle=cybertruck&grain=1` to see fine terrain relief. Drive slowly
and orbit the camera. The pattern stays on the ground and fades towards the horizon.
Add `--wet-track` to see how the same relief breaks up specular highlights.
Omit `--grain` for the original surface. The truck, course geometry and grip stay the same.

## Physical controller checks

Run Rover as above. For Chrome, build from the repository root with Emscripten.

```sh
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release
cmake --build build-web --parallel
python3 -m http.server 3000 --bind 127.0.0.1 --directory build-web/examples/rover
```

Open [Rover](http://127.0.0.1:3000/rover.html), focus the canvas and press a controller
button to expose it. Use one pad. Record the commit, OS, browser version, controller
model and connection type with the terminal or DevTools output for each run.

1. Hold left stick forward and right stick right. Press Enter and check that frame time
   and both inputs are positive while driving and turning. Tilt the boom vertically,
   then press C to try free look. Stick rates use up to 0.25 seconds per frame.
2. Return to chase. Hold South and both sticks. Check that only one jump press is
   logged. Unplug while holding them. With mouse and keyboard still, press Enter
   twice. All axes, jump and pressed should be zero. The rover can coast to a stop.
3. Centre the controls and reconnect. In Chrome refocus and tap a non-jump button
   if needed. Sample again, then drive, look and press South once for one new edge.
4. Press West for a 250 ms pulse, then East for zero scale. Repeat using 9 and 0 on a
   pad without rumble. Try 9 while disconnected. Record both the reported result
   and any vibration. Zero means submitted, -2 disconnected, -3 unsupported and
   -4 submission failed. Chrome can deny a submitted request asynchronously.

A contributor reported passing the wired Xbox controller checklist on macOS
desktop and Chrome using the Rover test build from `c2ebf71`.

| Physical run | Drive and look | Unplug, reconnect and jump | Vibration pulse and stop |
| --- | --- | --- | --- |
| Desktop | Pass | Pass | Pass |
| Chrome | Pass | Pass | Pass |

The physical run used one USB controller. The unsupported-device return was
checked with a virtual SDL joystick and a simulated browser controller without
a vibration actuator.

## Drive the Cybertruck

Run `./build/examples/rover/rover --vehicle=cybertruck` or load
[`rover.html?vehicle=cybertruck`](http://localhost:8765/rover.html?vehicle=cybertruck)
after following the [browser instructions](#browser). Click the canvas for mouse capture.
Use **R** to start from the course spawn in chase view.

| In chase view | Truck control |
| --- | --- |
| W / S, Up / Down or left stick vertical | Accelerate forward or reverse |
| A / D, Left / Right or left stick horizontal | Steer the front wheels |
| Left Shift or left trigger | Brake |
| Space or South button | Parking brake |
| Mouse or right stick | Orbit and tilt the camera independently of steering |

Hold **W** to push the crate. Park and orbit to inspect the front wheels as you
steer, then drive over a rise to see the suspension move. The camera recentres
as you drive. **C** still switches to free flight. **M** switches the steel panels
between their authored finish and a nonmetallic preview. The other preview keys below
work in both vehicles.

The truck uses the engine's vehicle controls, wheel rig and bounded physics body.
The rig reads the four hub positions from the [model](assets/meshes/README.md) and
rolls the wheels by actual travel after collision response. **F1** shows the single
axis-aligned box used for contacts. It matches the starting heading most closely.
The body tilts and the wheels follow terrain visually, without individual tire colliders.
The course's positive strafe axis points right, so the drive preset enables
`steer_positive_right` for both keys and gamepads.

Run `./build/examples/rover/rover --vehicle=cybertruck --self-test truck.ppm` with a
display to exercise a turn, wheel rotation, braking and crate contact and save a frame.
The shorthand `--truck-test truck.ppm` runs the same check. CTest runs
`rover_truck_test` without the picture file.
The [asset generator](assets/README.md) rebuilds the GLB with the course.
To check the wheel pivots after importing Meshopt or Draco geometry, run the
[headless truck replay](../../tools/gltf/README.md#checking-a-truck-and-its-wheel-pivots).

The classic rover remains the default. Select it explicitly with `--classic`,
`--vehicle=classic` or `?vehicle=classic`. Multiplayer and rewind use the classic rover only.

## Movement practice

Press **R** to face down the track. Hold **A** to drive left onto the low wooden
platform. Its 20 cm edge is below the 25 cm step limit. Keep going toward the orange
bank. The rover can follow gentle rises but loses traction on the steep face.
**F1** shows the platform's collider.

Look just beyond the platform for the yellow double-chevron sign. Press **C** to fly
around it and see the frame and striped post. The sign is a [Blender model](../../tests/assets/gltf/README.md)
loaded from `assets/meshes/marker.glb`. The generated `assets/marker-world.json` places it
through the engine's [JSON world loader](../../docs/world-loader.md). Its two nodes share
four materials across seven primitives. It is a visual marker with no collider.

Try tapping **Space**, then holding it through the top of a jump. Releasing early
cuts the climb. You can steer in the air, and the descent is faster than the climb.
At 60 Hz a jump still works for five steps after driving off the platform. Pressing
up to six steps before landing queues a jump for touchdown.

## Impact preview

Press **F4**, then jump with **Space** or drive straight into the crate with **W**.
The HUD changes from **IMPACT - READY** to **IMPACT - LAND** or **IMPACT - PROP**
when the rover approaches a contact at 2 m/s or faster. The game holds that pose for
four 60 Hz intervals, about 67 ms. Rendering and input continue. Press **F4** again
to disable the preview. Resetting clears a pending pause.

With **F4** on, press **F1** to see the trigger box halfway to the push crate.
Drive through it with **W**. **GATE** shows the last crossing, **BEGIN** on entry and
**END** on exit. The gate never blocks the rover. **NEAR** counts other bodies touching
a 3 m sphere around the rover, including the gate. **HIT** shows the first solid body slot
and its world normal (X, Y, Z) within 8 m straight ahead. Turn away to see **CLEAR**.

## Trail flag

Press **B** at the starting line. A cyan pennant rises on the right. Watch the fabric
and its shadow swing while the base stays planted. Press **B** again to hide and pause it.

With the flag visible, press **F2** to crossfade between a gentle sway and a gust.
Press **F2** again during the fade to reverse it from the current pose.

Watch the base slide sideways during a gust. Each fixed step extracts root motion
from the [two-joint glTF](assets/meshes/pennant.gltf) and moves the scene node once.
The renderer blends the last two poses using the camera's frame alpha.

Configure with `-DNN3D_ROVER_PENNANT_CROWD=ON` and rebuild Rover to add eight
pennants farther along the course. **B** shows or pauses the whole line.
These flags share 32 samples of the sway clip and draw together at staggered
phases. Only the original flag casts a shadow and responds to **F2** gusts.

## Roof windsock

Hold **W** to inflate the striped windsock, then strafe with **A** or **D**. The mouth
turns first and the tip follows. Jump with **Space** to see it dip on the way up.
Release the keys to let it hang again, or press **R** to reset it immediately.

While parked, press **F2** to send a gust across the roof. The HUD names the curve
as the breeze builds and fades. Each press advances through the 11 curves, then
wraps to linear. A visible pennant also responds to **F2**.

The first **F2** press also starts a wind loop. Drive to hear it rise as the windsock
fills. Press **F2** again while moving to crossfade into the other wind loop over
a quarter second. A higher flutter follows the tip of the windsock. Press **C** for
free flight and circle the rover to hear it move between the speakers. Fly beyond
24 m and back to hear it fade out and return. **R** stops the flutter and silences
the wind until the next preview.

The cloth is the engine's [windsock](../../include/nn3d/windsock.h). It uses a smoothstep
curve for lift, half-life damping for airflow, inflation and heading, and springs for
stretch, pitch and the trailing end. [demo.c](demo.c) sets its size and response, the gust
and the mount, and passes the rover's motion at each fixed step. Its three bands have no
colliders.

## Camera sound

Press **C** near the rover to hear the camera click and a quieter, higher note from the rover.
In free flight, turn to put the rover on one side and press **C** again. The second note pans
with the rover and varies in pitch and gain. Its pitch also responds to the speed
at which the camera approaches or leaves the rover. Fly beyond 24 m before switching
back to hear the click alone. Camera switching also works without a playback device.

## Shadow filtering

Build with `-DNN3D_ROVER_SHADOW_REGIONS=ON` to update only the changing part of the
shadow map. Drive past the stationary crate with the default fixed light volume.
The wheels and body move through the scene while static geometry outside their
projected bounds keeps its depth. Streamed detail uses full refreshes because
a new mesh page can reuse a GPU name. With this option the Cybertruck self-test
draws before and after braking and reports the updated rectangle. Compare the
saved picture against a default build with the same vehicle and display settings.

Press **V** once to fit three shadow maps to the first 50 metres of the view.
Press it again to tint the near, middle and far layers red, green and blue. Drive forward
and watch each boundary follow the camera. A third press restores the fixed map.
**F5** also cycles modes on desktop. Use **V** in a browser to avoid a page refresh.
**F3** works in each mode.

Park beside the crate and press **F3** to compare the edges of its shadow. The HUD
briefly shows the selected mode. Nearest is the default. Filtered blends four
samples to soften the edge.

## Pause menu

In solo play, press **Tab** or **Start** to pause. Use the arrows or D-pad to move
the gold focus bar and **Enter** or **South** to select. You can also click a row.
Press **Escape** or **East** to cancel a change, go back a page or resume play.

- **Camera** and **Reset** accept an unused letter. Choose the other action's
  letter to swap the two. Movement keys stay reserved.
- **Camera Pad** and **Reset Pad** accept North (Y), LB or RB. Selecting the
  other action's button swaps the two. Controller changes last for this session
  and leave keyboard bindings alone. The D-pad, South and East remain available
  for navigation.
- **Marker** points out the push crate, including when it leaves the screen.
  Use **Left** and **Right** to toggle the marker, adjust its size or choose cyan
  or gold. Click either half of the size row to decrease or increase it.

Marker settings last until the game exits. See [Preferences](#preferences) for
how Rover saves the camera mode and keyboard bindings.

## Planar reflection

Run `rover --planar` to drive over a reflective panel on the starting lane.
Look for the rover, sky and push crate in the panel. The panel has no collision body.
The Quality preset reprojects rotations up to 0.35 pixels. Use `--planar=performance`
for 0.75 pixels or `--planar=ultra` for a fresh capture on every visible draw.
Browser builds accept `?planar=quality`, `?planar=performance` and `?planar=ultra`.
All three use a full-size target. Leave the option out for the ordinary course.

Run `rover --vehicle=cybertruck --hybrid-reflections --wet-track` to see the panel
trace reflections across the wet surface. In the browser, add
`hybrid-reflections=1&wet-track=1` to the query string. The hybrid option enables
the panel and works with any of the three refresh presets. Objects outside the
camera view can still appear through the planar capture. Its edges fade toward the
reflection probe or sky lighting.

## Adaptive graphics

Use `--quality=auto120` or `--quality=auto60` for automatic limits during play.
For a browser build use `?quality=auto120` or `?quality=auto60`. The defaults
and `--quality=high` honor the preview controls without adaptive limits.
Choose `--quality=low` to hold the lowest tier manually. The solo self-test
accepts `--quality=low` and checks that the preset uses fewer draws at the same pose.
Run `rover --quality=auto60 --quality-check --self-test` to feed sustained overload
and compare the real high- and low-tier draw counts without moving the rover.

Both automatic modes start at high quality. Sustained scene rendering above the
current budget first caps shadow tiles at 512 pixels, limits fitted shadows to
two cascades and substitutes FXAA when MSAA was requested. A second reduction
skips shadow rendering and bloom. Each tier requires sustained headroom to
recover. Simulation keeps its fixed 60 Hz step and the HUD stays at full
resolution.

`auto60` always uses a 16.67 ms workload budget. `auto120` starts with an
8.33 ms budget and first observes frame cadence. If at least three quarters
of a 48-frame window exceed the cadence threshold (9.38 ms), it checks the
scene workload. At least eight workload observations with at least three
quarters over budget qualify as sustained overload, so delayed GPU queries
can still lead to a lower tier. Cadence is checked again after the new tier
settles. If cadence misses continue at the lowest tier or
without evidence of an overloaded scene, the game adopts the 16.67 ms budget
for the rest of the run. The same check continues after a successful start at
120 Hz. This lets a compositor running near 60 Hz select
the appropriate budget without reducing quality based on time spent waiting
for presentation. The native software pacing period also follows the active
budget when vsync is unavailable. With vsync, the display and compositor
pace rendering. Browser builds follow requestAnimationFrame, so the active
budget can differ from the actual presentation rate.

Quality decisions use CPU scene submission time and newly completed
asynchronous GPU timing queries. Pending queries contribute no GPU work
or headroom, and no-timer devices use CPU samples. Workload timing excludes
window swaps. Long cadence gaps with light measured work clear timing
history. The policy suspends sampling in the pause menu and during explicit
stage profiling.

## Browser

After a [web build](../../README.md#web-build), serve the generated files from the repository root.

```sh
python3 -m http.server 8765 --bind 127.0.0.1 --directory build-web/examples/rover
```

Open `http://localhost:8765/rover.html` and click the canvas to capture the mouse. Esc releases it. Reload the page to restart after quitting.

## DogeOS sign-in

For wallet verification, use the shared [DogeOS sign-in service](../../services/dogeos/README.md)
with [Rover's configuration](dogeos.json). From the service directory, set the TLS and origin
variables described there and run `npm start -- ../../examples/rover/dogeos.json`.
Rover uses Chikyū (chain 6281971), the game page at `/rover.html` and desktop approval at `/pair`.

Build the [optional browser host](../../services/dogeos/web/README.md#build) for interactive
solo play. Press Esc to release the mouse and choose **Sign in**. The HUD distinguishes
a linked wallet from a verified player. Choose **Return to game**, then click the canvas
to resume mouse look.

### Desktop DogeOS sign-in

Install the [desktop dependencies](../../src/dogeos/README.md#desktop-host). Use CMake
3.19 or newer. Set the origin to the same trusted HTTPS site serving the browser host
and the sign-in service. The default is `https://localhost:8443`.

```sh
cmake -S . -B build-desktop -DNN3D_DOGEOS_DESKTOP=ON \
  -DNN3D_ROVER_DOGEOS_ORIGIN=https://play.example.org
cmake --build build-desktop --target rover
./build-desktop/examples/rover/rover
```

In solo play press **1** to sign in. Enter the HUD code in the browser. If the browser
doesn't open, visit `/pair` on the configured site, such as `https://play.example.org/pair`.
Check the game, account and code before signing and approving. Press **3** to cancel
or **1** to log out after sign-in. Closing the browser leaves the game running.
An expired or failed attempt can be retried with **1**. The corresponding gamepad
buttons are right and down on the face of the controller.

### Join a match

Configure the [match server and TLS proxy](../../services/dogeos/README.md#match-passes)
at the sign-in site. Use match name `practice` or set `NN3D_ROVER_MATCH_ID` at build time.
For desktop, build with the sign-in dependencies above and run

```sh
cmake -S . -B build-desktop -DNN3D_DOGEOS_DESKTOP=ON -DNN3D_WSS=ON \
  -DNN3D_ROVER_DOGEOS_ORIGIN=https://play.example.org
cmake --build build-desktop --target rover
./build-desktop/examples/rover/rover --join
```

On the [browser host](../../services/dogeos/web/README.md#build) open
`/rover.html?join=1`. Sign in as usual. The HUD shows **JOINING MATCH** and then
**MATCH JOINED** when the remote server has verified the pass. Sign out to leave.
After **JOIN FAILED**, sign out and back in for a fresh pass. This mode demonstrates
remote match membership while driving locally. Use `--multiplayer` separately for
the local convoy.

### Offline DogeOS sign-in

Run `./build/examples/rover/rover --dogeos-offline` or open `rover.html?dogeos=offline`.
In interactive solo play, the lower HUD shows a simulated [sign-in](../../src/dogeos/README.md).
The code, wallet and player are local fixtures. No wallet, account or network is required.

The sign-in prompt sits above the driving and course bearing prompt. Use the following
`course.txt` bindings to try the flow. The pause menu takes priority while open.

| Action | Key | D-pad | Effect |
| --- | --- | --- | --- |
| `login-advance` | **1** | Right | Show code, pair, sign in as PILOT7, then log out. Press again to retry. |
| `login-decline` | **2** | Left | Decline sign-in while linked. |
| `login-cancel` | **3** | Down | Cancel while pairing or linked. |
| `login-expire` | **4** | Up | Expire an attempt or signed-in session. |

## Chase camera motion

Launch `rover --camera-motion` or open `rover.html?camera_motion=1` in the browser.
Use **C** to return to chase view if you saved the free camera. Accelerate, reverse
and jump with **Space**. The view leads the rover, widens at speed and follows
height changes smoothly. A hard landing on the terrain adds a short shake.
Start without the flag to keep the rigid camera. Multiplayer and scripted tests
always use the rigid camera, regardless of flag order.

## Preferences

The default **C** key switches views. **R** restores chase mode and saves it if
the view changed. Position and orientation always start at the course spawn.

Rover saves the camera mode and pause menu's **Camera** and **Reset** letter keys
together on both platforms. Desktop uses `settings.txt` in the per-user directory
for `nn3d/rover`. The browser uses local storage for the current origin. Older
camera-only settings still use the course's default keys.

The title shows **settings session-only** until Rover loads saved preferences or
successfully saves a change. Restart or reload to restore them. If storage fails
or the saved preferences are invalid, too large, from a newer version or changed by
another session in a field Rover uses, changes stay in memory until restart.
`--self-test` skips the user directory entirely.

## Course

The build copies `assets/` beside the executable. At startup, the rover loads [course.txt](assets/course.txt). Records can appear in any order. Blank
lines and `#` comments are allowed. The loader reports the file and physical line on error.

| Record | Fields |
| --- | --- |
| `player` | X, Z in metres, then rotation quaternion X Y Z W |
| `rock`, `crate`, `push-crate` | X, Z, positive scale, dynamic flag (0 or 1), then quaternion |
| `panel` | Optional mirror (at most one). X, Z, width, height and depth in metres, then RGB tint and reflection mix in [0, 1] |
| `step` | X, Z, width and height in metres for a stationary square platform |
| `axis` | Action followed by `keys POSITIVE NEGATIVE`, `mouse-x`, `mouse-y` or a pad source |
| `edge` | Action and physical key name, for example `edge jump space` |

A course needs one player, at least one prop, one axis and one edge. Quaternions are
normalized. Box props can turn in quarter turns that keep their faces axis-aligned.
For the truck brake, use a one-sided key such as `axis brake keys lshift none`
or a trigger such as `axis brake pad-left-trigger`.
The optional `push-crate` designates one dynamic crate for the scripted push test.
Pair `edge jump space` with `axis jump keys space none` to distinguish a tap from a hold.
The default solo pause controls are `edge pause tab` and `edge pause pad-start`.
Changing these leaves Tab available for switching seats in multiplayer.
For the left stick use `pad-forward` (inverted Y), `pad-left-x` or `pad-left-y`.
The right stick uses `pad-right-x` and `pad-right-y`. Triggers use `pad-left-trigger`
and `pad-right-trigger`. Buttons use names such as `pad-south` or `pad-left-shoulder`
in both `keys` pairs and `edge` records.

Use lowercase key names from `nn3d/input.h`, dropping the `INPUT_KEY_` prefix.
See the shipped course for all action names. To change the default course, follow the [asset generation instructions](assets/README.md).

## Terrain meshlets

Run `./build/examples/rover/rover --vehicle=cybertruck --meshlets` or use
`?vehicle=cybertruck&meshlets=1` in the browser. The terrain keeps one draw per view,
trimming hidden rows of triangles at either end of its index buffer.
Terrain sampling, collision and the shadow pass are unchanged.

To compare the standard 300-tick drive with and without this option, run

```sh
python3 tools/compare_runs.py run --spec examples/rover/compare-meshlets.json \
  --binary build/examples/rover/rover
```

Check for zero changed pixels in the final capture and compare the triangle and draw
counts at each tick.

## Grass preview

Configure with `-DNN3D_ROVER_ROTATE_UPLOADS=ON` to exercise completion-based upload
rotation on the grass in this preview. Stones use ordinary streaming in this mode.

Press **G** to scatter grass and small stones over the course. The first press uploads
one tuft and reuses the existing box mesh with the rock texture. Spawn and prop positions
stay clear. Walk close to see the grass tips bend in the wind while the opaque stones stay
still. In free flight (**C**), back away to see both shrink and disappear by 24 metres.
Press **G** again to hide them. The HUD totals submitted instances and visible cells
across both batches. The **Y** preview takes precedence while both previews are active.

Look just ahead and to the right of the starting point for a taller yellow-green reed
on a grass sample. Its base stays planted as the tip sways. The first view uses the
ordinary tuft. Moving closer requests a denser set of leaf cards for the next frame.
Back away in free flight to release the extra mesh when its projected error falls below
the 18-pixel threshold and hysteresis band. The optional cards have a 3 KiB budget.
The reed uses only a presentation slot and is skipped on a full scene or barren course.

## Daylight

Press **H** while parked beside a crate to start at noon. Watch the shadow stretch
toward sunset and disappear at night. The HUD shows the hour between gust and
shadow notices. One day lasts 48 seconds of frame time, with sunset at 12 seconds,
midnight at 24 and sunrise at 36. **F7** still changes the output curve.

With **G** or **Y** active, the hour appears after the preview counters.
Press **H** again to restore the cube map. The clock and lighting affect only the view.

## Draw queue and mesh detail

Press **Y** to see through the push crate. It still collides, receives shadows and no
longer casts one. Look for gaps between the boards of the fixed crates and the step.
The same alpha cutoff removes those gaps from the shadow map. Their meshes change
as you drive or fly in **C** mode.
Press **Y** again for ordinary rendering. The simulation always uses the same boxes.
The HUD lists draw calls and texture binds across all passes, including presentation.
It counts visible crates in the order fine / trim / box. Gust, shadow and impact notices
take priority.

| Start in preview | Browser query | Closest mesh | Switch to trim | Switch to box |
| --- | --- | --- | --- | --- |
| `rover --lod=full` | `?lod=full` | Fine, 204 triangles | 100 px | 32 px |
| `rover --lod=lean` | `?lod=lean` | Trim, 60 triangles | Already trim | 60 px |

The plain box has 12 triangles. Radii use the height of the drawable in pixels.
A five percent band on either side of each threshold prevents flicker. Preview crates
leave both passes below three pixels or beyond 38 metres. Full is the default preview
in a complete package. Lean skips the fine mesh upload and drops trim sooner.

Use either preset in local play or with `--multiplayer`. For example,
`rover --multiplayer --lod=lean` or `?multiplayer=1&lod=lean` keeps the convoy
rows below the mesh counts. Tab still switches seats. The scripted camera tour
is a separate solo run. Start it without `--multiplayer`, `--rewind` or `--self-test`.

### Prepare optional uploads in spare frames

Start with `rover --vehicle=cybertruck --warm-detail` or
`?vehicle=cybertruck&warm-detail=1`. This trades a little startup time and CPU memory
for earlier uploads. It decodes the packaged preview meshes before play, then uses
[GPU timing](../../include/nn3d/gpu_schedule.h) to upload at most one mesh per frame.
The first upload includes the cutout texture. Each job needs an estimated 1 ms of
headroom within the 120 Hz budget. Timings are delayed, so this is a scheduling hint,
not a deadline guarantee.

**Y** immediately uploads any remaining detail, even without timer support. Opening in
preview, streaming pages and the scripted tour bypass this option. Render settings,
shadows and the mesh thresholds stay unchanged. Run `rover --vehicle=cybertruck
--warm-detail --self-test` to exercise a partial upload followed by immediate demand.

### Compare the two presets

```sh
./build/examples/rover/rover --lod=full --lod-run
./build/examples/rover/rover --lod=lean --lod-run
```

In a browser use `rover.html?lod=full&lod-run=1` and `rover.html?lod=lean&lod-run=1`.
The camera backs away from the first fixed crate to the edge of the course without
moving the simulation or opening user settings. Keep the tab in front. Each run
warms up at the first pose for 12 callbacks and measures 120 poses, one per frame.
A resize invalidates the run. Compare runs with the same reported `size`. The terminal
or browser console reports total triangles including shadows and presentation, median and
nearest-rank p95 frame intervals in nanoseconds, and frames at each level for that crate.
Intervals include presentation and the wait for the next callback.

For a capture replace `--lod-run` with `--lod-frame=N`, or use `?lod=full&lod-frame=N`.
This retraces the same history and holds pose N, numbered 0 to 119. If trim and box
both appeared, compare the poses on either side of `fine + trim`, the first box frame.

Both presets normally download every packaged mesh. To omit the finest mesh, build
in a separate directory with `emcmake cmake -S . -B build-thin -DCMAKE_BUILD_TYPE=Release
-DNN3D_ROVER_THIN=ON` and `cmake --build build-thin --target rover`. This web package
defaults to lean. Full still uses its own trim threshold but starts at trim (`cap=1`).
Compare the four files `rover.html`, `rover.js`, `rover.wasm` and `rover.data` in both builds,
then check actual transfer bytes with the same server compression and cache disabled.

### Streamed mesh preview

Run `./build/examples/rover/rover --lod=stream` on desktop. Press **Y** to toggle
the preview. The 12-triangle box is always available. Visible crates can request
a trim or fine mesh using a three-pixel screen error threshold. The preview allows
32 KiB of uploads per frame and 44 KiB of resident optional geometry. The counters
show what was drawn, including a coarser version while a page loads.

Try `./build/examples/rover/rover --vehicle=cybertruck --lod=predict` to prefetch
one page while driving. The chase view uses the vehicle's velocity to look 0.4 seconds
ahead. Pausing or switching to the free camera restores demand-only streaming.
The detail thresholds and byte limits stay the same.

On desktop add `--lookahead` to `--lod=stream` to prepare detail as you turn or
move. The preview samples the next 125 and 250 milliseconds. A second worker can
hold up to two decoded crate pages in 44 KiB of CPU payload, excluding temporary
decode memory. It drops stale predictions on a camera cut. While active, camera
lookahead takes precedence over `--lod=predict`. Only the main view and reflection
can request uploads. The same upload and GPU limits apply.

For a dedicated browser package, activate Emscripten and run

```sh
emcmake cmake -S . -B build-stream -DCMAKE_BUILD_TYPE=Release -DNN3D_ROVER_STREAM=ON
cmake --build build-stream --target rover
python3 -m http.server 8765 --bind 127.0.0.1 --directory build-stream/examples/rover
```

Open [the near camera](http://127.0.0.1:8765/rover.html?lod=full&lod-frame=0).
The stream build removes both optional meshes from `rover.data` and stages them
in `assets/meshes` alongside the worker script in the package. The worker requests
only visible detail by default. Try `?vehicle=cybertruck&lod=predict` in the stream build
to enable the same prediction. With `?lod=lean` requests stop at trim. Use a separate build
directory for `NN3D_ROVER_THIN`, which omits the fine file entirely.

## KTX2 rock texture

The default game uses the generated BMP. To try a matching lossless KTX2, start
at the repository root with [the KTX tools](../../tools/compilation.md#ktx2-textures)
on PATH. These commands put all generated files in a new build directory.

```sh
mkdir build-rock
(cd examples/rover/tools && python3 -B -c '
import sys
from gen_assets import rgb_png, rock_color
sys.stdout.buffer.write(rgb_png(64, 64, rock_color))') > build-rock/source.png
python3 -B tools/compile_ktx.py --target lossless build-rock/source.png build-rock/texture.ktx2
cmake -S . -B build-rock -DNN3D_ROVER_KTX2="$PWD/build-rock/texture.ktx2"
cmake --build build-rock --target rover
build-rock/examples/rover/rover --vehicle=cybertruck --self-test build-rock/frame.ppm
```

Use the same CMake setting with `emcmake` for WebGL. GPU block targets can
change the original rock detail. The build retains the portable fallback BMP,
so selecting a KTX2 adds a file to the package.

## Terrain pack

Rover reads the terrain colour from [`assets/textures/terrain.pack`](assets/textures/terrain.pack)
when it loads its scene. The default web build includes the shard in `rover.data`.

For a separate terrain request, run `emcmake cmake -S . -B build-split -DCMAKE_BUILD_TYPE=Release
-DNN3D_ROVER_SPLIT_ASSETS=ON` and `cmake --build build-split --target rover`. Serve the output
with its `assets/textures/terrain.pack` file. The browser fetches the shard and stages it
in the virtual filesystem during Emscripten's `preRun` before Rover starts. The
[platform guide](../../src/platform/README.md#shipped-asset-packs) describes both
packaging modes.

### Incremental build checks

Run `python3 examples/rover/tools/test_assets.py` from the repository root to check native
staging. With Emscripten active, add `--web` to check the thin preload and separate terrain
pack. Each run rebuilds a temporary copy of the game after editing, adding and removing assets.

## Grayscale rendering

Run `rover --grayscale` to render the world in grayscale before drawing the HUD. Use `rover.html?grayscale=1` for the same effect in a browser.
To save a frame from the native self-test, run `./build/examples/rover/rover --self-test frame.ppm` from the repository root. Add `--grayscale` to capture a grayscale frame.

## Source

[game.c](game.c) implements the nn3d callbacks. [rover.c](rover.c) manages the window and advances the simulation at a fixed timestep. [demo.c](demo.c) sets up the scene, camera, and lighting. [selftest.c](selftest.c) runs the scripted driving checks for `--self-test`.

## Two-driver practice

Start the optional multiplayer mode from the repository root.

```sh
./build/examples/rover/rover --multiplayer
```

For WebGL, build with Emscripten and serve the web build over HTTP. Open
`examples/rover/rover.html?multiplayer=1`. Both builds run one fixed-tick room
and two clients in process. They use separate seeded loopback links with 40 ms
one-way delay and 10% packet loss. No external server is required.

- Wait for the steering guide to arrive. Drive with **WASD** or the arrows.
  Use the mouse to turn and **Tab** to take the other driver's seat. The
  unattended rover follows a circular course using the guide sent by the host.
- The rover with the mast is yours. Your client predicts its motion immediately
  and reconciles it with the server. The other rover plays back six ticks behind
  the estimated server time. **R** resets both. **C** switches to free flight.
- This mode uses planar driving projected onto the terrain. Props stay in place.
  Jumping, collision response and the **F4** impact preview belong to solo play.

The first HUD row shows the selected player, round-trip time from input receipts,
estimated input loss in percent and total bytes sent plus received in the last
second. The second shows prediction corrections per second, mean correction
distance in metres and the server's running count of repeated inputs.

The host sends a 312-byte guide of compressed steering vectors and rotations
on a dedicated reliable channel. Inputs and typed pose snapshots use a separate
route. The engine's [client session](../../include/nn3d/client.h) runs the connection, retries
and byte budget for each driver. The deterministic handshake cookies are for this isolated simulation only.

Run `ctest --test-dir build -R rover_multiplayer_test --output-on-failure` with
a display or an offscreen GL driver to exercise both views and draw the HUD.

## Prediction and rewind

Run `./build/examples/rover/rover --rewind` or open `rover.html?rewind=1` to watch a
repeating solo example. It scripts a short drive and adds a small prediction error.

- Rover saves the player at tick 40, restores that checkpoint and replays 12 steps for that
  player alone. The HUD counts the steps.
- A spring smooths the correction on a separate display graph. Watch the remaining error in
  centimetres fall to zero while the corrected simulation stays still.
- A downward probe through the checkpoint reports `HISTORY 40 HIT` alongside `LIVE 52 CLEAR`.
  The HUD uses the tick that the stored physics history actually sampled.

This scripted run repeats without input. Press Escape to quit. It uses the solo course
and does not load camera settings. Run it separately from `--multiplayer`. For a
one-frame check at the correction, run `rover --rewind --self-test`. To save that same
checked frame, append a PPM path, for example `rover --rewind --self-test replay.ppm`.
