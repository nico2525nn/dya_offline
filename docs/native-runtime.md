# Native runtime

A browser-like host that runs the downloaded, patched game files (m.html scripts, dya.js,
socket.js, three.js r109, GLTFLoader, SkeletonUtils) without a WebView. The game code is not
ported or rewritten; the runtime provides the web APIs it calls. It is the default engine; the
WebView stays as the fallback (selected in the settings, and used automatically when the runtime
cannot start, e.g. without GLES 3).

## M0: web APIs the game and three.js r109 use

From a static scan of the files and from instrumenting every DOM/BOM/Canvas/WebGL/audio/network
prototype in the WebView build while playing (title, a CPU game with fielding and batting, the
online lobby). Only the members below were touched.

- **Window**: setTimeout (functions and strings), clearTimeout, requestAnimationFrame, scrollTo,
  addEventListener (load, resize), onload/onunload/onbeforeunload, innerWidth/innerHeight,
  devicePixelRatio, scrollY, parent/top/self, navigator, location, alert/confirm/prompt
  (feedback and account dialogs), open (share), fetch (static only).
- **Document**: body, cookie (save data; no localStorage), domain, readyState,
  createElement (canvas, div, a, img), createElementNS (canvas, from three.js),
  getElementById, querySelector('#myCanvas'), addEventListener (touchstart/move/end/cancel,
  gesture*, contextmenu), oncontextmenu.
- **Elements**: id, innerHTML (one canvas element markup), appendChild, style (display,
  position, size, margins, background), width/height of canvases, getContext('2d' | 'webgl').
  The only non-canvas markup is the offline "da" panel (divs with a background image and a
  close image linking to `javascript:da_back()`).
