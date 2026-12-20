# Ariadne speech: transcription and text-to-speech, on the client when it can, on arisrvx when it can't

> **Status: PLANNED (2026-12-20).** Nothing here is built. The engines are packaged in cvcpkg:
> `whisper-cpp` 1.9.6 with 41 model packages (cy-pca/cvcpkg#677) and `audio-cpp` 0.9.8 with 14
> text-to-speech model packages (cy-pca/cvcpkg#686), each with a CUDA build for Linux and Windows
> x86_64. Related roadmaps: [`ARIADNE_MEDIA.md`](ARIADNE_MEDIA.md) (clips and the `audio:`
> widget), [`ARIADNE_SCRIPTING_HOSTS.md`](ARIADNE_SCRIPTING_HOSTS.md) (arisrvx and `room-call`),
> [`ARIADNE_CALLS.md`](ARIADNE_CALLS.md) (end-to-end encrypted calls) and
> [`ARIADNE_RESIDENT_GUESTS.md`](ARIADNE_RESIDENT_GUESTS.md) (the gas ledger). The speech
> components themselves go in
> [cy-pca/ariadne-components](https://github.com/cy-pca/ariadne-components) (§2, "Where the
> pieces live"). The decisions in §11 are open, starting with what the first component does.

## 0. The ask

The owner (2026-12-20): a new Ariadne component will build on both transcription and
text-to-speech, and its shape is still to be decided. Two questions came first:

1. Can whisper.cpp and audio.cpp run in the browser, with all inference local?
2. What would it look like to run inference on the arisrv(x) side, which the components talk to?

And where they go: the speech components belong in cy-pca/ariadne-components, the library of
`.ari` components and apps for the stock hosts.

The answer to both is "yes, with limits", and the limits differ. This document proposes a
**hybrid**: one speech service with one contract, served by whichever **provider** fits the client
and the room, local first and arisrvx when the client can't. It doesn't pick the component
(captions, voice commands, read-aloud or a voice agent): §2 serves all four, and D1 asks which
comes first.

## 1. What exists

Checked against master 7fd49aabd and the engines' v1.9.6 / v0.9.8 sources.

| Part | Today | Where |
|---|---|---|
| The engines in cvcpkg | `whisper-cpp` ships libwhisper, ggml and their headers and CMake packages, plus `whisper-cli`, `whisper-server` and the SDL2 microphone programs (`whisper-stream`). `audio-cpp` ships programs only (`audiocpp_cli`, `audiocpp_server`, `audiocpp_gguf`) under `libexec/audio-cpp`, with its C API off and eSpeak NG linked statically, so the programs are GPL-3.0-or-later as a whole. Each engine carries its own copy of ggml. | cy-pca/cvcpkg `recipes/whisper-cpp`, `recipes/audio-cpp`, `recipes/_common/audio-cpp.sh` |
| The engines' HTTP servers | `audiocpp_server` speaks an OpenAI-style API: `POST /v1/audio/speech` (WAV, or SSE `speech.audio.delta` events), `POST /v1/audio/transcriptions` (batch, or SSE deltas with `stream=true`), and **live** routes, `/v1/audio/transcriptions/live` and `/v1/audio/speech/live`, which take raw PCM as a chunked request body and answer with SSE on the same connection. Models come from a JSON config (`host`, `port`, `lazy_load`, `max_loaded_models`, `idle_unload_ms`). It has **no HTTP authentication**. `whisper-server` has `POST /inference` (multipart) and `/load`, no live route, and no authentication either. | audio.cpp `app/server/api.md`, `app/server/README.md`; whisper.cpp `examples/server/README.md` |
| audio.cpp in the browser | Upstream since v0.9.4 (2026-11-05): an Emscripten build with ggml's WebGPU backend. It needs WebGPU with `shader-f16`, JSPI, and pthreads (so cross-origin isolation) for models that prefetch; a wasm64 build reaches 16 GiB. It loads a GGUF from a file input into MEMFS (WORKERFS over 2 GiB). Validated on Chrome 150 only; the measured RTFs on an RTX 5090 are 0.04–0.18 for Supertonic 3, Kokoro and PocketTTS, about 1.2–1.7 for Qwen3-TTS 1.7B and VibeVoice 1.5B, and 0.06 for Qwen3-ASR-0.6B. Not packaged in cvcpkg. | audio.cpp `docs/build/webgpu.md`, `docs/reports/webgpu_browser_validation.md` |
| whisper.cpp in the browser | The upstream examples (`whisper.wasm`, `stream.wasm`) are CPU-only wasm with SIMD and pthreads, a 2 GB memory cap, and a README that calls the speed "not great"; realistic up to `small` at 5 bits (182 MB). Its ggml has a WebGPU backend that no upstream example uses. | whisper.cpp `examples/whisper.wasm` |
| Microphone capture | Native: an SDL3 recording device. Browser: an AudioWorklet asking for echo cancellation, noise suppression and gain control, at 48 kHz. Both are `stream::frame_source`s (`web_audio::open_capture`). | `src/cvcGL/capture/audio_source.cpp`, `src/cvcMedia/web_audio.cpp:59,107`, `inc/cvc/media/web_audio.h:76`, `inc/cvc/ariadne/stream/frame_source.h:47` |
| Microphone in a document | `stream-open` makes an f32 stream (48000 Hz, mono, 1024-frame chunks); `stream-capture-audio` attaches the mic or a tone graph; `stream-play-audio` plays it on a device; `link:` sends it as this member's mic on a relay link. **No verb or guest import hands a document the samples**, and `stream-capture-audio` exists only in the cvcGL hosts (arigl, ariglx, arigl-web), not in ari, arix or arisrv. | `src/cvc/ariadne/stream_intrinsics.cpp:246`, `src/cvcGL/ariadne/media_verbs.cpp:304,396`, ARIADNE.md §9.8.11 |
| Conference audio | Opus at 32 kbit/s in 20 ms packets (f32 without libopus), carried as `media_frame`s on the reliable gRPC or WebSocket link and fanned out by `media_router`, gated per receiver by the area of interest. The relay never decodes it. | `src/cvc/ariadne/conference/room_media.cpp:64`, `inc/cvc/media/media_opus.h:29`, `inc/cvc/media/media_frame.h` |
| Playing generated audio | `voice_mixer::push(peer, samples, n, now)` takes any peer key, so a synthetic voice fits, but only from C++. The `audio:` widget plays a clip from a URI (FFmpeg natively, `<audio>` in the browser). Nothing lets a document push PCM. | `inc/cvc/media/voice_mixer.h:113`, ARIADNE.md (the `audio:` widget) |
| Native jobs | `(<op> ...)`, `(<op>-async ...)`, `(<op>-start ... target)` and `(job.cancel pid)`, with `busy`, `stoppable`, `status`, `progress`, `phase` and `pid` under the target and the result at `target.result`. A job is a sliced task: on the background pool where there are threads, about 4 ms a frame where there aren't. | `inc/cvc/core/job_intrinsics.h:11-31`, `inc/cvc/core/job_keys.h`, `src/cvc/ariadne/components/mesh/pocket_tunnel.ari` |
| Calls to the server | `room-call` to an arisrvx `@export(clients=True, roles=..., timeout=...)`, typed CBOR (bytes stay bytes), `ctx.progress(fraction, message)`, the result to the caller only. Defaults: results up to 1 MiB (`--call-result-max`), 8 concurrent calls per principal (`--call-concurrency`), no rate limit (`--call-rate` 0), 30 s timeout. Requests are bounded by the 64 MiB frame. | `src/ariadne_python/ariadne_server.py:1844,1896`, `src/arisrv/main.cpp:343,446,448`, ARIADNE.md §9.8.1 |
| HTTP beside the relay | arisrvx serves ASGI apps with `--http-listen` (or `serve_asgi`), behind the same TLS reverse proxy as the WebSocket. Nothing ties relay auth to HTTP auth: the app checks its own bearer. Documents reach it with `http-request` (bytes body, `auth:`, 64 MiB, 30 s). | `src/arisrv/main.cpp:434`, `ariadne_server.py:1780`, ARIADNE.md §9.8 |
| A server-side tap | **None.** Conference media is not tree state, so arisrvx's Python can't hear it. A `media_endpoint` gets each `media_frame` as sent (Opus, undecoded) on the publisher's reader thread; the relay registers its two at `main.cpp:1768,1770`. Nothing on the relay publishes media. | `ariadne_server.py:93`, `inc/cvc/media/media_endpoint.h:45-81`, `src/arisrv/main.cpp:1768-1791` |
| End-to-end encryption | Every media frame in a call room is encrypted with sender keys held only in members' clients; the relay sees membership, sizes, timing and the clear header fields, not audio. Main-room media is not encrypted. | ARIADNE_CALLS.md §4.7 (:552) |
| The sandbox | ari-sandbox (SH17) may use only its pipes, memory up to its cap (64 MiB), threads and the clock; GPU work is out of scope (§9). Inference can't run in it. | ARIADNE_SHELL_SH17.md :782-791, :3286 |
| The browser build | arigl-web needs JSPI already (Chrome 137, Firefox 153, Safari 27). The single-threaded build is the default; wasm-mt needs COOP/COEP. Helpers are served beside the page (`cvc-image-worker.js`, `cvc-audio-worklet.js`); there's no config key for extra workers. WebGPU isn't used. | docs/CVCGL_WASM.md :520, :567-581, :640-643 |
| GPUs on the server | None in arisrv; arisrv starts no worker processes. Server jobs with workers (J0/J1) are planned only. | TEXMOL-F2DOCK-ARISRV-ROADMAP.md §5, §8 |

So the engines and a server-side call path exist, and the browser engine exists upstream. What's
missing is the middle: a way for a component to ask for speech without knowing where it runs, a
path for microphone samples to reach an engine, and a path for synthetic audio to reach the
speakers or the room.

## 2. The model

### One service, three providers

A **speech service** does two things, each in two shapes:

| | Batch | Live |
|---|---|---|
| **Transcribe** | audio (a clip, bytes or a URI) → text, segments, timestamps | a stream's PCM → partial and final text as it arrives |
| **Speak** | text → a clip | text → PCM as it's generated, played or published as it arrives |

A **provider** does the work in one place:

- **Native**: an engine process on the client's machine (§3). Any model the machine can hold,
  on its GPU when it has one.
- **Browser**: audio.cpp's WebGPU build in a Worker of the page (§4). Small models, on desktop
  browsers with WebGPU.
- **Server**: an engine process beside arisrvx, reached by `room-call` and arisrvx's HTTP routes
  (§5). Any client, the operator's GPUs, the largest models.

### One contract

All three speak **audio.cpp's server API**, a subset of it:

- `POST /v1/audio/speech` and its SSE stream (`speech.audio.delta`, `speech.audio.done`);
- `POST /v1/audio/transcriptions`, with `stream=true` for deltas;
- `POST /v1/audio/transcriptions/live`: chunked PCM in (`sample_rate`, `channels`,
  `sample_format` as query parameters), SSE deltas out;
- `GET /v1/models`, so a client knows what a provider offers.

The native and server providers *are* `audiocpp_server`, so for them the contract costs nothing.
The browser provider implements the same requests and events over `postMessage` instead of HTTP.
The host-side code above the providers sees one request shape and one event stream, wherever the
work ran. whisper.cpp's 41 model packages join through a small adapter from `/inference` (SP7), or
audio.cpp serves Whisper itself (it loads Whisper large-v3-turbo GGUFs); D2 decides.

### Where a request runs

The host picks a provider for each request, in this order:

1. **Policy.** The room's and the user's settings (§8). In a call room (end-to-end encrypted),
   audio never leaves the client unless the user says so for that call.
2. **Capability.** What the client can do: a native host with the engine installed; a browser
   with WebGPU, `shader-f16`, JSPI, enough memory, and the model cached or allowed to download.
3. **The model.** Whether the provider has the model the component asked for, or one in the same
   tier (§9).
4. **Preference.** Local first: native, then browser, then server. A component can ask for
   `"server"` (a model only the server has) or `"local"` (never upload).

The answer, and why, is state the component can read (`speech.provider`, `speech.why`), so a UI
can say "transcribed on this device" or "transcribed on the server".

### What a component sees

Components are documents, and a document can't touch samples today. So the speech service is C++
in the host, under DSL forms that follow the patterns already in the tree. The names are
proposals (D3):

- **Speaking** is a native job (§1, `job_intrinsics.h`):
  `(speech.say "text" params)`, `(speech.say-async ...)`, `(speech.say-start ... target)`.
  `params` names the model and voice, and where the audio goes: `"to" "local"` (this member's
  speakers, through `voice_mixer` with the peer key `speech:<id>`), `"to" "room"` (published as
  this member's voice, SP6) or `"to" "clip"` (the result is a URI the `audio:` widget plays).
  `busy`, `progress`, `stoppable` and `job.cancel` work as for any job.
- **Batch transcription** is a job too: `(speech.transcribe source params)` and its `-async` and
  `-start` forms, where `source` is bytes, a URI or a recorded clip; `target.result` gets
  `{text segments language provider}`.
- **Live transcription** attaches to a document stream, as `stream-play-audio` does:
  `(speech-listen stream-id target params)` and `(speech-stop target)`. It writes
  `target.partial` (the utterance so far), `target.final` (each finished utterance, appended),
  `target.segments` and the provider keys. The capture is the stream `stream-capture-audio`
  already fills, so echo cancellation and the device choice come for free.
- **Capabilities** are state: `speech.caps.*` (webgpu, f16, jspi, isolated, the native engine's
  version and GPU, models present), so a component can grey out what can't run.

### Where the pieces live

cy-pca/ariadne-components holds `.ari` components and apps that run in the stock, packaged hosts,
with no compiled code. So the speech components go there, and everything they stand on goes in
libcvc and cvcpkg:

| Repository | What | Phases |
|---|---|---|
| transfix/libcvc | The `speech_service` and its providers (C++ in the hosts), the DSL forms and state keys of this section, the browser worker's glue, the arisrvx module (`ariadne_speech.py`, beside `ariadne_server.py`), and the relay's `speech_endpoint` | SP0, SP1, SP2, SP4 (with cvcpkg), SP5, SP6 |
| cy-pca/cvcpkg | The engines and their models (`audio-cpp`, `whisper-cpp`, their CUDA builds and model packages, done), the ASR models for audio.cpp, and the browser build (`audio-cpp-web`) | SP3, SP4 |
| cy-pca/ariadne-components | The speech components (`components/speech_*.ari`, loaded as `cvc://components/ariadne-components/speech_*.ari`), a speech app in `apps/` with its entry in `apps/catalog.json`, its launchers, its web page config (the worker, the model URLs, `--net-allow` for the operator's server), its tests, and its card on the gallery site | SP8 |

The components only use the forms and keys above, so they run in any host that has them, and fall
back (greying out, or the server provider) in one that doesn't. The `ariadne-components` package
doesn't depend on the engines: a component asks the host, and the host says what it can do.

## 3. The native provider

The host runs `audiocpp_server` from its cvcpkg prefix as a child process, bound to loopback.

- **Why a process, not a library.**
  1. The `audio-cpp` package is programs only (its C API is off).
  2. whisper.cpp and audio.cpp each carry their own ggml, and the CUDA builds bring their own
     cuBLAS and cuFFT. Two ggml copies in one process is a symbol clash waiting to happen.
  3. The programs are GPL-3.0-or-later (eSpeak NG is linked statically). A process talking HTTP
     keeps that apart from libcvc's hosts (D9).
  4. A crash or an out-of-memory on the GPU ends the engine, not the window, and stopping the
     process gives the GPU's memory back.
- **Starting it.** On the first request, the host writes a config listing the models installed
  under `share/audio-cpp/models` (and `share/whisper-cpp/models` through SP7), with
  `"host": "127.0.0.1"`, a free port, `lazy_load` on, `max_loaded_models` 1 or 2 and
  `idle_unload_ms` (a minute, say), and starts the server with `--backend cuda` when the CUDA
  package is installed and `cpu` otherwise (macOS arm64's package has Metal built in). It waits
  for `/health`.
- **Security.** The engine has no authentication, so it listens on loopback only, on a fresh port
  each launch. Another local user could still reach it while it runs: on shared machines, the
  host can turn the native provider off (D10).
- **The microphone.** A tap on the capture stream's `frame_source` (48 kHz f32 mono), resampled to
  16 kHz, sent as `f32le` chunks to `/v1/audio/transcriptions/live`. The SSE deltas become
  `target.partial` and `target.final`. A voice-activity gate (the engine's VAD models, or the
  conference's own silence detection) keeps silence off the wire.
- **Playback.** `speech.audio.delta` PCM goes to `voice_mixer::push` under `speech:<id>`, at the
  model's rate resampled to the mixer's.
- **Sandboxed documents.** A document in ari-sandbox (SH17) can't open sockets and can't use the
  GPU. Its speech requests go over its Frame pipe to the shell, and the shell's provider does the
  work, as the shell already does the drawing.
- **Hosts.** arigl, ariglx and the native ari hosts. ari and arix have no `stream-capture-audio`,
  so they get batch transcription and speaking, and live transcription comes with their capture
  (ARIADNE_MEDIA.md M4 gives ari SDL audio).

## 4. The browser provider

audio.cpp's WebGPU build, in a dedicated Worker the page starts, beside `cvc-image-worker.js`:
`cvc-speech-worker.js` plus its wasm.

- **Packaging.** A cvcpkg recipe for the browser build (`audio-cpp-web`, say): Emscripten,
  `ENGINE_ENABLE_WEBGPU=ON`, `GGML_WEBGPU_JSPI=ON`, the wasm32 build first. arigl-web's page
  config grows a key naming the worker, so a site turns speech on by serving it.
- **The models.** Fetched from a URL the page is given, cached in the origin's storage (OPFS, or
  the Cache API), and mounted for the engine instead of upstream's file input. The URL is the
  operator's: arisrvx can serve the GGUFs from its own cvcpkg prefix, same origin, so no CORS. The
  browser can't use cvcpkg's `.tar.zst` packages as they are.
- **The microphone.** The capture already runs through the AudioWorklet into the page's wasm. A
  tap on that `frame_source` posts 20 ms blocks to the speech worker as transferable buffers; the
  worker resamples and feeds the model. The worker posts the same events the live route sends.
- **Threads.** Upstream's browser build uses pthreads for models that prefetch, which needs the
  page to be cross-origin isolated. cyprty's page already is, even with the single-threaded
  arigl-web, so a worker there can have threads. A site that can't send COOP/COEP needs a
  single-threaded build of the worker, if the models it wants run without pthreads (D5).
- **What runs.** On desktop Chrome and Edge, and Firefox on Windows and Apple Silicon: Kokoro,
  Supertonic 3, PocketTTS and KittenTTS for speech, a small ASR model for transcription, about
  1 GB of weights at most in wasm32. On iOS, a tab gets about 500 MB, so only the smallest. Not on
  Linux browsers without WebGPU, or Safari's wasm64 (it has none).
- **Transcription models.** audio.cpp's own GGUFs (Qwen3-ASR-0.6B, Moonshine, Parakeet, Whisper
  turbo), not whisper.cpp's ggml files. cvcpkg has none of them yet (SP3).
- **The probe.** Before offering the provider, the worker checks `navigator.gpu`, the adapter's
  `shader-f16`, JSPI, `crossOriginIsolated`, `navigator.storage.estimate()` and the device's
  memory hint, and writes `speech.caps.*`. A failed probe falls through to the server.
- **The GPU is shared.** arigl-web draws on the same GPU. Measure a frame's time with a model
  running before turning it on during a call (risk 3).

## 5. The server provider

An arisrvx program, shipped in the tree as a module an operator imports (`ariadne_speech.py`,
say), runs `audiocpp_server` on the server's loopback, on the server's GPU, and offers it to the
room.

- **Calls for small things.** `@export(clients=True)` functions:
  - `speech.transcribe(audio: bytes, params)` → `{text, segments}`; a minute of 16 kHz f32 is
    3.8 MB, so up to the 64 MiB frame, with `ctx.progress` while it runs;
  - `speech.say(text, params)` → a URI. The audio itself is over `--call-result-max` (1 MiB is
    about 11 s of 24 kHz f32), so the clip goes to the HTTP side under a short-lived name, and
    the call returns where to fetch it;
  - `speech.models()` → what the server offers, for the selection in §2.
  `ctx.principal` and `roles=` decide who may call; `--call-concurrency` and `--call-rate` bound
  each principal (set a rate: the default is none).
- **HTTP for streams.** The live routes need a long request body and SSE, which `room-call`
  doesn't do. The program's ASGI app proxies `/speech/v1/audio/transcriptions/live` and the
  speech stream to the engine, behind the same reverse proxy as the WebSocket, with its own
  bearer check: the room token, or the OIDC token `@host.authenticate` already accepts. The proxy
  must not buffer (the engine sends `X-Accel-Buffering: no`).
- **Clients.** Native hosts call the HTTP routes directly. Documents use `room-call` and
  `http-request`. The browser provider and the server provider share the event shapes, so the
  page code is the same.
- **The queue.** One GPU, many rooms: the program keeps a queue per model, admits by principal,
  and answers `busy` with a retry hint rather than piling up. `max_loaded_models` and
  `idle_unload_ms` keep the GPU's memory bounded. With RG2's ledger, calls can be charged gas.
- **Scale.** The engine can run on another machine on the operator's network, since the program
  only proxies. That's the J1 "worker" shape without J1.

## 6. Live captions on the server

The one thing the server can do that a client can't: transcribe **everyone** in a main room for
everyone, even the members whose clients can't run a model.

- A C++ `speech_endpoint`, a `media_endpoint` the relay registers beside its two
  (`main.cpp:1768-1770`), not added to the area-of-interest relay, so it receives every
  participant's `mic` frames.
- It must not block the reader thread: it copies each frame onto a queue, and a worker thread
  decodes Opus with libcvc's `opus_decoder` (`inc/cvc/media/media_opus.h`, one per participant,
  as clients do in `room_media.cpp:573`), resamples 48 kHz to 16 kHz and streams each speaking
  participant to the engine's live route, one session per participant who is talking. The relay
  decodes nothing today, and libopus is optional in libcvc's build and not in the `arisrv` recipe,
  so a captioning relay is built with it.
- Captions go to a namespace the server publishes, `captions.<pid>` (`partial`, `final`, a short
  history), which clients mirror with `relay: subscribe:` and read scopes can restrict.
- **Consent.** Only participants who have set `participants.<pid>.speech.captions` to 1 are
  transcribed, and a room setting turns the feature on at all. Captions name the speaker.
- **Not in call rooms.** Their media is ciphertext to the relay. There, captions come from each
  member's own client, which transcribes its own mic and publishes the text into the call's state.
- It's the only part that needs a change to arisrv itself, so it's the last server phase (SP5).

## 7. Speaking into the room

Read-aloud for others, or an agent's voice, means publishing PCM as a member's media.

- **From a client:** `"to" "room"` publishes the synthetic voice as this member's `mic` through
  `room_media_client::publish` with a FIFO producer, encoded to Opus like the microphone. While it
  speaks, the real microphone is muted or mixed in (D8).
- **From the server:** nothing on the relay publishes media today. A server voice is a new media
  source on the router, appearing as a participant-like peer (`agent:<name>`). That's close to a
  resident guest (RG1) with a voice, and belongs with that work (SP6).

## 8. Policy and consent

| Setting | Where | Default |
|---|---|---|
| `speech.placement` | the user's settings, and a component's request | `auto`: local first |
| `speech.server_audio` | the user's settings | `ask`: the first upload in a room asks |
| `speech.room.server` | the room (operator, or the server document) | off until the operator turns it on |
| `speech.room.captions` | the room | off |
| `participants.<pid>.speech.captions` | each member, about themselves | 0 |

- In a call room, the server provider is refused for audio unless the user allows it for that
  call. The relay can't see call media; uploading a member's own audio to it would undo that.
- A component shows where its speech ran (`speech.provider`), and transcripts that a server made
  say so.
- Models' licences travel with their packages (Supertonic 3's OpenRAIL-M has use restrictions that
  pass on; see the cvcpkg recipes' `licenses`), so the provider exposes each model's licence in
  `/v1/models`.

## 9. Models by tier

Package sizes are cvcpkg.org's compressed packages.

| Tier | Speak | Transcribe | Where |
|---|---|---|---|
| Small | KittenTTS mini 0.8 (89 MB), Kokoro 82M q8 (156 MB), PocketTTS English q8 (271 MB), Supertonic 3 f16 (286 MB) | whisper `base`/`small` (whisper.cpp); in the browser, an audio.cpp ASR GGUF (SP3) | everywhere, including the browser |
| Medium | Chatterbox Turbo q8 (653 MB), Kokoro multilingual q8 (611 MB) | whisper `large-v3-turbo` q5_0 (about 0.5 GiB) | native, server; the browser on a good GPU |
| Large | Qwen3-TTS 0.6B and 1.7B (1.7–2.5 GB), Chatterbox (2.0 GB), CosyVoice3 (2.1 GB), VoxCPM2 (2.8 GB), VibeVoice 1.5B (3.0 GB) | whisper `large-v3` f16 (2.9 GiB) | native with a GPU, server |

A component asks for a model or a tier. When the chosen provider lacks the model, the host uses
the same tier's next model, or the next provider (§2).

## 10. Phases

| Phase | What | Needs | Size |
|---|---|---|---|
| SP0 | The contract and the surface: the C++ `speech_service` with a provider interface, the request and event types of §2, `speech.say`/`speech.transcribe` as job ops, `speech-listen`/`speech-stop`, `speech.caps.*`, `speech.provider`, the policy keys of §8, and a fake provider for tests | — | M |
| SP1 | The native provider: the engine process and its config, the capture tap and resampler, the live route, playback through `voice_mixer`, the shell path for sandboxed documents | SP0, cvcpkg `audio-cpp` (done) | M |
| SP2 | The server provider: the arisrvx module with its exports, the HTTP proxy with its bearer check, clips by short-lived URI, the queue and limits; clients routed to it by the selection of §2 | SP0 | M |
| SP3 | audio.cpp ASR models in cvcpkg (Qwen3-ASR-0.6B, Moonshine, Parakeet, Whisper large-v3-turbo GGUF), so one engine covers both directions everywhere | — (cvcpkg) | S |
| SP4 | The browser provider: the `audio-cpp-web` recipe, `cvc-speech-worker.js`, the model loader and cache, the probe, the PCM tap from the worklet | SP0, SP3 | L |
| SP5 | Live captions on the server: `speech_endpoint`, Opus decode, sessions per speaker, the `captions.<pid>` namespace, consent | SP2 | M |
| SP6 | Speaking into the room: a member's synthetic voice as its `mic`; then a server voice as a media source on the router | SP1 or SP4; the server part with RG1 | M, then L |
| SP7 | whisper.cpp behind the contract: an adapter from the contract's transcription routes to `whisper-server`'s `/inference`, so the 41 whisper model packages serve the native and server providers | SP1 | S |
| SP8 | The components, in cy-pca/ariadne-components: the first one D1 picks (`components/speech_*.ari`), a speech app in `apps/` and the shell's catalog, its launchers and web config, its tests (against SP0's fake provider, so CI needs no model), and the `ariadne-components` package's next release | SP0, then SP1 or SP2 to be useful; the first libcvc release with SP0 | M |

SP0 first, then SP1 and SP2 side by side: together they give every client speech, locally where
the engine is installed and on the server otherwise. SP8's first component can start against
SP0's fake provider and ship once a release carries SP1 or SP2. SP3 can start at once. SP4 is the
largest and the least certain (browser support), so it follows a working SP1/SP2. SP5 and SP6 wait
for a component that needs them (D1).

## 11. Decisions (open)

| # | Question | Recommendation |
|---|---|---|
| D1 | What the first component does: captions, voice commands, read-aloud, or a voice agent | **The owner's call.** Captions need SP5 for everyone or SP1/SP4 per member; read-aloud needs only speaking (SP0–SP2); a voice agent needs both directions and SP6 |
| D2 | One engine or two | **audio.cpp for both directions** (it has the browser build, the live routes and Whisper GGUFs), with whisper.cpp kept behind SP7's adapter for its published models. Two engines in one provider means two engines' memory on the GPU |
| D3 | The DSL names | **`speech.say` and `speech.transcribe` as job ops; `speech-listen`/`speech-stop` beside the stream verbs**, as proposed in §2 |
| D4 | The default placement | **Local first** (native, browser, server). A room can require `server` (one model for all) or `local` (privacy) |
| D5 | Threads in the browser worker | **Cross-origin isolated pages first** (cyprty's already is), with a single-threaded worker build only if a site needs it and its models run without pthreads |
| D6 | Where the browser gets models | **From the operator's arisrvx, same origin**, cached in the origin's storage; not from cvcpkg.org directly, whose packages are `.tar.zst` |
| D7 | Server audio uploads | **Ask the first time in each room, never silently in a call room** (§8) |
| D8 | A member's synthetic voice and their microphone | **Mute the microphone while the voice speaks**, by default; mixing is an option |
| D9 | Linking the engines in-process | **No.** Separate processes (licence, two ggml copies, crash isolation). Revisit only if the latency of loopback HTTP shows up in measurements |
| D10 | The native engine without authentication | **Loopback and a fresh port each launch**, with a setting to turn the native provider off on shared machines. Upstream authentication, if it comes, replaces this |
| D11 | Who pays for the server's GPU | **Per-principal limits now** (`--call-concurrency`, a real `--call-rate`, the queue's admission), **RG2's gas** once it exists |
| D12 | Where captions are kept | **Only in the room's tree while the room lives**, a short history per speaker; keeping transcripts is the application's job (its database), as §6.5.9 of ARIADNE_SCRIPTING_HOSTS.md says of durable work |

## 12. Risks and checks

1. **Browser coverage.** audio.cpp's browser build is validated on Chrome 150 with one high-end
   GPU. Before SP4, run its validation page on a mid-range Windows laptop, an Apple Silicon Mac
   (Chrome and Safari) and an Android phone, and record which models load and at what RTF. One
   third-party WebGPU Whisper port produced wrong text on one Apple GPU: check outputs, not just
   speed.
2. **Live latency.** A caption is useful within about a second. Measure time to first partial
   text on the native and server providers, with the 20 ms Opus path and the resampler in front,
   before choosing default models.
3. **The shared GPU.** Rendering and inference share a GPU on clients, and the server's GPU is
   shared by rooms. Measure arigl's frame time with a model running, and the server's queue under
   several live sessions.
4. **Memory.** Large models need several GB of GPU memory; `max_loaded_models` and
   `idle_unload_ms` bound it on the engine, and the provider must fall through cleanly on HTTP
   503.
5. **Abuse and cost.** The server provider is free GPU time to anyone who can call it. Limits,
   roles and the queue come with SP2, not later.
6. **Privacy.** Audio sent to the server is plaintext to the operator. §8's defaults, the
   provider shown to the user, and no server path in call rooms by default.
7. **Licences.** The audio.cpp programs are GPL-3.0-or-later; models carry their own licences
   (Apache-2.0, MIT, OpenRAIL-M with use restrictions). Keep the process boundary (D9), and pass
   model licences through.
8. **Upstream churn.** audio.cpp releases every one to two weeks, and its browser build is new.
   Pin versions through cvcpkg, as the native packages already are, and re-run the checks on each
   bump.
