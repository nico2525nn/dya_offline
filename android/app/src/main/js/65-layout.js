// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ layout and compositing
// The page is the canvases plus, rarely, the "da" panel (block boxes with background images and an
// image link). Canvases become compositor layers; everything else is painted into one overlay canvas.
var docHeight, layersDirty = true, repaintOverlay = true;
var overlay = null, overlayCtx = null, overlayOps = [];
var lastLayers = '';
var bgImages = {};
function bgImage(url) {
  var m = /url\(\s*['"]?([^'")]+)['"]?\s*\)/.exec(url || '');
  if (!m) return null;
  var abs = resolveURL(m[1]);
  var img = bgImages[abs];
  if (!img) { img = bgImages[abs] = new HTMLImageElement(); img.addEventListener('load', function () { repaintOverlay = true; markLayout(); }); img.src = abs; }
  return img;
}
function cs(el, k) {   // inline style, then the page's simple tag rules
  var v = el.style[k];
  if (v !== '' && v !== undefined) return v;
  var r = cssRules[el.localName];
  return r && r[k] !== undefined ? r[k] : '';
}
function edge(el, k, ref) {
  var t = parsePx(cs(el, k + 'Top'), ref), r = parsePx(cs(el, k + 'Right'), ref), b = parsePx(cs(el, k + 'Bottom'), ref), l = parsePx(cs(el, k + 'Left'), ref);
  var all = cs(el, k);
  if (all) {
    var p = all.trim().split(/\s+/);
    var v = p.map(function (x) { return x === 'auto' ? 'auto' : parsePx(x, ref); });
    var T = v[0], R = v.length > 1 ? v[1] : T, B = v.length > 2 ? v[2] : T, L = v.length > 3 ? v[3] : R;
    if (t === null) t = T; if (r === null) r = R; if (b === null) b = B; if (l === null) l = L;
  }
  return { t: t === 'auto' ? 'auto' : t || 0, r: r === 'auto' ? 'auto' : r || 0, b: b === 'auto' ? 'auto' : b || 0, l: l === 'auto' ? 'auto' : l || 0 };
}
function isInline(el) {
  var d = cs(el, 'display');
  if (d) return d.indexOf('inline') === 0;
  return el.localName === 'a' || el.localName === 'img' || el.localName === 'span' || (el.localName === 'canvas' && !(cssRules.canvas && cssRules.canvas.display === 'block'));
}
// Lays out el's children in a containing block; returns the content height used by in-flow boxes.
function layoutChildren(el, cx, cy, cw, abs) {
  var y = cy, lineX = cx, lineH = 0;
  for (var i = 0; i < el.childNodes.length; i++) {
    var c = el.childNodes[i];
    if (c.nodeType !== 1) continue;
    if (c.localName === 'script' || c.localName === 'style' || c.localName === 'noscript') continue;
    if (cs(c, 'display') === 'none') { c._box = null; markHidden(c); continue; }
    var pos = cs(c, 'position');
    if (pos === 'absolute' || pos === 'fixed') {
      // static position for missing offsets
      var stX = lineH ? lineX : cx, stY = y;
      abs.push({ el: c, sx: stX, sy: stY, fixed: pos === 'fixed' });
      continue;
    }
    if (isInline(c)) {
      var wh = intrinsic(c, cw);
      c._box = { x: lineX, y: y, w: wh[0], h: wh[1] };
      c._fixed = false;
      layoutChildren(c, lineX, y, wh[0], abs);
      if (c.localName === 'a') {   // an inline box around its content
        var bb = contentBounds(c);
        if (bb) { c._box = bb; wh = [bb.w, bb.h]; }
      }
      lineX += wh[0];
      lineH = Math.max(lineH, wh[1]);
      continue;
    }
    if (lineH) { y += lineH; lineH = 0; lineX = cx; }
    y = layoutBlock(c, cx, y, cw, abs);
  }
  if (lineH) y += lineH;
  return y - cy;
}
function contentBounds(el) {
  var r = null;
  walk(el, function (n) { if (n._box) { var b = n._box; if (!r) r = { x: b.x, y: b.y, w: b.w, h: b.h }; else { var x1 = Math.max(r.x + r.w, b.x + b.w), y1 = Math.max(r.y + r.h, b.y + b.h); r.x = Math.min(r.x, b.x); r.y = Math.min(r.y, b.y); r.w = x1 - r.x; r.h = y1 - r.y; } } });
  return r;
}
function markHidden(el) { walk(el, function (n) { n._box = null; }); }
function intrinsic(c, cw) {
  var w = parsePx(cs(c, 'width'), cw), h = parsePx(cs(c, 'height'), null);
  if (c.localName === 'canvas') { if (w === null) w = c._w; if (h === null) h = c._h; }
  else if (c.localName === 'img') { if (w === null) w = c.width; if (h === null) h = c.height; }
  return [w || 0, h || 0];
}
function layoutBlock(c, cx, y, cw, abs) {
  var m = edge(c, 'margin', cw), p = edge(c, 'padding', cw);
  var w = parsePx(cs(c, 'width'), cw);
  var h = parsePx(cs(c, 'height'), null);
  if (c.localName === 'canvas') { var ih = intrinsic(c, cw); w = ih[0]; h = ih[1]; }
  var ml = m.l === 'auto' ? 0 : m.l, mr = m.r === 'auto' ? 0 : m.r;
  if (w === null) w = Math.max(0, cw - ml - mr - p.l - p.r);
  else if (m.l === 'auto' && m.r === 'auto') ml = Math.max(0, (cw - w - p.l - p.r) / 2);
  else if (m.l === 'auto') ml = Math.max(0, cw - w - p.l - p.r - mr);
  var x = cx + ml;
  var top = y + (m.t === 'auto' ? 0 : m.t);
  var inner = layoutChildren(c, x + p.l, top + p.t, w, abs);
  if (h === null) h = inner;
  c._box = { x: x, y: top, w: w + p.l + p.r, h: h + p.t + p.b };
  c._fixed = false;
  return top + c._box.h + (m.b === 'auto' ? 0 : m.b);
}
function layoutAbs(list, cbx, cby, cbw, cbh) {
  for (var i = 0; i < list.length; i++) {
    var a = list[i], c = a.el;
    var l = parsePx(cs(c, 'left'), cbw), t = parsePx(cs(c, 'top'), cbh);
    var x = l === null ? a.sx : (a.fixed ? 0 : cbx) + l, y = t === null ? a.sy : (a.fixed ? 0 : cby) + t;
    var w = parsePx(cs(c, 'width'), cbw), h = parsePx(cs(c, 'height'), cbh);
    var p = edge(c, 'padding', cbw);
    if (c.localName === 'canvas' || c.localName === 'img') { var ih = intrinsic(c, cbw); w = ih[0]; h = ih[1]; }
    var inner = [];
    var used = layoutChildren(c, x + p.l, y + p.t, w === null ? 0 : w, inner);
    if (w === null) { var cb = contentBounds(c); w = cb ? cb.x + cb.w - x : 0; }
    if (h === null) h = used;
    c._box = { x: x, y: y, w: w + p.l + p.r, h: h + p.t + p.b };
    c._fixed = a.fixed;
    layoutAbs(inner, x, y, w, h);
  }
}
var layoutRunning = false;
function flushLayout() {
  if (!docDirty || layoutRunning || !document._body) return;
  needViewport();
  layoutRunning = true;
  docDirty = false;
  var body = document._body;
  var bodyPos = cs(body, 'position') || 'static';
  var abs = [];
  var bh = layoutChildren(body, 0, 0, VW, abs);
  body._box = { x: 0, y: 0, w: VW, h: Math.max(bh, VH) };
  if (document._html) document._html._box = body._box;
  layoutAbs(abs, 0, 0, VW, VH);
  // scrollable height: with a fixed body nothing scrolls
  var maxY = VH;
  if (bodyPos !== 'fixed') {
    walk(body, function (n) { if (n._box && !n._fixed) maxY = Math.max(maxY, n._box.y + n._box.h); });
  }
  docHeight = maxY;
  if (scrollY > Math.max(0, docHeight - VH)) scrollY = Math.max(0, docHeight - VH);
  layersDirty = true;
  repaintOverlay = true;
  layoutRunning = false;
}
function collectPaint() {
  // paint order = tree order; canvases become layers, other boxes paint into the overlay
  var layers = [], ops = [];
  function visit(n) {
    if (n.nodeType !== 1 || !n._box) return;
    if (cs(n, 'visibility') === 'hidden') return;
    var b = n._box, sy = n._fixed ? 0 : scrollY;
    if (n.localName === 'canvas') {
      if (n._kind) {
        // canvases above overlay content would need several overlays; the page never does that
        layers.push(n.__canvasId, b.x, b.y - sy, b.w, b.h);
      }
      return;
    }
    var bgc = cs(n, 'backgroundColor'), bgi = cs(n, 'backgroundImage');
    if (bgc && bgc !== 'transparent') ops.push({ t: 'fill', c: bgc, x: b.x, y: b.y - sy, w: b.w, h: b.h });
    if (bgi && bgi !== 'none') {
      var img = bgImage(bgi);
      if (img) ops.push({ t: 'bg', img: img, el: n, x: b.x, y: b.y - sy, w: b.w, h: b.h });
    }
    if (n.localName === 'img' && n._src) ops.push({ t: 'img', img: n, x: b.x, y: b.y - sy, w: b.w, h: b.h });
    for (var i = 0; i < n.childNodes.length; i++) visit(n.childNodes[i]);
  }
  if (document._body) visit(document._body);
  return { layers: layers, ops: ops };
}
function paintOverlay(ops) {
  if (!ops.length) return false;
  if (!overlay) {
    overlay = new HTMLCanvasElement();
    overlay.width = Math.round(VW * DPR);
    overlay.height = Math.round(VH * DPR);
    overlayCtx = overlay.getContext('2d');
  }
  var c = overlayCtx;
  c.setTransform(1, 0, 0, 1, 0, 0);
  c.clearRect(0, 0, overlay.width, overlay.height);
  c.setTransform(DPR, 0, 0, DPR, 0, 0);
  ops.forEach(function (o) {
    if (o.y > VH || o.y + o.h < 0) return;
    if (o.t === 'fill') { c.fillStyle = o.c; c.fillRect(o.x, o.y, o.w, o.h); }
    else if (o.t === 'img') { if (o.img._complete && o.img._nw) c.drawImage(o.img, o.x, o.y, o.w, o.h); }
    else if (o.t === 'bg') {
      var img = o.img;
      if (!img._complete || !img._nw) return;
      var size = cs(o.el, 'backgroundSize'), posv = (cs(o.el, 'backgroundPosition') || '0% 0%').split(/\s+/);
      var iw = img._nw, ih = img._nh;
      if (/^100%\s+auto$/.test(size)) { ih = ih * o.w / iw; iw = o.w; }
      var px = posv[0] === 'center' ? 0.5 : posv[0] === 'right' ? 1 : 0;
      var py = (posv[1] || 'center') === 'center' ? 0.5 : posv[1] === 'bottom' ? 1 : 0;
      var dx = o.x + (o.w - iw) * px, dy = o.y + (o.h - ih) * py;
      c.save();
      c.beginPath(); c.rect(o.x, o.y, o.w, o.h);
      // clip by drawing only the visible part of the image
      var sx0 = Math.max(o.x, dx), sy0 = Math.max(o.y, dy), sx1 = Math.min(o.x + o.w, dx + iw), sy1 = Math.min(o.y + o.h, dy + ih);
      if (sx1 > sx0 && sy1 > sy0) {
        var kx = img._nw / iw, ky = img._nh / ih;
        c.drawImage(img, (sx0 - dx) * kx, (sy0 - dy) * ky, (sx1 - sx0) * kx, (sy1 - sy0) * ky, sx0, sy0, sx1 - sx0, sy1 - sy0);
      }
      c.restore();
    }
  });
  return true;
}
// Called at the end of every task: layout, overlay, layer list for the compositor.
function flush() {
  flushLayout();
  if (!layersDirty && !repaintOverlay) return;
  var p = collectPaint();
  var hasOverlay = false;
  if (repaintOverlay || layersDirty) hasOverlay = paintOverlay(p.ops);
  var layers = p.layers;
  if (hasOverlay) layers = layers.concat([overlay.__canvasId, 0, 0, VW, VH]);
  var key = layers.join(',');
  if (key !== lastLayers) { lastLayers = key; H.setLayers(layers); }
  layersDirty = false;
  repaintOverlay = false;
}
function hitTest(x, y) {
  flushLayout();
  var hit = null;
  function visit(n) {
    if (n.nodeType !== 1 || !n._box) return;
    var b = n._box, sy = n._fixed ? 0 : scrollY;
    if (x >= b.x && x < b.x + b.w && y >= b.y - sy && y < b.y - sy + b.h) hit = n;
    for (var i = 0; i < n.childNodes.length; i++) visit(n.childNodes[i]);
  }
  if (document._body) visit(document._body);
  return hit || document._body;
}