- **Events**: TouchEvent touches/changedTouches, Touch pageX/pageY, preventDefault.
- **Canvas2D**: save, restore, translate, rotate, transform, beginPath, closePath, moveTo, lineTo,
  arc, fill, stroke, fillRect, clearRect, drawImage (3/5/9 args; images and canvases),
  fillText, measureText(width), fillStyle/strokeStyle (#rgb/#rrggbb), globalAlpha,
  globalCompositeOperation (source-over, lighter), lineWidth, lineCap, font
  ("[bold ]<n>px sans-serif"), letterSpacing.
- **WebGL 1**: about 60 entry points (buffers, shaders/programs, textures incl. cube maps,
  uniforms 1f/1i/3f/3fv/Matrix3fv/Matrix4fv, attributes, draw arrays/elements, state:
  enable/disable BLEND, CULL_FACE, DEPTH_TEST, STENCIL_TEST, POLYGON_OFFSET_FILL, depthFunc,
  blendEquation, blendFuncSeparate, colorMask, depthMask, scissor, viewport, clear*),
  pixelStorei (FLIP_Y, PREMULTIPLY_ALPHA, UNPACK_ALIGNMENT), texImage2D from typed arrays,
  images and canvases, generateMipmap, getParameter/getShaderPrecisionFormat/getExtension
  (OES_texture_float(_linear), OES_texture_half_float(_linear), WEBGL_depth_texture,
  OES_standard_derivatives, OES_element_index_uint, ANGLE_instanced_arrays,
  EXT_texture_filter_anisotropic).
- **Images**: Image/img with src to stored files and blob: URLs (GLTFLoader), onload,
  complete, width/height, crossOrigin; Blob and URL.createObjectURL.
- **Network**: XMLHttpRequest (GET of stored files as arraybuffer; socket.io 0.9 handshake and
  POSTs to the allowed hosts; requests elsewhere fail as they do under the WebView CSP),
  WebSocket (socket.io 0.9 to sv2.splaxserver.net), FormData, URL/URLSearchParams.
- **Audio**: AudioContext/webkitAudioContext, decodeAudioData (one MP3), createBufferSource,
  createGain, gain.value, connect, destination, start(when, offset, duration), state/resume.
- **Navigator**: userAgent (must match the WebView's), language, onLine.
- **Location**: href (read; writes are navigations: share routing, manual), host, hostname,
  pathname, protocol, port.

## Design

- C++ host (`android/app/src/main/cpp`) embedding V8 16.0.141.28 (branch-heads/16.0, the V8 of
  Chrome 160) with JIT, built from source by `tools/build_v8.sh` (see "Building V8" below; not
  committed). Without that build, the APK build falls back to the older prebuilt V8 10.0.139.9
  (v8-android-buildscripts, fetched by tools/fetch_v8.sh); the host code builds with both.
- **The start** begins with the process, not with the window (`Prestart`): `nPrepare` makes everything that
  does not depend on the page (V8, the context with the prelude, EGL), `nCreate`/`nStart` begin the page as
  soon as its data is there, and the window joins later. What the next start can use is kept in
  `code_cache/start/` (`early.cc`): the compiled code of the scripts (`codecache.cc`) and which pictures
  the page asks for (`pictures.cc`, decoded ahead on other threads). A start that ended before the page
  had loaded leaves the file `starting` behind; the next one then takes nothing from there.
  Shader programs are kept as the driver's binaries (`programs.cc`, in `no_backup/`, which an update of the app
  leaves alone, for this driver only): they are compiled once per device, not in the first match after every update.
  `tools/lab/boot.py` shows the timeline.
- One JS/GL thread with a Looper; Android's native Choreographer drives requestAnimationFrame. Each canvas is a
  GL framebuffer; at the end of a frame the WebGL canvas and the 2D canvas are composited onto
  the Activity's window the way the WebView's compositor stacks them.
- DOM/BOM objects are a small JavaScript prelude (`js/`, one asset in the APK) over native functions;
  WebGL and Canvas2D are native objects.
- Java does what needs the platform: text rasterization and measurement (Paint), image decoding
  (BitmapFactory, the same Skia decoders as the WebView), MP3 decoding (MediaCodec), HTTPS and
  WebSocket over TLS, dialogs, share routing, lifecycle. (Java rather than Kotlin: the app is
  Java already and no Kotlin-only API is needed.)

### Where things are

Under `android/app/src/main`:

- `js/NN-*.js`: the prelude, a file per browser area. They share one function scope and are put
  together in name order by `tools/prelude.sh` when the APK is built (line numbers in stack traces
  are those of its output).
- `cpp/`: `host.cc` (life cycle, JNI entry points), `host_fns.cc` (the `__host` functions),
  `host_diag.cc` (measurements), `js_util.cc` (conversions, calls into the prelude), `present.cc`
  (frames, pacing, composition), `frameloop.cc` (vsyncs), `latestart.cc` (when frames start), `finger.cc`
  over `finger.h` (where the finger will be), `framelog.cc` (when frames are shown), shared through
  `runtime.h`. WebGL: `gl_binding.cc` and
  `gl_{state,validate,texture,uniform,query}.cc` (`gl_state.h`), `gl_replay.cc` (draws repeated). Canvas 2D: `canvas2d.cc`
  (bindings) over `c2d_{style,path,text,draw}.cc` (`c2d.h`) and `c2d_list.h` (what a canvas shows, and
  what of it changed). Memory: `images.cc` over `pixels.h`, `canvas_sleep.cc`, `settle.cc`; see "Memory" below. `glq.h` is generated
  (`tools/glqgen.py`); the rest is formatted with `clang-format` (`cpp/.clang-format`).
- `java/.../rt/`: `NativeRuntime` (threads, frames, input), `Host` (what native code calls; one per
  page, its threads and sockets end with it),
  `HttpRequest`, `WsClient` over `WsFrames`, `AudioDecoder`, `TextRenderer`, `Boot`, `TouchQueue`.
- `java/.../`: `GameSurface` is the Activity's window as the game's surface, `PageWindow` the window over it
  for the setup panel and the WebView (made when needed). `MainActivity` puts `SetupPanel`, `GameWebView`, `UpdatePrompt`, `ShareLinks` and
  the engines together; `NetPolicy` and `StoredFiles` are used by both engines.

`tools/test.sh` runs what can be tested without a device: the patches, the prelude's networking,
cookies and input in Node, the finger's prediction, what 2D canvases draw again and image rows with the host's C++ compiler, and the network
policy, path checks, HTTP, WebSocket frames and touch order on the JVM. Run it, and the pixel comparison below, before a release.

### Threads and frames

- **dya-js** (Java HandlerThread, Looper): V8, the prelude, all WebGL/Canvas2D GL calls (its own
  EGL context on a pbuffer), timers, input. The thread's looper also serves AChoreographer (`frameloop.cc`), so a
  frame runs without a line of Java; Java's Choreographer cost a message, locks and interpreted calls for each vsync.
- three.js as the game has it asks for some 360 WebGL calls to draw 25 objects of which only matrices differ from
  the frame before. `74-three.js` keeps what each object's draw was made of (materials, geometry, lights, render
  state) and while nothing of it changed only computes the matrices, in three.js' own arithmetic, and hands them to
  `gl_replay.cc`, which repeats the recorded draws and gives GL what differs from one to the next. Whatever it
  does not know (an effect, a new object, a changed material) goes through three.js' renderer, and is recorded for the
  next frame; before three.js draws, each program gets back the uniform values three.js believes it to have.
  `73-mixer.js` does the same for animations: an action finds its place among the key times once for
  all its 70 tracks. Players out of the picture (10 of 13 at bat) get their bones turned only when somebody looks: the
  camera sees where they could reach, the page asks for an object by name, a ray is cast. Which animations may wait and
  what is made good afterwards is decided in `73-mixer.js`, who is in the picture in `74-three.js`. Everything drawn or
  read has the same matrices as in three.js, bit for bit.
