# Contributing to nn3d

For a vulnerability, follow the [private reporting instructions](SECURITY.md).

## Contribution requirements

- Use the [write-legible-c skill] for all C code, including headers and tests.
- Implement every engine feature in the [Rover demo](examples/rover/README.md) so contributors
  can run it and see the feature in action.
- Test engine behaviour in the engine suite. Avoid duplicating those checks in the demo.
  Add a demo test only when it is essential to verify behaviour specific to the application.

[write-legible-c skill]: https://github.com/7etsuo/write-legible-c/blob/main/plugins/write-legible-c/skills/write-legible-c/SKILL.md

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
