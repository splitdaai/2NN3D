// The browser owns its cookie. Do not retain a Wasm pointer across asynchronous work.
addToLibrary({
  $matchRequest: null,
  match_web_site__deps: ['$stringToUTF8'],
  match_web_site(out, size) {
    if (location.protocol !== 'https:') return 0;
    const host = location.hostname.replace(/^\[|\]$/g, '');
    if (!host || host.length >= size) return 0;
    stringToUTF8(host, out, size);
    return Number(location.port || 443);
  },
  match_web_random(out, size) {
    crypto.getRandomValues(HEAPU8.subarray(out, out + size));
  },
  match_web_pass__deps: ['$matchRequest', '$stringToUTF8', '$UTF8ToString'],
  match_web_pass(name, id, out) {
    if (!name) {
      matchRequest?.controller.abort();
      matchRequest = null;
      return 0;
    }
    if (!matchRequest) {
      const request = { controller: new AbortController() };
      matchRequest = request;
      fetch('/auth/pass', {
        method: 'POST', credentials: 'same-origin', mode: 'same-origin', redirect: 'error',
        signal: request.controller.signal, headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ match: UTF8ToString(name), playerId: UTF8ToString(id) })
      }).then(response => response.status === 200 ? response.json() : null)
        .then(data => {
          const pass = data?.pass;
          request.value = typeof pass === 'string' && /^[A-Za-z0-9_-]{43}$/.test(pass) ? pass : '';
        }).catch(() => { request.value = ''; });
      return 0;
    }
    const pass = matchRequest.value;
    if (pass === undefined) return 0;
    matchRequest = null;
    if (!pass) return -1;
    stringToUTF8(pass, out, pass.length + 1);
    return 1;
  }
});