- Composition depends on the GPU (chosen from `GL_RENDERER` at start):
  - **SurfaceControl layers (`sc.cc`)**: Android 10 and later. Each canvas' buffer goes to SurfaceFlinger as
    a layer of its own; nothing is composed or swapped here. Where the panel is mounted turned against
    the picture (many tablets), display hardware may turn the 3D scene but not a translucent layer over it, and
    SurfaceFlinger then draws both with the GPU for every frame. On Android 12L and later the 2D canvas is
    therefore turned and scaled to the panel's own pixels here, when it changed.
  - **Other real GPUs (inline)**: the JS thread draws the canvases into the window itself and
    swaps, right after the frame's callbacks. Swapping costs about 1 ms there, so a second thread
    would only add work: no second context, no copies, no fences. 2D canvases are drawn from
    their own textures; the WebGL drawing buffer still alternates between two buffers like
    `preserveDrawingBuffer: false`.
  - **Emulator / SwiftShader (dya-compositor thread)**: a second EGL context in the same share
    group draws the presented canvas textures and swaps, because there a swap waits for the host
    renderer. The JS thread hands over a frame (textures + a GL fence); a newer frame replaces
    one not yet drawn. WebGL drawing buffers rotate (up to three); a 2D canvas is copied when it
    changed.
  - One vsync, at most one submission to the GPU where the 2D canvas did not change: the 3D scene goes when the
    page turns to 2D, and the fence made then is the frame's.
  - The depth buffer is discarded when the 3D scene is done, so tiles of it are never written to memory; there is
    one for all drawing buffers. Done means shown, or the page draws the overlay: a canvas that is not shown may be
    drawn for a texture in the middle of the scene. (Should a page ever draw on without clearing it, it is kept
    from then on.)
  - Either way, a WebGL buffer that becomes the drawing buffer after presentation is cleared
    lazily, at its next use; three.js's full `clear()` at the start of a frame replaces that
    clear, so there is no extra render pass.
