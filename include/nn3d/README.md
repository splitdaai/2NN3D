# Public headers

Public headers, included as `"nn3d/<module>.h"`. Each exposes one status enum and the functions callers use. `game.h` is the exception: it declares four functions the game defines and the engine calls. Headers for `src/core` modules pull in neither SDL nor OpenGL.
