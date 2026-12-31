import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, writeFileSync, mkdtempSync, rmSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { gzipSync } from 'node:zlib';
import { build } from 'esbuild';
import { GRIT_SIZE } from './grit.mjs';

mkdirSync('build', { recursive: true });
const root = '../..';
const gfx = root + '/src/gfx';
const run = (cmd, args, input) => execFileSync(cmd, args, { input, maxBuffer:32<<20, stdio: ['pipe','pipe','inherit'] });

// Keep the original comparison reproducible. Also measure both JS engines with
// the same constant-white shader selected by the optimized C renderer.
const args = process.argv.slice(2);
const full = args.includes('--full-scene');
const split = args.includes('--split-tints');
const textured = args.includes('--textured');
if (textured && !args.includes('--orbit')) throw Error('--textured requires --orbit.');
if (['--original','--shared-white','--textured'].filter(mode => args.includes(mode)).length > 1)
    throw Error('Select one shader control.');
const shared = !textured && !args.includes('--original');
const separate = args.includes('--separate') || args.includes('--original');
const sameIndices = args.includes('--shared-indices');
if (sameIndices && !shared) throw Error('Shared indices require the matched shader.');
const fixture = 'build/orbit.bin';
if (args.includes('--orbit') && !existsSync(fixture))
    throw Error('Prepare the Cybertruck drive first. See tests/benchmark/ORBIT.md.');
run(process.env.CC || 'cc', ['-I'+gfx, 'grit.c', '-x', 'c', '-', '-lm', '-o', 'build/shaders'], `
#include <stdio.h>
#include "glsl_instances.c"
#include "grit.h"
int main(int argc, char **argv) {
    if (argc > 1) {
        static uint8_t tile[GRIT_BYTES];
        if (!grit_pixels(tile, sizeof(tile))) return 1;
        return fwrite(tile, 1, sizeof(tile), stdout) != sizeof(tile);
    }
    puts(GLSL_INSTANCE_VERT);
    putchar(0);
    puts(${shared ? 'GLSL_INSTANCE_PLAIN_FRAG' : 'GLSL_INSTANCE_SOLID_FRAG'});
    putchar(0);
    puts(GLSL_INSTANCE_FACE_VERT);
    putchar(0);
    puts(GLSL_INSTANCE_FACE_FRAG);
    putchar(0);
    puts(GLSL_SHADOW_TEST);
    return 0;
}`);
if (textured) {
    const pixels = run('build/shaders', ['grit']);
    if (pixels.length !== GRIT_SIZE * GRIT_SIZE * 4) throw Error('Invalid terrain tile');
    writeFileSync('build/grit.rgba', pixels);
}
const [vertex, fragment, faceVertex, faceFragment, shadowTest] = run('build/shaders', []).toString().split('\0');
// Keep both JS controls on their original packed scale/RGB attribute and identical arithmetic.
function packedVertex(source) {
    const fields = 'layout(location = 7) in float a_scale;\nlayout(location = 8) in vec3 a_tint;';
    if (!source.includes(fields)) throw Error('Unexpected instance shader layout.');
    return source.replace(fields, 'layout(location = 7) in vec4 a_scale_tint;')
        .replaceAll(/\ba_scale\b/g, 'a_scale_tint.x').replaceAll(/\ba_tint\b/g, 'a_scale_tint.yzw');
}
writeFileSync('build/shaders.mjs', 'export const vertex=' + JSON.stringify(packedVertex(vertex)) +
    ',fragment=' + JSON.stringify(fragment) +
    ',faceVertex=' + JSON.stringify(shared ? packedVertex(faceVertex) : null) +
    ',shadowTest=' + JSON.stringify(full ? shadowTest : null) +
    ',faceFragment=' + JSON.stringify(shared ? faceFragment : null) + ';\n');

