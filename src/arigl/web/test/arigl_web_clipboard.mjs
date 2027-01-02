// arigl_web_clipboard.mjs — the context menu's Copy, Cut and Paste (docs/ARIADNE.md §5.28) in
// arigl-web in a real (headless) Chrome, through the page's own input: the mouse over the canvas
// and the keys, as DevTools dispatches them.
//
//   node arigl_web_clipboard.mjs --web <share/arigl-web> --chrome <chrome or chromium> [--isolated]
//
// It serves the package with a document of its own (a field and a text in a window) on 127.0.0.1,
// grants the page the clipboard (Browser.grantPermissions, as a user's "Allow" does), and then:
//
//   1. right-clicks the text, and its menu's Copy puts the text on the clipboard;
//   2. right-clicks the field, and the page puts its editor (a transparent textarea) under the
//      pointer, holding the field's text and selection, with the focus, for the browser's own
//      menu, and no menu of ours opens. A headless Chrome shows no menu, so Ctrl+V, X, A and C
//      with their editing commands stand in for its Paste, Cut, Select all and Copy, which run the
//      same commands: the field takes what Paste, Cut and Select all did to the editor, and Copy
//      and Cut put the selection on the clipboard;
//   3. the field's own menu, opened by the keys (Shift+F10, the field being edited): its Paste
//      reads the clipboard (navigator.clipboard.readText) and puts what it read in the field,
//      which Enter commits, and its Cut takes the field's text to the clipboard and out of it;
//   4. with the read refused (the permission denied), Paste puts the focus in the field, and
//      Ctrl+V still pastes there: its keydown is left to the browser (SDL would cancel it), so the
//      browser's own paste event comes, and the field takes its text;
//   5. on a page just loaded, the first thing done, Ctrl+V into the field, pastes too;
//   6. when the package has ari's terminal page (ari.html), the same document there: Shift+F10 on
//      the field and Paste, which the program asks for with an OSC 52 read that the page answers;
//   7. there, with the page's clipboard write refused, the field's Copy still copies (the page
//      falls back to the copy command).
//
// Ctrl+V is the browser's own paste: DevTools' "paste" editing command goes with the key, as a
// key binding's does, and the browser runs it only when the keydown is not cancelled.
//
// The menu's items are found without knowing where ImGui draws them: the page's clipboard glue
// is told which item the pointer is over (cvc::gl::clipboard::arm: window.__cvcglClip.arm), so
// the pointer walks down from where the menu opened until the item it wants is armed. A press and
// a release there is then a real click, which the page's pointer listener sees, as Safari needs.
// What the document prints (Module.print) is captured from the console. --isolated serves the
// page cross-origin isolated, for a threaded (wasm-mt) package. Exit status 0 when every step
// passes.

import {spawn} from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import {child, stopChildren, tempDir} from './tmp_dirs.mjs';

const argv = process.argv.slice(2);
const opt = name => {
  const i = argv.indexOf(name);
  return i >= 0 ? argv[i + 1] : undefined;
};
const WEB = opt('--web'), CHROME = opt('--chrome');
const ISOLATED = argv.includes('--isolated');
if (!WEB || !CHROME) {
  console.error('usage: arigl_web_clipboard.mjs --web DIR --chrome PATH [--isolated]');
  process.exit(2);
}
const TIMEOUT_MS = Number(process.env.ARIGL_WEB_SMOKE_TIMEOUT_MS || 180000);

// The document: a field whose commit prints its value, and a text, in a window at a known place.
const DOC = `meta:
  name: clipboard
windows:
  - window: Clip
    pos: [40, 40]
    size: [460, 220]
    children:
      - input_text: Name
        bind: name
        on: (print (str-concat "name=" (state-get "name")))
      - text: copy me
`;
const TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
               '.wasm': 'application/wasm', '.json': 'application/json'};
const ISOLATION = ISOLATED ? {'Cross-Origin-Opener-Policy': 'same-origin',
                              'Cross-Origin-Embedder-Policy': 'require-corp',
                              'Cross-Origin-Resource-Policy': 'same-origin'} : {};
