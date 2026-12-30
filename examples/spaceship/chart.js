// The browser chart is separate from the default release.
if (typeof window !== 'undefined') {
    const mode = new URLSearchParams(location.search).get('render');
    if (mode === 'chart-gpu' || mode === 'chart-gl') {
        Module['arguments'] = [...(Module['arguments'] || []), '--' + mode];
    }
}
