# Native runtime (experimental)

A browser-like host that runs the downloaded, patched game files (m.html scripts, dya.js,
socket.js, three.js r109, GLTFLoader, SkeletonUtils) without a WebView. The game code is not
ported or rewritten; the runtime provides the web APIs it calls. The WebView path stays the
default; the native runtime is selected by a setting.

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

- C++ host (`android/app/src/main/cpp`) embedding V8 10.0 with JIT (prebuilt from
  v8-android-buildscripts, fetched by tools/fetch_v8.sh, not committed).
- One JS/GL thread with a Looper; Choreographer drives requestAnimationFrame. Each canvas is a
  GL framebuffer; at the end of a frame the WebGL canvas and the 2D canvas are composited onto
  one SurfaceView surface the way the WebView's compositor stacks them.
- DOM/BOM objects are a small JavaScript prelude (assets/runtime) over native functions;
  WebGL and Canvas2D are native objects.
- Java does what needs the platform: text rasterization and measurement (Paint), image decoding
  (BitmapFactory, the same Skia decoders as the WebView), MP3 decoding (MediaCodec), HTTPS and
  WebSocket over TLS, dialogs, share routing, lifecycle. (Java rather than Kotlin: the app is
  Java already and no Kotlin-only API is needed.)