const server = http.createServer((req, res) => {
  const p = decodeURIComponent(new URL(req.url, 'http://x').pathname);
  if (p === '/clip/main.ari') {
    res.writeHead(200, {'Content-Type': 'text/plain', 'Cache-Control': 'no-cache', ...ISOLATION});
    res.end(DOC);
    return;
  }
  const name = p === '/clip/' ? 'index.html' : p.startsWith('/clip/') ? p.slice(6) : null;
  const f = name && !name.includes('..') ? path.join(WEB, name) : null;
  if (!f || !fs.existsSync(f) || !fs.statSync(f).isFile()) {
    res.writeHead(404, {'Content-Type': 'text/plain', ...ISOLATION});
    res.end('not found');
    return;
  }
  res.writeHead(200, {'Content-Type': TYPES[path.extname(f)] || 'application/octet-stream',
                      'Cache-Control': 'no-cache', ...ISOLATION});
  fs.createReadStream(f).pipe(res);
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
const ORIGIN = `http://127.0.0.1:${server.address().port}`;

const profile = tempDir('arigl-web-clipboard-'); // removed at exit, however the test ends
const chrome = child(spawn(CHROME, [
  '--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
  '--no-first-run', '--no-default-browser-check', '--no-sandbox',
  '--enable-unsafe-swiftshader', '--use-angle=swiftshader', '--ignore-gpu-blocklist',
  // Chrome 158-159's renderer SIGSEGV on a JSPI stack: see arigl_web_smoke.mjs's startChrome.
  '--enable-features=StackScanMaxFramePointerToStackEndGap',
  '--window-size=1024,768', 'about:blank'], {stdio: ['ignore', 'ignore', 'pipe']}));
const devtools = await new Promise((resolve, reject) => {
  let err = '';
  const t = setTimeout(() => reject(new Error('Chrome did not start:\n' + err)), 30000);
  chrome.stderr.on('data', d => {
    err += d;
    const m = /DevTools listening on (ws:\/\/[^\s]+)/.exec(err);
    if (m) { clearTimeout(t); resolve(new URL(m[1])); }
  });
  chrome.on('exit', c => reject(new Error(`Chrome exited (${c}):\n` + err)));
});

// The browser's own socket (permissions), and the page's.
async function connect(wsUrl) {
  const ws = new WebSocket(wsUrl);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
  let id = 0;
  const pending = new Map();
  ws.onmessage = e => {
    const m = JSON.parse(e.data);
    if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); }
  };
  const send = (method, params = {}) => new Promise(res => {
    pending.set(++id, res);
    ws.send(JSON.stringify({id, method, params}));
  });
  return {ws, send};
}
const browser = await connect(devtools.href);
const grant = async on => {
  const permissions = on ? ['clipboardReadWrite', 'clipboardSanitizedWrite']
                         : ['clipboardSanitizedWrite'];
  if (!on) await browser.send('Browser.resetPermissions', {});
  const m = await browser.send('Browser.grantPermissions', {origin: ORIGIN, permissions});
  if (m.error) throw new Error('grantPermissions: ' + JSON.stringify(m.error));
  if (!on)
    await browser.send('Browser.setPermission',
                       {origin: ORIGIN, permission: {name: 'clipboard-read'}, setting: 'denied'});
};

const r = await fetch(`http://${devtools.host}/json/new?about:blank`, {method: 'PUT'});
const target = await r.json();
const page = await connect(target.webSocketDebuggerUrl);
const evaluate = async (expr, gesture = false) => {
  const m = await page.send('Runtime.evaluate', {expression: expr, returnByValue: true,
                                                 awaitPromise: true, userGesture: gesture});
  if (m.result && m.result.exceptionDetails)
    throw new Error(expr + ': ' + JSON.stringify(m.result.exceptionDetails));
  return m.result && m.result.result ? m.result.result.value : undefined;
};
await page.send('Page.enable');
// The clipboard API wants a focused document, which a headless tab is not unless told so.
await page.send('Page.bringToFront');
await page.send('Emulation.setFocusEmulationEnabled', {enabled: true});
await page.send('Page.addScriptToEvaluateOnNewDocument', {source: `(() => {
window.__out = [];
window.__vDown = [];
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
window.addEventListener('keydown', e => {
  if (e.code === 'KeyV') window.__vDown.push({ctrl: e.ctrlKey, cancelled: e.defaultPrevented});
});
})();`});
await grant(true);
await page.send('Page.navigate', {url: `${ORIGIN}/clip/?src=main.ari`});