// Only link the renderer under test. The benchmark owns the browser event loop and context.
function compile(source, stream) {
    const gfx = source + '/src/gfx';
    const core = source + '/src/core';
    run('emcc', [
        ...(stream ? ['-DBENCH_STREAM'] : split ? ['-DBENCH_SPLIT_TINTS'] : []),
        ...(textured ? ['-DBENCH_GRIT_SIZE='+GRIT_SIZE] : []),
        '-std=c11', '-Wall', '-Wextra', '-Wconversion', '-Wshadow', '-Werror', '-O3', '-flto', '-DNDEBUG',
        '-I'+source+'/include', '-I'+source+'/third_party', '-I'+gfx, 'adapter.c',
        ...['render', 'render_metrics', 'render_instances', 'render_shadow', 'glsl_instances',
            'glsl', 'mesh_gpu', 'texture', 'shader', ...(stream ? [] : ['render_parts', 'render_faces'])]
            .map(n => gfx + '/' + n + '.c'),
        ...['mesh','mat','scatter','vec','scene','light','appearance'].map(n => core + '/' + n + '.c'),
        ...[core+'/meshlets.c', gfx+'/light_tiles.c', gfx+'/render_forward.c',
            gfx+'/render_tints.c'].filter(existsSync),
        '-sMIN_WEBGL_VERSION=2', '-sMAX_WEBGL_VERSION=2', '-sMODULARIZE', '-sEXPORT_ES6',
        '-sENVIRONMENT=web', '-sFILESYSTEM=0', '-sINITIAL_HEAP=524288', '-sALLOW_MEMORY_GROWTH',
        '-sEXPORTED_RUNTIME_METHODS=GL,HEAPF32,HEAPU32',
        '-sEXPORTED_FUNCTIONS=_malloc,_free,_bench_init,_bench_add,_bench_draw' +
            (stream ? '' : ',_bench_begin,_bench_piece,_bench_end') + (textured ? ',_bench_grit' : ''),
        '--no-entry', '-o', stream ? 'build/stream.mjs' : 'build/engine.mjs'
    ]);
}

// An optional local Git revision supplies the unmodified engine for the streaming control.
const ref = args.find(arg => !['--split-tints','--full-scene','--shared-white','--original','--orbit','--separate','--shared-indices','--textured'].includes(arg));
let baseline = null;
if (ref) {
    baseline = run('git', ['rev-parse','--verify','--end-of-options', ref+'^{commit}']).toString().trim();
    const dir = mkdtempSync('build/base-');
    try {
        run('tar', ['-x', '-C', dir], run('git', ['-C', root, 'archive', baseline,
            'include', 'src', 'third_party/stb_image.h']));
        compile(dir, true);
    } finally {
        rmSync(dir, {recursive:true});
    }
} else {
    compile(root, true);
}
compile(root, false);
const manifest = { baseline, ...(split && {splitTints:true}), ...(full && {pipeline:'full-scene-v1'}), rigid:separate ? 'separate' : 'grouped',
    faceIndices:sameIndices ? 'shared' : 'renderer',
    shader:textured ? 'shared-grit' : shared ? 'shared-white' : 'white-vs-solid',
    versions: JSON.parse(readFileSync('package.json')).dependencies,
    compiler: run('emcc',['--version']).toString().split('\n')[0], bundles: {} };
for (const name of ['nn3d','stream','three','babylon','runner']) {
    const output = 'build/' + name + '.js';
    const entry = name === 'stream'
        ? {entryPoints:['nn3d.mjs'], alias:{'benchmark-wasm':'./build/stream.mjs'}}
        : {entryPoints:[name+'.mjs'], alias:{'benchmark-wasm':'./build/engine.mjs'}};
    const define = {BENCH_FULL_SCENE:JSON.stringify(full), BENCH_SEPARATE:JSON.stringify(separate), BENCH_TEXTURED:JSON.stringify(textured),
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
for (const [name, file] of [['orbit', fixture], ['grit', 'build/grit.rgba']]) {
    if (name === 'orbit' ? !existsSync(fixture) : !textured) continue;
    const bytes = readFileSync(file);
    manifest.bundles[name] = [{file, sha256:createHash('sha256').update(bytes).digest('hex'),
                               raw:bytes.length, gzip:gzipSync(bytes).length}];
}
writeFileSync('build/manifest.json', JSON.stringify(manifest, null, 2));
console.log(manifest);
writeFileSync("build/index.html", '<!doctype html><title>2NN3D benchmark</title><link rel="icon" href="data:,"><canvas></canvas>');
