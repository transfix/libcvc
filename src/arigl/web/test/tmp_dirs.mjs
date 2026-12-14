// tmp_dirs.mjs — the browser tests' temporary directories (a Chrome profile, a downloads
// directory, fake mics, a relay's log), removed however the test ends: its own process.exit, its
// event loop running dry, an uncaught exception or a rejected promise (a top-level await's too),
// SIGINT, SIGTERM or SIGHUP. On an exception or a signal it first stops the processes registered
// with child() (Chrome, arisrv), which would otherwise go on writing into them.
//
// A failed run (an exit status other than 0, an exception, a signal) keeps its directories, and
// prints their paths, when ARIGL_KEEP_TMP=1. --keep keeps them whatever the outcome.
//
// Each removal try is a fresh fs.rmSync. Its maxRetries does not help: in Node 22 a retry after
// ENOTEMPTY (a Chrome helper process still writing the profile after the main process exited)
// fails again even once the writer has stopped (measured: 11 s of retries, all ENOTEMPTY, with
// the writer gone after 1 s).

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const KEEP = process.argv.includes('--keep');
const KEEP_FAILED = process.env.ARIGL_KEEP_TMP === '1';
const dirs = [];
const procs = new Set();

// A new directory in the system's temp directory, named prefix and six random characters.
export function tempDir(prefix) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), prefix));
  dirs.push(dir);
  return dir;
}

// A process that writes into a temp directory: it is stopped before they are removed. Returns it.
export function child(proc) {
  procs.add(proc);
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

// Removes the directories (or keeps them, as above), each tried for up to 10 s: a Chrome's helper
// processes write its profile for a moment after its main process has exited.
function removeDirs(failed) {
  const pause = new Int32Array(new SharedArrayBuffer(4));
  for (const dir of dirs.splice(0)) {
    if (KEEP || (failed && KEEP_FAILED)) {
      console.error(`kept ${dir}`);
      continue;
    }
    for (let tries = 1;; tries++) {
      try {
        fs.rmSync(dir, {recursive: true, force: true});
        break;
      } catch (e) {
        if (tries === 40) {
          console.error(`could not remove ${dir}: ${e.message}`);
          break;
        }
        Atomics.wait(pause, 0, 0, 250);
      }
    }
  }
}

// The test's own process.exit, or its event loop run dry: this cannot wait, so whatever is still
// running is killed, and the removal's retries wait out its helpers.
process.on('exit', code => {
  for (const p of procs)
    if (running(p)) p.kill('SIGKILL');
  removeDirs(code !== 0);
});

// An exception or a signal: the processes stopped, then the directories removed, then the exit. A
// second one while that runs exits at once (the exit handler above still cleans up).
let ending = false;
async function end(status, err) {
  if (err) console.error(err);
  if (ending) process.exit(status);
  ending = true;
  await stopChildren();
  removeDirs(true);
  process.exit(status);
}
process.on('uncaughtException', e => end(1, e));
for (const [signal, n] of [['SIGHUP', 1], ['SIGINT', 2], ['SIGTERM', 15]])
  process.on(signal, () => end(128 + n));