const sleep = ms => new Promise(r => setTimeout(r, ms));
const until = async (what, check, ms = TIMEOUT_MS) => {
  const end = Date.now() + ms;
  for (;;) {
    const v = await check();
    if (v) return v;
    if (Date.now() > end) throw new Error('timed out: ' + what);
    await sleep(200);
  }
};
let failures = 0;
const step = (ok, what) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
  if (!ok) ++failures;
};

// The page's input, in CSS px over the page (the canvas fills it).
const mouse = (type, x, y, button = 'none', clickCount = 0) =>
  page.send('Input.dispatchMouseEvent', {type, x, y, button, clickCount,
                                         buttons: button === 'left' ? 1 : button === 'right' ? 2 : 0});
const move = async (x, y) => { await mouse('mouseMoved', x, y); await sleep(60); };
const click = async (x, y, button = 'left') => {
  await move(x, y);
  await mouse('mousePressed', x, y, button, 1);
  await sleep(80);
  await mouse('mouseReleased', x, y, button, 1);
  await sleep(250);
};
const key = async (k, code, vk, modifiers = 0, commands = []) => {
  await page.send('Input.dispatchKeyEvent', {type: 'rawKeyDown', key: k, code, modifiers, commands,
                                             windowsVirtualKeyCode: vk, nativeVirtualKeyCode: vk});
  await sleep(60);
  await page.send('Input.dispatchKeyEvent', {type: 'keyUp', key: k, code, modifiers,
                                             windowsVirtualKeyCode: vk, nativeVirtualKeyCode: vk});
  await sleep(250);
};
const enter = () => key('Enter', 'Enter', 13);
// FN with a modifier held, pressed and released as keys of their own (SDL takes the modifiers
// from their own key events, not from another key's).
const holding = async (k, code, vk, bit, fn) => {
  await page.send('Input.dispatchKeyEvent', {type: 'rawKeyDown', key: k, code, modifiers: bit,
                                             windowsVirtualKeyCode: vk});
  await sleep(60);
  const r = await fn();
  await page.send('Input.dispatchKeyEvent', {type: 'keyUp', key: k, code,
                                             windowsVirtualKeyCode: vk});
  await sleep(250);
  return r;
};
const shift = fn => holding('Shift', 'ShiftLeft', 16, 8, fn);
// Ctrl with a letter whose key binding is the editing command COMMAND (copy, cut, paste,
// selectAll), as a user's Ctrl+C, X, V or A: the same command the browser's menu item runs.
const ctrlKey = (letter, command) => holding('Control', 'ControlLeft', 17, 2, () =>
    key(letter, 'Key' + letter.toUpperCase(), letter.toUpperCase().charCodeAt(0), 2, [command]));
// Select the last N characters of the field being edited: End, then Shift+Left N times.
const selectLast = async n => {
  await key('End', 'End', 35);
  await shift(async () => {
    for (let i = 0; i < n; ++i) await key('ArrowLeft', 'ArrowLeft', 37, 8);
  });
};
// Ctrl+V as a user's: Ctrl down, V with the browser's paste command, both up. Returns what the
// page saw of V's keydown (whether it was cancelled).
const ctrlV = async () => {
  await page.send('Input.dispatchKeyEvent', {type: 'rawKeyDown', key: 'Control', code: 'ControlLeft',
                                             modifiers: 2, windowsVirtualKeyCode: 17});
  await sleep(60);
  await key('v', 'KeyV', 86, 2, ['paste']);
  await page.send('Input.dispatchKeyEvent', {type: 'keyUp', key: 'Control', code: 'ControlLeft',
                                             windowsVirtualKeyCode: 17});
  await sleep(250);
  return evaluate('JSON.stringify(window.__vDown.at(-1) || null)');
};
const armed = () => evaluate('JSON.stringify(window.__cvcglClip ? window.__cvcglClip.arm : null)')
                        .then(s => JSON.parse(s || 'null'));
