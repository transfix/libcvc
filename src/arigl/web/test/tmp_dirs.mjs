// tmp_dirs.mjs — the browser tests' temporary directories (a Chrome profile, a downloads
// directory, fake mics, a relay's log), removed however the test ends: its own process.exit, its
// event loop running dry, an uncaught exception or a rejected promise (a top-level await's too),
// SIGINT, SIGTERM or SIGHUP. On an exception or a signal it first stops the processes registered
// with child() (Chrome, arisrv), which would otherwise go on writing into them.
//
// A SIGKILL cannot be caught, so a reaper does that part: this file run as a script, in a session
// of its own (so a kill of the test's process group spares it), with a pipe from the test. The
// test tells it each directory and process as it makes them, and at exit that it has cleaned up.
// When the pipe closes without that (the test was killed), the reaper stops the test's processes
// still running (an orphaned Chrome, arisrv), then removes the directories by the same rules.
//
// A failed run (an exit status other than 0, an exception, a signal, a kill) keeps its
// directories, and prints their paths, when ARIGL_KEEP_TMP=1. --keep keeps them whatever the
// outcome.
//
// Chrome keeps its process-singleton socket in a directory of its own in the temp directory
// (org.chromium.Chromium.XXXXXX), and leaves it behind after a SIGTERM. A profile's
// SingletonSocket link names it, and it goes with the profile.
//
// Each removal try is a fresh fs.rmSync. Its maxRetries does not help: in Node 22 a retry after
// ENOTEMPTY (a Chrome helper process still writing the profile after the main process exited)
// fails again even once the writer has stopped (measured: 11 s of retries, all ENOTEMPTY, with
// the writer gone after 1 s).

import {execFileSync, spawn} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const KEEP = process.argv.includes('--keep');
const KEEP_FAILED = process.env.ARIGL_KEEP_TMP === '1';
const SELF = fileURLToPath(import.meta.url);
const dirs = [];
const procs = new Set();
const sleep = ms => new Promise(r => setTimeout(r, ms));

// The reaper, started with the first directory, and what it is told: a JSON object a line.
let reaper = null;
function tell(msg) {
  if (!reaper) {
    reaper = spawn(process.execPath, [SELF, '--reap', ...(KEEP ? ['--keep'] : [])],
                   {detached: true, stdio: ['pipe', 'ignore', 'inherit']});
    reaper.on('error', () => {});
    reaper.stdin.on('error', () => {}); // it has gone: there is no one to tell
    reaper.unref();
    reaper.stdin.unref();
  }
  reaper.stdin.write(JSON.stringify(msg) + '\n');
}

// A new directory in the system's temp directory, named prefix and six random characters.
export function tempDir(prefix) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), prefix));
  dirs.push(dir);
  tell({dir});
  return dir;
}

// A process that writes into a temp directory: it is stopped before they are removed. Returns it.
export function child(proc) {
  procs.add(proc);
  if (proc.pid) {
    tell({pid: proc.pid, args: proc.spawnargs});
    proc.once('exit', () => tell({exited: proc.pid}));
  }
  return proc;
}

const running = p => p.exitCode === null && p.signalCode === null;

// Stops every registered process still running: a SIGTERM, up to 10 s to exit, then a SIGKILL
// and up to 5 s more.
export async function stopChildren() {
  await Promise.all([...procs].filter(running).map(async p => {
    const exited = new Promise(r => p.once('exit', () => r(true)));
    const within = ms => Promise.race([exited, new Promise(r => setTimeout(r, ms, false).unref())]);
    p.kill('SIGTERM');
    if (!await within(10000)) {
      p.kill('SIGKILL');
      await within(5000);
    }
  }));
}

// The directories of the singleton sockets that the Chrome profiles in dir (it, or one level
// down) link to: a directory of the temp directory named for Chromium or Chrome.
function singletonDirs(dir) {
  const tmp = path.resolve(os.tmpdir());
  let subdirs = [];
  try {
    subdirs = fs.readdirSync(dir, {withFileTypes: true}).filter(e => e.isDirectory())
                  .map(e => path.join(dir, e.name));
  } catch (e) {}
  const found = [];
  for (const d of [dir, ...subdirs]) {
    try {
      const sock = path.dirname(path.resolve(d, fs.readlinkSync(path.join(d, 'SingletonSocket'))));
      if (path.dirname(sock) === tmp && /^(org\.chromium\.|com\.google\.)/.test(path.basename(sock)))
        found.push(sock);
    } catch (e) {}
  }
  return found;
}

