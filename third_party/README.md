# Third-party libraries

The vendored [stb_image](https://github.com/nothings/stb) header offers a choice of the MIT licence or a public domain dedication. Both notices are at the end of [stb_image.h](stb_image.h).

It is compiled with warnings disabled because the upstream header is not `-Wconversion` clean. The engine includes only the declarations.

[cgltf 1.15](https://github.com/jkuhlmann/cgltf/releases/tag/v1.15) by Johannes Kuhlmann
parses glTF 2.0 files. The unmodified [header](cgltf.h) includes its MIT licence.
Only the separate implementation target builds with warnings disabled for this dependency.
