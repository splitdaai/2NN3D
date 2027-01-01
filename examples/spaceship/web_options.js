// Let the browser select the same optional rendering modes as the native game.
if (typeof window !== 'undefined') {
    const mode = new URLSearchParams(window.location.search).get('render');
    const options = ['adaptive', 'temporal', 'motion-vectors', 'adaptive-temporal',
                     'exhaust', 'supersample'];
    if (options.includes(mode)) {
        Module['arguments'] = [...(Module['arguments'] || []), '--' + mode];
    }
}