// Removes the directories (or keeps them, as above, but not Chrome's singleton directories), each
// tried for up to 10 s: a Chrome's helper processes write its profile for a moment after its main
// process has exited.
function removeDirs(failed) {
  const pause = new Int32Array(new SharedArrayBuffer(4));
  for (const dir of dirs.splice(0)) {
    const kept = KEEP || (failed && KEEP_FAILED);
    if (kept) console.error(`kept ${dir}`);
    for (const d of [...singletonDirs(dir), ...(kept ? [] : [dir])])
      for (let tries = 1;; tries++) {
        try {
          fs.rmSync(d, {recursive: true, force: true});
          break;
        } catch (e) {
          if (tries === 40) {
            console.error(`could not remove ${d}: ${e.message}`);
            break;
          }
          Atomics.wait(pause, 0, 0, 250);
        }
      }
  }
}

// Whether pid is still the process the test started, not a later one with the same number: its
// command line starts with the program and has every argument (Chrome adds some of its own).
function same(pid, args) {
  let cmd;
  try {
    cmd = fs.existsSync('/proc/self/cmdline')
              ? fs.readFileSync(`/proc/${pid}/cmdline`, 'utf8').split('\0').join(' ')
              : execFileSync('ps', ['-ww', '-o', 'args=', '-p', String(pid)], {encoding: 'utf8'});
  } catch (e) {
    return false;
  }
  return cmd.startsWith(args[0]) && args.every(a => cmd.includes(a));
}

// The reaper: what the test says, until the pipe closes. Without a goodbye, the test's processes
// still running get a SIGTERM, up to 10 s to exit, then a SIGKILL and up to 5 s more; then its
// directories go.
async function reap() {
  const pids = new Map(); // pid -> the arguments it was started with
  let bye = false, rest = '';
  process.stdin.setEncoding('utf8');
  for await (const chunk of process.stdin) {
    const lines = (rest + chunk).split('\n');
    rest = lines.pop();
    for (const line of lines) {
      try {
        const m = JSON.parse(line);
        if (m.dir) dirs.push(m.dir);
        else if (m.pid) pids.set(m.pid, m.args);
        else if (m.exited) pids.delete(m.exited);
        else if (m.bye) bye = true;
      } catch (e) {}
    }
  }
  if (bye) return;
  const gone = pid => {
    try {
      process.kill(pid, 0);
      return false;
    } catch (e) {
      return true;
    }
  };
  const within = async (pid, ms) => {
    for (const until = Date.now() + ms; Date.now() < until; await sleep(100))
      if (gone(pid)) return true;
    return gone(pid);
  };
  await Promise.all([...pids].filter(([pid, args]) => same(pid, args)).map(async ([pid]) => {
    try { process.kill(pid, 'SIGTERM'); } catch (e) {}
    if (!await within(pid, 10000)) {
      try { process.kill(pid, 'SIGKILL'); } catch (e) {}
      await within(pid, 5000);
    }
  }));
  removeDirs(true);
}

if (process.argv[1] === SELF && process.argv[2] === '--reap') {
  await reap();
} else {
  // The test's own process.exit, or its event loop run dry: this cannot wait, so whatever is
  // still running is killed, and the removal's retries wait out its helpers. Then the reaper is
  // told it has nothing to do.
  process.on('exit', code => {
    for (const p of procs)
      if (running(p)) p.kill('SIGKILL');
    removeDirs(code !== 0);
    if (reaper) tell({bye: true});
  });

  // An exception or a signal: the processes stopped, then the directories removed, then the exit.
  // A second one while that runs exits at once (the exit handler above still cleans up).
  let ending = false;
  const end = async (status, err) => {
    if (err) console.error(err);
    if (ending) process.exit(status);
    ending = true;
    await stopChildren();
    removeDirs(true);
    process.exit(status);
  };
  process.on('uncaughtException', e => end(1, e));
  for (const [signal, n] of [['SIGHUP', 1], ['SIGINT', 2], ['SIGTERM', 15]])
    process.on(signal, () => end(128 + n));
}
