// A stand-in for ari.html's page under node, for the wasm ari's look check (ci.yml): each look the
// document runs under, as the page's Module.ariadneLook would take it (docs/roadmap/
// ARIADNE_THEMES.md 5.3), is written to stderr as one line, "ari-look: <json>".
globalThis.ariadneLook = (json) => {
  JSON.parse(json); // the page parses it: it must be JSON
  process.stderr.write('ari-look: ' + json + '\n');
};