- Composites happen only when a visible canvas was drawn (WebGL draw/clear on the default
  framebuffer, any 2D drawing), once per vsync, at the end of the frame.
- Touch input goes from the UI thread to the JS thread through one queue in the order it came.
  Moves that directly follow each other are merged and delivered once per frame, right before the
  animation frame callbacks (like Chrome's rAF-aligned input); a touchstart, touchend or
  touchcancel takes the moves before it along, so a move never overtakes the event before it
  (tools/test.sh tests the queue on the JVM).
- From the finger to the display: moves are asked for unbuffered (`requestUnbufferedDispatch`).
  Android otherwise keeps them until the UI thread's next vsync callback, which runs just after
  this thread's frame of that vsync has begun, so every move was shown a frame late.
  Unbuffered, each of the panel's 120 to 240 reports a second went through all of Android's Java for windows and
  views, on the tablet nearly as much work as the game's scripts. So after a move the UI thread sleeps until 2 ms before
  the next frame looks at the touches (`loopNap`): what came until then is one event with a history. 0.4 instead of 1.2
  million cycles a frame on the Xperia, 0.8 instead of 2.7 on the tablet, for samples up to 2 ms older.
- With SurfaceControl the GPU gets the 3D scene as soon as the page goes on to 2D (`drew` in `c2d_draw.cc`), not at the
  frame's end. Not where frames are ready long before SurfaceFlinger picks them up anyway (`hurryLocked`): the second
  submission is a tenth of a frame's CPU work.
- What did not change is not shown again: a page that draws the same picture in every frame (the menus do) costs
  neither GPU nor display work.
- three.js' physical material computes a light probe and environment reflections in every pixel, also without either.
  `21-shaders.js` takes both out of the shader source while it goes to GL. Checked on Adreno 660, Mali-G57 and
  SwiftShader: the same pixels, bit for bit.
- With SurfaceControl on displays up to about 75 Hz a frame starts as late as it can afford
  (`latestart.cc`): a frame that just misses SurfaceFlinger's pick-up would lie around for most of a
  vsync period, and that time is spent before the frame instead, which then has newer touches.
- The bat cursor is drawn where the finger will be when the frame is shown (`finger.cc`, `72-finger.js`).
  Every sample of the panel goes straight to native code, also those that come while the frame is being
  made; a parabola through the last 52 ms is carried on to the time frames were measured to reach the
  display, plus 5 ms for what no clock in the phone sees (the panel's scan, the display's way down to
  the bat). A resting finger is not predicted, and one that stops dead is not carried on past its latest
  speed. Only the drawing moves: the prelude puts the position in around the game's drawing code
  (three edits of dya.js while it is loaded; if they do not match, nothing is predicted) and takes it back
  right after, so a swing is judged by where the finger really was.
- ADPF hint session (API 31+) for both threads with the display's frame time as target.

### Memory

What there is at bat is mostly pictures: buffers on their way to the display, the game's textures, decoded
images. The rules:

- **The window belongs to the game** (`Window.takeSurface`): no SurfaceView, so no buffers of Android's own
  drawing behind it. With SurfaceControl layers the window shows only black and its buffers are 1/8 of its size
  (the largest power of two that divides it). SurfaceFlinger stretches them, and the layers in them, so the
  layers' parent has the inverse scale. Without any buffer the window would get no touches. Since Android 12 a
  window's surface cannot be the parent of native layers: `GameSurface` makes one that can.
- **The WebView and the setup panel exist only while they are shown** (`PageWindow`); a WebView that was only
  created costs 20 to 30 MB. `CookieStore` and `Boot` keep what it was asked for at every start. The online
  servers' cookies are in `CookieStore` too (`CookieJar`, RFC 6265): one owner for all of them. As in the WebView
  build a cookie set for the whole site reaches the page with its next start; the page's own stay with dya.jp.
- **Images** (`images.cc`) are decoded once, ahead of the page where the last start asked for them, uploaded a
  megabyte at a time and then dropped. What they were decoded from is known (`Image::from`), so a second use
  decodes them again (debuggable builds log it; the game never does). One that only 2D canvases drew the last
  time is premultiplied in place on the decoder's thread.
- **Sound** stays 16-bit, and mono when both channels are the same.
- **Canvases** (`canvas_sleep.cc`): a 2D canvas whose texture nobody used for some seconds gives it back. Where
  the recorded list gives the same pixels again, that is all (every canvas of the game at bat); otherwise the
  pixels are kept compressed. The 4x stencil for paths is made with the first path, one for all canvases of a
  size, and goes when no path has come for as long.
- **After loading** (`settle.cc`, 2.5 s without any): garbage collections in V8 (concurrent) and Java, the
  allocator's free lists. V8's young generation is 1 MB (`startV8`).

`__host.mem()` (debuggable builds) lists it. Tried and not kept: three instead of four SurfaceControl buffers
(three frames of four wait for one), a smaller text atlas (samplers round other coordinates: other pixels),
dropping the library's code pages after the start (`madvise`; the kernel maps so much around every page that
12 of 15 MB are back within a second).