// What the document printed, each line as the string it printed ((print S) quotes a string).
const printed = () => evaluate('JSON.stringify(window.__out)')
                          .then(s => JSON.parse(s).map(l => l.replace(/^"(.*)"$/, '$1')));
const clipboard = () => evaluate('navigator.clipboard.readText()', true);

// The page's editor that a right press over a field puts under the pointer, for the browser's own
// menu (cvc::gl::clipboard::Field), or null when none is up: its element, text and selection
// (UTF-16), whether it has the focus, where it is, whether its contextmenu came, and whether the
// page says the press was taken for its field.
const editor = () => evaluate(`JSON.stringify((() => {
  const C = window.__cvcglClip, ed = C && C.ed;
  if (!ed) return null;
  const el = ed.el, r = el.getBoundingClientRect();
  return {tag: el.tagName, type: el.type, value: el.value, a: el.selectionStart,
          b: el.selectionEnd, focused: document.activeElement === el,
          rect: [r.left, r.top, r.right, r.bottom], menu: ed.menu, taken: C.taken === ed.id};
})())`).then(s => JSON.parse(s));

// Right-click at (x, y) (with KEYS: a click into the field there, then Shift+F10, which opens the
// menu of a field being edited), then walk the pointer down the menu that opened there until
// WANT(arm) holds for the item under it: where to click it, or null when no menu item there does.
const seen = []; // what each probe found armed, for a failure's message
async function menuItem(x, y, want, keys = false) {
  if (keys) {
    await click(x, y);
    await shift(() => key('F10', 'F10', 121, 8));
  } else {
    await click(x, y, 'right');
  }
  const found = new Set();
  for (let dy = 4; dy < 160; dy += 3) {
    await move(x + 24, y + dy);
    await sleep(60); // a frame or two: the item under the pointer arms in the frame's end
    const a = await armed();
    if (a) found.add(JSON.stringify(a));
    if (a && want(a)) return {x: x + 24, y: y + dy};
  }
  seen.push(`y ${y}: ${[...found].join(' ') || 'nothing armed'}`);
  await key('Escape', 'Escape', 27);
  return null;
}
// The first of the candidate rows (the window's first lines) whose menu has an item WANT takes.
// X is a few characters into the window, so it is over a short text too (a text is as wide as it
// is long); the field spans the window.
const X = 60;
async function find(want) {
  for (let y = 62; y < 220; y += 8) {
    const at = await menuItem(X, y, want);
    if (at) return {row: y, at};
  }
  return null;
}

