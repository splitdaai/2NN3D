// Emscripten imports. Heap views are borrowed only during the synchronous call.
addToLibrary({
    web_device_mode() {
        return Module['instanceDevice']?.mode() || 0;
    },
    web_gpu_upload(owner, mesh, upload) {
        const u = upload >>> 2;
        const items = HEAPU32[u], count = HEAPU32[u+1], radius = HEAPF32[u+2];
        const i = mesh >>> 2;
        const verts = HEAPU32[i], indices = HEAPU32[i+1];
        const nv = HEAPU32[i+2], ni = HEAPU32[i+3];
        return Module['instanceDevice'].upload(owner,
            HEAPU8.subarray(verts, verts + nv * 48),
            HEAPU8.subarray(indices, indices + ni * 4),
            HEAPU8.subarray(items, items + count * 32), radius);
    },
    web_gpu_update(owner, first, items, count) {
        return Module['instanceDevice'].update(owner, first, HEAPU8.subarray(items, items + count * 32));
    },
    web_gpu_draw(owners, count, view) {
        const i = owners >>> 2, j = view >>> 2;
        return Module['instanceDevice'].draw(HEAPU32.subarray(i, i + count),
                                             HEAPF32.subarray(j, j + 27));
    },
    web_gpu_release(owner) {
        Module['instanceDevice']?.release?.(owner);
    }
});