### Canvas 2D details that follow Chrome

- Drawing is recorded, not done: a canvas is the list of steps since it was last cleared (or covered by an opaque
  rectangle). When it is shown or read, the list is compared with the one the buffer was drawn from, and only up to
  four rectangles around the differences are drawn again. The game draws its whole overlay for every frame, and
  mostly the same one. What cannot be drawn again later (a canvas as image, a texture about to go) is drawn at once.
  Without render to texture for the samples (the emulator) all of it is drawn again: there, edges in parts drawn
  again are not quite those of the whole (on an Adreno made to go the same way they are).
- Quads (images, rectangles, text) are batched; paths use stencil-then-cover on 4x MSAA
  (`EXT_multisampled_render_to_texture` on tilers, a resolve blit elsewhere).
- Images: premultiplied like Skia ((c·a+127)/255); sampling clamped to the source rectangle.
- Text: Android Paint at the exact (fractional) size, outlines filled as plain coverage, then
  Skia's A8 gamma (exponent 1.4, contrast 0; fitted against the WebView) in the shader; x in
  quarter pixels, baseline on whole pixels; measureText uses the exact run advance.
- Font: for a lang="ja" page Blink uses the font drawing U+4E00 (Japanese) as the primary
  sans-serif font when it can match it by family. Observed: Sony "UD Gothic" (single TTF) is used
  on the Xperia; Roboto stays on the emulator (variable Noto CJK collection). The runtime does the
  same (single, non-variable TTF → primary font with synthesized bold; otherwise Roboto).

### Security model and its limits

- The game's JavaScript runs on V8 **inside the app's own process**, with the JIT on (the CPU
  savings depend on it). A WebView runs page code in a separate, sandboxed renderer process and
  its engine is updated with Chrome; the native runtime has neither. A V8 bug that page code can
  exploit would run with the app's permissions (INTERNET, the cookies) and could get around the
  network rules, which then are only as strong as the process.
