# Contributing to nn3d

For a vulnerability, follow the [private reporting instructions](SECURITY.md).

## Contribution requirements

- Use the [write-legible-c skill] for all C code, including headers and tests.
- Demonstrate every engine feature in at least one example. Start with
  [Spaceship](examples/spaceship/README.md) for new features. Use
  [Rover](examples/rover/README.md) for terrain and ground vehicles. Keep its animation
  and material examples and both games' application checks.
- Keep examples to assets, data and the code that connects them to the engine. Any other
  behaviour an example needs is a general engine feature that the example configures. When an
  example shows a gap, open an issue for the engine feature. Once a maintainer accepts it, add
  the feature in its own pull request with headless tests, then use it in the example.
- Put a network service that games can share in its own folder under `services/`, as with
  [DogeOS sign-in](services/dogeos/README.md). An example supplies only its settings.
- Test engine behaviour in the engine suite. Avoid duplicating those checks in the demo.
  Add a demo test only when it is essential to verify behaviour specific to the application.

[write-legible-c skill]: https://github.com/7etsuo/write-legible-c/blob/main/plugins/write-legible-c/skills/write-legible-c/SKILL.md

## Checking C sources

From the repository root, use Python 3.11 or newer in a virtual environment.

```sh
python3 -m venv build/checks
build/checks/bin/python -m pip install -r tools/requirements.txt
build/checks/bin/python -B tools/test_check_c.py
build/checks/bin/python tools/check_c.py
```

CI checks project C files and headers, including tests and examples. It flags tabs, lines over
100 columns, functions over 40 lines including the signature and braces, and more than four
parameters. Each static function needs a prototype with a contract comment directly above it.
Place prototypes before the first definition that can compile alongside them. The checker reads
all branches and treats alternatives of the same preprocessor conditional as mutually exclusive.
It checks include ownership and example names against the [engine boundaries](AGENTS.md#boundaries).
The compiler checks types. Reviewers still check contract accuracy, ownership and decomposition.

## How games are made

nn3d has no editor, and it isn't heading towards one. A game is C code plus text data. Worlds,
tuning, bindings and asset lists live in files that a person or an agent can read, diff and
change, and loaders turn them into the configuration structs the engine already takes. For
example, [Rover's course file](examples/rover/assets/course.txt) describes the player, props and
controls, and its [loader](examples/rover/course.c) turns those records into the structs the game
passes to the engine.

The rest of the work runs from the command line too, from generating assets and building the
game to replaying inputs and checking the results. A course change can be reviewed as a diff, and
the same run can be reproduced on another machine.

So when a feature gives a game something to author, the natural shape is a text format with a
loader and a headless check, not a panel. A loader that names the file, line and field it
rejected lets the next person, or agent, fix the problem without a debugger. In-game menus and
HUDs are part of a game; this is about how games are built.

## Submitting a change

1. Find or open a [GitHub issue](https://github.com/StealthDobie/2NN3D/issues) for the change.
2. Start a branch from `main`. If you don't have write access, push the branch to your fork.
3. Build and run the [tests](tests/README.md). Add a headless test for changes to core behaviour.
   If a renderer reference image changes, include the before and after images in the PR.
4. Open a pull request against `main`. Include `Closes #N`, describe what changed, and list the
   tests you ran. Ask another contributor with write access to approve the changes before merging.

The [README](README.md#build-and-test) has the build commands.
[AGENTS.md](AGENTS.md) explains the C style and the boundaries between engine modules.

## Maintainers

The [main ruleset](.github/rulesets/main.json) requires one approving review and dismisses
approvals when the diff changes. It also blocks force pushes and deletion. It has no bypass
actors. CI still runs on pull requests.

GitHub only enforces the ruleset once it is installed in repository settings. To install it
for the first time, go to **Settings → Rules → Rulesets → New ruleset → Import a ruleset**
and select the JSON file. Verify that enforcement is active and that the target is `main`.
