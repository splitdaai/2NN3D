"use strict";
const assert = require("node:assert/strict");
const { spawn } = require("node:child_process");
const { once } = require("node:events");
const { createInterface } = require("node:readline");
const path = require("node:path");

const negative = process.argv.length === 5 && process.argv[4] === "--negative-control";
if (process.argv.length !== 4 && !negative) {
    console.error("Usage: node pair.cjs <native authority executable> <client.cjs> [--negative-control]");
    process.exit(2);
}
const authority = path.resolve(process.argv[2]);
const createClient = require(path.resolve(process.argv[3]));

async function run(client, profile, impulse, threshold) {
    // In the opt-in failure check the authority applies an unannounced impulse.
    const applied = negative && profile === 0 ? 1 : impulse;
    const native = spawn(authority, [String(profile), String(applied)],
                         { stdio: ["pipe", "pipe", "inherit"] });
    const close = once(native, "close");
    const rows = createInterface({ input: native.stdout, crlfDelay: Infinity });
    const lines = rows[Symbol.asyncIterator]();
    async function read() {
        const { done, value } = await lines.next();
        assert.equal(done, false, "authority stopped early");
        return value;
    }

    // Transport cadence comes from the native loopback configuration.
    try {
        const [ticks, tail, wait, bytes] = (await read()).split(" ").map(Number);
        assert.equal(ticks, 600);
        assert.equal(bytes, 73);
        client._dual_start(threshold);
        for (let frame = 1; frame <= ticks + wait * 2; ++frame) {
            if (frame <= ticks + tail) {
                const cmd = client.UTF8ToString(client._dual_step(frame));
                if (!native.stdin.write(cmd + "\n")) await once(native.stdin, "drain");
            }
            for (let reply = await read(); reply !== "."; reply = await read()) {
                assert.equal(reply.length, 2 * bytes);
                client.ccall("dual_receive", null, ["string"], [reply]);
            }
            client._dual_draw(frame);
        }
    } finally {
        native.stdin.end();
    }
    assert.equal((await close)[0], 0);
    const [accepted, stale, mismatches, first, worst, shift, corrections,
           replayed, correctedAt, sum, residual] =
        Array.from({ length: 11 }, (_, i) => client._dual_read(i));
    const rate = corrections / 10;
    const mean = corrections ? sum / corrections : 0;
    console.log(JSON.stringify({ profile, impulse, threshold, accepted, stale, mismatches,
        first, worst, shift, corrections, replayed, correctedAt, rate, mean, residual }));

    // Exact delivery and correction counts pin these two loopback seeds.
    assert.equal(accepted, [600, 580, 463][profile]);
    assert.equal(corrections, impulse, "unexpected number of corrections");
    assert.equal(mismatches, impulse);
    assert.equal(first, impulse ? 149 : 0);
    assert.equal(replayed, impulse ? [0, 29, 33][profile] : 0);
    assert.equal(correctedAt, impulse ? 149 + replayed : 0);
    assert.ok(shift < 0.15 && residual < 1e-4);
    if (!impulse) assert.equal(worst, 0);
    client._dual_finish();
}

async function main() {
    const client = await createClient();
    for (const profile of [0, 1, 2]) await run(client, profile, 0, 0);
    for (const profile of [1, 2]) await run(client, profile, 1, 0);
    await run(client, 2, 1, 0.001);
}

main().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