try {
  await until('the page runs its document', async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
  await sleep(1500);

  // 1. The text's Copy.
  await evaluate('navigator.clipboard.writeText("before")', true);
  const text = await find(a => a.copy === 'copy me');
  step(!!text, 'a right-click on the text opens a menu whose Copy copies it' +
                   (text ? '' : '\n  ' + seen.join('\n  ')));
  if (text) {
    await click(text.at.x, text.at.y);
    step((await clipboard()) === 'copy me', 'Copy puts the text on the clipboard');
  }

  // 2. A right-click on the field puts the page's editor under the pointer, with the field's text
  // and selection, and the browser's own menu opens over it (none in a headless Chrome): its
  // items run the browser's editing commands there, as Ctrl+C, X, V and A do, which stand in
  // for them below. The field's row: the first whose right-click puts the editor there.
  let row = 0;
  for (let y = 62; y < 220 && !row; y += 8) {
    await click(X, y, 'right');
    if (await editor()) row = y;
    await key('Escape', 'Escape', 27); // a key of the canvas's: the editor goes
  }
  step(row > 0, 'a right-click on the field puts the page\'s editor there');
  const field = row ? {row} : null;
  if (field) {
    const FX = X + 120; // inside the field, right of its text
    await evaluate('navigator.clipboard.writeText("hello world")', true);
    await click(FX, row);
    await ctrlV();
    await selectLast(5); // "world"
    await click(FX, row, 'right');
    let ed = await editor();
    step(!!ed && ed.tag === 'TEXTAREA' && ed.value === 'hello world' && ed.a === 6 && ed.b === 11 &&
             ed.focused && ed.menu && ed.taken,
         'the editor holds the field\'s text and selection, and has the focus: ' +
             JSON.stringify(ed));
    step(!!ed && ed.rect[0] <= FX && FX <= ed.rect[2] && ed.rect[1] <= row && row <= ed.rect[3],
         'it is under the pointer');
    let ours = false; // no menu of ours: no Cut, Copy or Paste item arms under the pointer
    for (let dy = 4; dy < 100 && !ours; dy += 6) {
      await move(FX + 24, row + dy);
      const a = await armed();
      ours = !!a && (a.paste === true || a.copy !== null);
    }
    step(!ours, 'and no menu of ours opens');

    // Paste over "world": the browser's paste event, whose text the field takes; Enter writes it.
    await evaluate('navigator.clipboard.writeText("there")', true);
    await ctrlKey('v', 'paste');
    await sleep(500);
    step(!(await editor()), 'after its Paste the editor goes');
    await enter();
    let out = await until('the field commits', async () =>
      (await printed()).find(l => l.startsWith('name=')), 10000).catch(() => null);
    step(out === 'name=hello there', `its Paste goes into the field: ${out}`);

    // Cut "there": the browser cuts it from the editor to the clipboard; the field takes the rest.
    await click(FX, row);
    await selectLast(5);
    await click(FX, row, 'right');
    ed = await editor();
    step(!!ed && ed.a === 6 && ed.b === 11,
         `the editor has the new selection: ${JSON.stringify(ed)}`);
    await ctrlKey('x', 'cut');
    await sleep(500);
    await enter();
    await sleep(500);
    step((await printed()).at(-1) === 'name=hello ',
         `its Cut takes the selection out of the field: ${(await printed()).at(-1)}`);
    step((await clipboard()) === 'there', 'and puts it on the clipboard');

    // Select all, then Copy: the field selects all of it, and the next editor holds that.
    await click(FX, row, 'right');
    ed = await editor();
    step(!!ed && ed.a === 6 && ed.b === 6,
         `a field not being edited: the cursor after its text: ${JSON.stringify(ed)}`);
    await ctrlKey('a', 'selectAll');
    await sleep(500);
    await click(FX, row, 'right');
    ed = await editor();
    step(!!ed && ed.a === 0 && ed.b === 6,
         `its Select all selects the field: ${JSON.stringify(ed)}`);
    await evaluate('navigator.clipboard.writeText("before")', true);
    await ctrlKey('c', 'copy');
    await sleep(500);
    step((await clipboard()) === 'hello ', `its Copy copies the selection: ${await clipboard()}`);
    step(!(await editor()), 'after its Copy the editor goes');
    await enter();
    await sleep(500);
    step((await printed()).at(-1) === 'name=hello ', 'and the field is as it was');

    // 3. The field's own menu is still there by the keys (Shift+F10, as the field is edited), and
    // its Paste reads the clipboard through navigator.clipboard.readText().
    await evaluate('navigator.clipboard.writeText("from the clipboard")', true);
    const paste = await menuItem(FX, row, a => a.paste === true, true);
    step(!!paste, 'Shift+F10 in the field opens our menu with Paste');
    if (paste) {
      await click(paste.x, paste.y);
      await sleep(1000);
      await enter();
      await sleep(500);
      out = (await printed()).at(-1);
      step(out === 'name=hello from the clipboard',
           `its Paste puts what the clipboard holds: ${out}`);
    }

    // Its Cut: the whole text (nothing selected) to the clipboard, and out of the field.
    const cut = await menuItem(FX, field.row, a => a.copy === 'hello from the clipboard', true);
    step(!!cut, 'its Cut copies the field\'s text');
    if (cut) {
      await click(cut.x, cut.y);
      await sleep(500);
      await enter();
      await sleep(500);
      const lines = await printed();
      step(lines[lines.length - 1] === 'name=', `and takes it out of the field: ${lines.at(-1)}`);
      step((await clipboard()) === 'hello from the clipboard', 'Cut puts it on the clipboard');
    }

    // 4. The read refused: the focus goes to the field, and Ctrl+V pastes there. The clipboard
    // holds another text when the read is refused than when Ctrl+V pastes, so the field shows
    // which one it took: a read the browser refused takes nothing.
    await evaluate('navigator.clipboard.writeText("not read")', true);
    await grant(false);
    const refused = await menuItem(FX, field.row, a => a.paste === true, true);
    if (refused) {
      await click(refused.x, refused.y);
      await sleep(1000);
      await evaluate('navigator.clipboard.writeText("typed paste")', true);
      const v = await ctrlV();
      await enter();
      const lines = await printed();
      step(lines.at(-1) === 'name=typed paste',
           `a refused read leaves the field focused for Ctrl+V: ${lines.at(-1)} (V's keydown ${v})`);
    } else {
      step(false, 'the field\'s menu again');
    }

    // 5. A page just loaded: Ctrl+V before anything else touched the clipboard.
    await page.send('Page.reload', {ignoreCache: false});
    await until('the page runs its document again', async () =>
      (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
    await sleep(1500);
    await evaluate('navigator.clipboard.writeText("first paste")', true);
    await click(X + 120, field.row);
    const firstV = await ctrlV();
    await enter();
    const first = await until('the field commits', async () =>
      (await printed()).find(l => l.startsWith('name=')), 10000).catch(() => null);
    step(first === 'name=first paste',
         `on a page just loaded, the first Ctrl+V pastes: ${first} (V's keydown ${firstV})`);
  }

  // 6. ari's terminal page (FTXUI in xterm.js), when the package has it: Tab to the field, Shift+F10
  // for its menu, Enter on Paste. The program asks with an OSC 52 read, which the page answers
  // with navigator.clipboard.readText(), and the answer is typed into the field.
  if (fs.existsSync(path.join(WEB, 'ari.html'))) {
    await grant(true);
    await page.send('Page.navigate', {url: `${ORIGIN}/clip/ari.html?src=main.ari`});
    await until('ari\'s page runs the document', async () =>
      (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running' &&
      /Name: \[/.test(await evaluate('ariadneWeb.text()')));
    await sleep(1000);
    await evaluate('navigator.clipboard.writeText("into the terminal")', true);
    await key('Tab', 'Tab', 9);
    await key('F10', 'F10', 121, 8); // Shift+F10
    const menu = await until('the field\'s menu', async () =>
      /Paste/.test(await evaluate('ariadneWeb.text()')), 10000).catch(() => false);
    step(menu, 'Shift+F10 opens the focused field\'s menu in the terminal');
    await enter(); // the field is empty: Paste is the first entry that can run
    const shown = await until('the paste', async () =>
      /Name: \[into the terminal/.test(await evaluate('ariadneWeb.text()')), 10000)
                      .catch(() => false);
    step(shown, 'its Paste reads the clipboard through the page (OSC 52) into the field');

    // 7. The same field's Copy with the Clipboard API's write refused, as some embedding hosts
    // refuse it (the Claude desktop app's browser pane does): the page copies again with the copy
    // command, within the same key press, so the text still reaches the clipboard.
    await evaluate('navigator.clipboard.writeText("not copied yet")', true);
    await browser.send('Browser.setPermission', {origin: ORIGIN,
                       permission: {name: 'clipboard-write'}, setting: 'denied'});
    const refused = await evaluate(
        'navigator.clipboard.writeText("x").then(() => "", (e) => e.name)', true);
    step(refused === 'NotAllowedError', `the page's write is refused: ${refused || 'it was not'}`);
    await key('F10', 'F10', 121, 8); // Shift+F10: Cut, Copy, Paste, Select all, on Cut
    await key('ArrowDown', 'ArrowDown', 40);
    await enter();
    await sleep(500);
    await grant(true); // to read it back
    const copied = await evaluate('navigator.clipboard.readText()', true);
    step(copied === 'into the terminal',
         `its Copy still reaches the clipboard, by the copy command: ${JSON.stringify(copied)}`);
  }
} catch (e) {
  step(false, e.message);
}

page.ws.close();
browser.ws.close();
await stopChildren(); // Chrome writes its profile until it has gone
server.close();
console.log(failures ? `FAILED (${failures})` : 'passed');
process.exit(failures ? 1 : 0);