- The page code is the game's own files from dya.jp (stored and patched on the device), not
  arbitrary sites, so an attack needs dya.jp (or the online servers' data) to be compromised.
- The network rules are enforced in Java, not in JavaScript, and are written down once, in
  `NetPolicy`: https to three online hosts and one WebSocket server, port 443 only, checked again
  for every redirect. `NetPolicy.decide` is asked for every request of both engines; the prelude
  decides nothing and hands every http(s) request to `Host`. The WebView's Content-Security-Policy is
  made from the same constants. Local files are read only from the game directory (canonical paths), and
  everything else is refused. The page cannot reach the host interface objects directly in release
  builds.
- The bundled V8 is 16.0.141.28, the stable branch of Chrome 160 at the time of the build. It
  gets security fixes only when it is rebuilt: updating means moving `V8_VERSION`/`V8_REV` in
  tools/build_v8.sh to a newer stable tag, rebuilding and releasing the app. (The prebuilt
  fallback, V8 10.0.139.9 from 2022, is unmaintained; release builds should use the source build.)
- V8's own sandbox (the heap sandbox Chrome enables) is off: it needs Chromium's hardened custom
  libc++, while this build uses the NDK's libc++ so that V8 links with the rest of the app. So a
  V8 memory bug is not contained by it. `--jitless` would remove the JIT attack surface but also
  most of the CPU savings, so it is not used.
- The WebView engine remains available in the settings for anyone who prefers its process
  isolation.

### Building V8

`tools/build_v8.sh` (stages `sync`, `gen`, `build`, `dist`, `clean`; default all) checks out
depot_tools and V8 at the pinned commit with its Android DEPS in `~/.cache/dya-v8`
(`DYA_V8_HOME`), builds a monolithic static library for arm64-v8a and x86_64 with gn/ninja and
copies headers, libraries, `args.gn`, the embedder defines and SHA256SUMS to `dist/`. The build
stops when less than 15 GB of disk is free (`DYA_V8_MIN_FREE_GB`). A full sync and both ABIs take
about 25 GB and an hour or more; `clean` deletes the object files (the checkout and `dist/`
stay).

- Settings: release, symbol level 0, JIT tiers (Ignition, Sparkplug, Maglev, TurboFan),
  pointer compression, built-in snapshot; no ICU (the game uses no Intl), no WebAssembly, no
  Temporal (it would need a Rust library), no PartitionAlloc (V8's flag code frees memory it
  did not allocate with it and crashes at start up), no sandbox (see above).
- It is compiled against the NDK's libc++ (not Chromium's custom libc++). The APK build then
  uses the newest installed NDK, checks that its libc++ is at least the one V8 was built with
  (`dist/LIBCPP_VERSION`) and links it into `libdyart.so`. (With the prebuilt V8, a library of its
  own, both use a packaged `libc++_shared.so`.)
