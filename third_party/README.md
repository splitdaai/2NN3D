The vendored [stb_image](https://github.com/nothings/stb) header offers a choice of the MIT licence or a public domain dedication. Both notices are at the end of [stb_image.h](stb_image.h).

The experimental pipeline uses [cgltf 1.15](https://github.com/jkuhlmann/cgltf/releases/tag/v1.15) under the MIT licence. The full notice is in [cgltf.h](cgltf.h). Its implementation builds only when NN3D_PIPELINE is enabled.

It is compiled with warnings disabled because the upstream header is not `-Wconversion` clean. The engine includes only the declarations.
