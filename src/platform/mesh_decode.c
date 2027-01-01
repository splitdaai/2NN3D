/* mesh_decode.c: optional worker-only module. Reuse the native OBJ and pack decoders. */

#include <emscripten/emscripten.h>
#include <emscripten/em_macros.h>

#include "../core/mesh_stream_internal.h"

EM_JS_DEPS(mesh_decode, "$stringToUTF8");

enum { MESH_FETCH_TIMEOUT_MS = 15000 };

static mesh_file_t mesh_source = {.path = "/page"};

EM_JS(void, mesh_web_start, (char *key, size_t capacity, size_t limit, int timeout), {
    let active;
    self.onmessage = async event => {
        if (event.data.cancel) {
            if (active) active.abort();
            return;
        }
        active = new AbortController();
        const timer = setTimeout(() => active.abort(), timeout);
        try {
            const request = await fetch(event.data.path, {
                mode: 'same-origin', signal: active.signal
            });
            if (!request.ok || !request.body) throw new Error('Page missing');
            const reader = request.body.getReader();
            const chunks = [];
            let count = 0;
            for (;;) {
                const {done, value} = await reader.read();
                if (done) break;
                count += value.length;
                if (count > limit) {
                    reader.cancel().catch(() => {});
                    throw new Error('Page exceeds file limit');
                }
                chunks.push(value);
            }
            const data = new Uint8Array(count);
            let offset = 0;
            for (const chunk of chunks) {
                data.set(chunk, offset);
                offset += chunk.length;
            }
            FS.writeFile('/page', data);
            stringToUTF8(event.data.key, key, capacity);
            const status = _mesh_web_decode();
            if (status) postMessage({status});
        } catch (error) {
            postMessage({error: true});
        } finally {
            clearTimeout(timer);
            active = null;
            try { FS.unlink('/page'); } catch (error) {}
        }
    };
})

EM_JS(void, mesh_web_post, (void *v, size_t nv, void *i, size_t ni), {
    const vertices = HEAPU8.slice(v, v + nv);
    const indices = HEAPU8.slice(i, i + ni);
    postMessage({vertices, indices}, [vertices.buffer, indices.buffer]);
})

EMSCRIPTEN_KEEPALIVE int mesh_web_decode(void)
{
    mesh_cpu_t cpu = {0};
    mesh_status_t status = mesh_page_read(&cpu, &mesh_source);
    if (status == MESH_OK) {
        mesh_web_post(cpu.vertices, cpu.vertex_count * sizeof(*cpu.vertices),
                      cpu.indices, cpu.index_count * sizeof(*cpu.indices));
    }
    mesh_cpu_deinit(&cpu);
    return status;
}

int main(void)
{
    mesh_web_start(mesh_source.key, sizeof(mesh_source.key), ASSET_PACK_MAX_BYTES,
                   MESH_FETCH_TIMEOUT_MS);
    return 0;
}