- Tried and not kept: V8 laid out and optimized for a recorded match (PGO), and a patch that lets the game's two
  largest functions (115 and 85 KB of bytecode, V8's limit for more than baseline code is 60) reach Maglev. The JS
  thread does 6 % less, but every new situation in a match throws the large functions' code away and compiles them
  anew (55 ms each): 0 to 4 % in all, for an APK 23 % larger.
- `tools/v8.sha256` holds the checksums of the libraries built here; the APK build says so when
  a rebuild (other host or toolchain) gives different bytes. `DYA_V8=source|prebuilt` forces
  one V8.
- Licenses of V8 and the third-party code linked into it are in `assets/licenses` and
  THIRD_PARTY.md.

### Selecting the engine

Exit dialog → 設定 → 実行エンジン切替 (native is the default; WebView). For tests, release builds:
`adb shell am broadcast -f 0x20 -n jp.dya.offline/.EngineReceiver --es engine native|webview`
(persisted; the receiver requires the DUMP permission, which only the shell has). Debuggable
builds also take `adb shell am start -n jp.dya.offline/.MainActivity --es engine native|webview`.
Debuggable builds open a debug socket: `adb forward tcp:9334 localabstract:dyart_debug`, then one
JSON string of JavaScript per line; the reply is one JSON string per line.

### Measuring

`tools/lab/` drives a debuggable build through the debug socket in a repeatable way: the stored
copy of m.html on the device gets a first script that seeds `Math.random` and holds animation
frames until the game has loaded, then the clocks are replaced by a virtual 60 Hz clock and one
game step runs per vsync, with touches at fixed steps. Two runs of the same build give the same
pixels (WebGL and 2D canvas) and the same matrices, bit for bit, every 20 steps from the title
through the menus into batting or fielding (`px.py`, compared with `pxcmp.py`), so a change can
be checked for identical output. `perf.py` measures the same session: JS thread CPU per frame,
CPU per thread, V8 profile self time by script and function, heap and GC, and WebGL/Canvas2D calls
per frame. Nothing of it goes into the APK; outputs go to `build/lab`.
The game chooses one of four stadiums by the time of day when it loads: `HOUR` sets it for the page (default 16), and
a change to drawing is to be compared in all four (`HOUR=7`, `12`, `16`, `22`).

`replay.py` draws two small scenes with the page's renderer, once by three.js alone and once with repeated draws in
between (`gl_replay.cc`, above), and compares every pixel. Unlike a match, it goes back and forth between the two ways.

`scenes.py` gives the CPU cycles per frame of a release build by scene: title, menu, at bat, with a moving finger, in play.

`__host.diag({c2dVerify:true})` draws every 2D canvas that was redrawn in parts again as a whole, and counts the
pixels that differ (`c2dWrong` in `__host.stats()`, expected 0). `__host.diag({query:true})` times 3D, 2D and
composition on the GPU where it has timer queries (Adreno; not Mali).

`boot.py` prints where the time of a start goes, also of a release build: the runtime writes its timeline
to logcat when `log.tag.DYATIME` asks for it (`BootTrace.java`, `boottrace.cc`).

`bench.py` compares builds at bat: start, CPU per thread, memory. `cpuprof.py` samples the JS thread and tells
the time by library, by our function, by JavaScript function and by what those call; `EV=raw-stall-frontend:u` samples
the waits for instructions instead. They, `latency.py` and `perf.py` tap blindly only when the game is on top: the
question of Play Protect whether to send the app to Google is answered with no.

About half of the JS thread's cycles are such waits: a frame runs through much code (the GL driver, V8, the page's
two functions of 180 KB) rather than through long loops. So what counts is fewer calls, and code that lies
together: `cpp/hot.order` (made by `order.py`) tells the linker which functions a frame runs.

`latency.py` measures how far the bat lags behind the finger: a virtual touch panel (the device's
`hid` command, so touches take the real way through the kernel) moves up and down, the runtime logs
each touch with its hardware time and each frame with the time the display showed it, and the lag is
the shift that fits both curves best (it repeats within about 0.5 ms). What the panel and the screen's
pixels add themselves is not in it. Measured on an Xperia 5 III, median ms:

| | 1.0.1 | 1.0.2 | with the prediction |
|---|---|---|---|
| 120 Hz | 39 | 26 | -2 |
| 60 Hz | 43-60 | 34 | -4 |
| slow cores only, 120 Hz | 48 | 35 | -3 |
| slow cores only, 60 Hz | 70 | 40 (51 without the late start) | -3 |

Below zero: the 5 ms for the panel and the display, which this measurement does not see. A prediction can
be wrong, so `off` tells how far the bat is from the finger's place at that moment (rms in game px, the screen
is 640 wide; 1.0.2 and with the prediction): one swing a second 3.0 and 0.4, two 6.0 and 1.7, quick
strokes with stops (`SWING=strokes`) 4.9 and 0.9; on slow cores at 60 Hz two swings 11.3 and 2.2, strokes 8.8
and 2.4. What a finger does next cannot be predicted at all: letting go (the swing) still takes 1.0.2's time.

The slow cores (`"affinity":2`) stand in for a cheap phone: about 10 ms of CPU a frame. Tried there
without effect on the lag: GL on its own thread, no frame timeline, swapping instead of
SurfaceControl, discarding depth, one vertex buffer.

On the emulator the GL numbers say little about a phone: gfxstream makes some calls round trips
to the host (`glBufferData` waits for the host, which makes Canvas2D `stroke`/`fill` look like
most of the JS thread's time). JavaScript self time and call counts carry over; GL driver,
composition and swap costs must be measured on a device.
