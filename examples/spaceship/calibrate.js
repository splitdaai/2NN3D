// Opt in to the same frozen startup frame as the native game.
if (typeof window !== 'undefined' && !(Module['arguments'] || []).length &&
    new URLSearchParams(window.location.search).get('calibrate') === '1') {
    Module['arguments'] = [...(Module['arguments'] || []), '--calibrate'];
}
