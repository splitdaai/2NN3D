import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, writeFileSync, mkdtempSync, rmSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { gzipSync } from 'node:zlib';
import { build } from 'esbuild';

mkdirSync('build', { recursive: true });
const root = '../..';
const gfx = root + '/src/gfx';
const run = (cmd, args, input) => execFileSync(cmd, args, { input, maxBuffer:32<<20, stdio: ['pipe','pipe','inherit'] });

// Keep the original comparison reproducible. Also measure both JS engines with
// the same constant-white shader selected by the optimized C renderer.
const args = process.argv.slice(2);
if (args.includes('--original') && args.includes('--shared-white'))
    throw Error('Select one shader control.');
const shared = !args.includes('--original');
const separate = args.includes('--separate') || !shared;
const sameIndices = args.includes('--shared-indices');
if (sameIndices && !shared) throw Error('Shared indices require the matched shader.');
const fixture = 'build/orbit.bin';
if (args.includes('--orbit') && !existsSync(fixture))
    throw Error('Prepare the Cybertruck drive first. See tests/benchmark/ORBIT.md.');
run(process.env.CC || 'cc', ['-I'+gfx, '-x', 'c', '-', '-o', 'build/shaders'], `
#include <stdio.h>
#include "glsl_instances.c"
int main(void) {
    puts(GLSL_INSTANCE_VERT);
    putchar(0);
    puts(${shared ? 'GLSL_INSTANCE_PLAIN_FRAG' : 'GLSL_INSTANCE_SOLID_FRAG'});
    putchar(0);
    puts(GLSL_INSTANCE_FACE_VERT);
    putchar(0);
    puts(GLSL_INSTANCE_FACE_FRAG);
    return 0;
}`);
const [vertex, fragment, faceVertex, faceFragment] = run('build/shaders', []).toString().split('\0');
writeFileSync('build/shaders.mjs', 'export const vertex=' + JSON.stringify(vertex) +
    ',fragment=' + JSON.stringify(fragment) +
    ',faceVertex=' + JSON.stringify(shared ? faceVertex : null) +
    ',faceFragment=' + JSON.stringify(shared ? faceFragment : null) + ';\n');

// Only link the renderer under test. The benchmark owns the browser event loop and context.
function compile(source, stream) {
    const gfx = source + '/src/gfx';
    const core = source + '/src/core';
    run('emcc', [
        ...(stream ? ['-DBENCH_STREAM'] : []),
        '-std=c11', '-Wall', '-Wextra', '-Wconversion', '-Wshadow', '-Werror', '-O3', '-flto', '-DNDEBUG',
        '-I'+source+'/include', '-I'+source+'/third_party', '-I'+gfx, 'adapter.c',
        ...['render', 'render_metrics', 'render_instances', 'render_shadow', 'glsl_instances',
            'glsl', 'mesh_gpu', 'texture', 'shader', ...(stream ? [] : ['render_parts', 'render_faces'])]
            .map(n => gfx + '/' + n + '.c'),
        ...['mesh','mat','scatter','vec','scene','light','appearance'].map(n => core + '/' + n + '.c'),
        '-sMIN_WEBGL_VERSION=2', '-sMAX_WEBGL_VERSION=2', '-sMODULARIZE', '-sEXPORT_ES6',
        '-sENVIRONMENT=web', '-sFILESYSTEM=0', '-sINITIAL_HEAP=524288', '-sALLOW_MEMORY_GROWTH',
        '-sEXPORTED_RUNTIME_METHODS=GL,HEAPF32,HEAPU32',
        '-sEXPORTED_FUNCTIONS=_malloc,_free,_bench_init,_bench_add,_bench_draw' +
            (stream ? '' : ',_bench_begin,_bench_piece,_bench_end'),
        '--no-entry', '-o', stream ? 'build/stream.mjs' : 'build/engine.mjs'
    ]);
}

// An optional local Git revision supplies the unmodified engine for the streaming control.
const ref = args.find(arg => !['--shared-white','--original','--orbit','--separate','--shared-indices'].includes(arg));
let baseline = null;
if (ref) {
    baseline = run('git', ['rev-parse','--verify','--end-of-options', ref+'^{commit}']).toString().trim();
    const dir = mkdtempSync('build/base-');
    try {
        run('tar', ['-x', '-C', dir], run('git', ['-C', root, 'archive', baseline,
            'include', 'src/core', 'src/gfx', 'third_party/stb_image.h']));
        compile(dir, true);
    } finally {
        rmSync(dir, {recursive:true});
    }
} else {
    compile(root, true);
}
compile(root, false);
const manifest = { baseline, rigid:separate ? 'separate' : 'grouped',
    faceIndices:sameIndices ? 'shared' : 'renderer',
    shader:shared ? 'shared-white' : 'white-vs-solid', versions: JSON.parse(readFileSync('package.json')).dependencies,
    compiler: run('emcc',['--version']).toString().split('\n')[0], bundles: {} };
for (const name of ['nn3d','stream','three','babylon','runner']) {
    const output = 'build/' + name + '.js';
    const entry = name === 'stream'
        ? {entryPoints:['nn3d.mjs'], alias:{'benchmark-wasm':'./build/stream.mjs'}}
        : {entryPoints:[name+'.mjs'], alias:{'benchmark-wasm':'./build/engine.mjs'}};
    const define = {BENCH_SEPARATE:JSON.stringify(separate),
        BENCH_SHARED_INDICES:JSON.stringify(sameIndices)};
    await build({...entry, define, outfile: output, format:'esm', target:'es2022',
        bundle:true, minify:true, legalComments:'eof'});
    const parts = [output];
    if (name === 'nn3d') parts.push('build/engine.wasm');
    if (name === 'stream') parts.push('build/stream.wasm');
    manifest.bundles[name] = parts.map(file => {
        const bytes = readFileSync(file);
        return {file, sha256:createHash('sha256').update(bytes).digest('hex'), raw:bytes.length, gzip:gzipSync(bytes, {level:9}).length};
    });
}
if (existsSync(fixture)) {
    const file = fixture;
    const bytes = readFileSync(file);
    manifest.bundles.orbit = [{file, sha256:createHash('sha256').update(bytes).digest('hex'),
                               raw:bytes.length, gzip:gzipSync(bytes).length}];
}
writeFileSync('build/manifest.json', JSON.stringify(manifest, null, 2));
console.log(manifest);
writeFileSync("build/index.html", '<!doctype html><title>2NN3D benchmark</title><link rel="icon" href="data:,"><canvas></canvas>');
