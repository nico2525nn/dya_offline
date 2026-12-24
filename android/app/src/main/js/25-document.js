// SPDX-License-Identifier: GPL-3.0-or-later
// ---- document
function Document() {
  this.nodeType = 9;
  this.nodeName = '#document';
  this.childNodes = [];
  this.parentNode = null;
  this.readyState = 'loading';
  this.ontouchstart = null; this.ontouchend = null; this.ontouchmove = null; this.ontouchcancel = null;
}
Document.prototype = Object.create(Node.prototype);
Document.prototype.createElement = function (tag) {
  tag = String(tag).toLowerCase();
  if (tag === 'canvas') return new HTMLCanvasElement();
  if (tag === 'img') return new HTMLImageElement();
  if (tag === 'a') return new Anchor();
  return new Element(tag);
};
Document.prototype.createElementNS = function (ns, tag) { return this.createElement(tag); };
Document.prototype.createTextNode = function (s) { return new Text(s); };
Document.prototype.createDocumentFragment = function () { return new Element('#fragment'); };
Document.prototype.createEvent = function () { var e = new Event(''); e.initEvent = function (t, b, c) { this.type = t; this.bubbles = b; this.cancelable = c; }; return e; };
Document.prototype.getElementById = function (id) { var r = null; walk(this, function (n) { if (!r && n.nodeType === 1 && n.id === String(id)) r = n; }); return r; };
Document.prototype.getElementsByTagName = Element.prototype.getElementsByTagName;
Document.prototype.getElementsByClassName = Element.prototype.getElementsByClassName;
Document.prototype.querySelector = Element.prototype.querySelector;
Document.prototype.querySelectorAll = Element.prototype.querySelectorAll;
Document.prototype.hasFocus = function () { return true; };
Document.prototype.elementFromPoint = function (x, y) { return hitTest(x, y); };
Object.defineProperty(Document.prototype, 'documentElement', { get: function () { return this.childNodes[0] || null; } });
Object.defineProperty(Document.prototype, 'head', { get: function () { return this._head || null; } });
Object.defineProperty(Document.prototype, 'body', { get: function () { return this._body || null; } });
Object.defineProperty(Document.prototype, 'cookie', { get: function () { return cookieString(); }, set: function (v) { setCookie(String(v)); } });
Object.defineProperty(Document.prototype, 'domain', { get: function () { return 'dya.jp'; }, set: function () {} });
Object.defineProperty(Document.prototype, 'URL', { get: function () { return BASE; } });
Object.defineProperty(Document.prototype, 'documentURI', { get: function () { return BASE; } });
Object.defineProperty(Document.prototype, 'referrer', { get: function () { return ''; } });
Object.defineProperty(Document.prototype, 'visibilityState', { get: function () { return hidden ? 'hidden' : 'visible'; } });
Object.defineProperty(Document.prototype, 'hidden', { get: function () { return hidden; } });
Object.defineProperty(Document.prototype, 'location', { get: function () { return G.location; }, set: function (v) { navigate(String(v)); } });
Document.prototype.title = 'ダイナマイト野球';
Document.prototype.charset = Document.prototype.characterSet = 'UTF-8';
Document.prototype.compatMode = 'CSS1Compat';
var hidden = false;
var document = new Document();
G.document = document;
G.Document = G.HTMLDocument = Document;

// ------------------------------------------------------------------ HTML loading
var VOID = { area: 1, base: 1, br: 1, col: 1, embed: 1, hr: 1, img: 1, input: 1, link: 1, meta: 1, source: 1, track: 1, wbr: 1 };
function parseAttrs(s) {
  var out = {};
  var re = /([^\s=\/>]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?/g, m;
  while ((m = re.exec(s))) out[m[1].toLowerCase()] = m[2] !== undefined ? m[2] : m[3] !== undefined ? m[3] : m[4] !== undefined ? m[4] : '';
  return out;
}
var cssRules = {};   // tag -> {prop: value} from the page's <style> blocks (simple selectors only)
function parseCSS(text) {
  text = text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/<!--|-->/g, '');
  var re = /([^{}]+)\{([^}]*)\}/g, m;
  while ((m = re.exec(text))) {
    var decls = {};
    m[2].split(';').forEach(function (d) { var i = d.indexOf(':'); if (i > 0) decls[jsName(d.slice(0, i))] = d.slice(i + 1).trim(); });
    m[1].split(',').forEach(function (sel) {
      sel = sel.trim().toLowerCase();
      if (!/^[a-z]+$/.test(sel)) return;
      var r = cssRules[sel] || (cssRules[sel] = {});
      for (var k in decls) r[k] = decls[k];
    });
  }
}
// Builds DOM from markup into parent; when top is true, also runs scripts and tracks head/body.
function parseHTML(html, parent, top) {
  // Both cases spelled out: an /i takes V8 10 ms, for the case tables of the negated classes.
  var re = /<[sS][cC][rR][iI][pP][tT]\b([^>]*)>([\s\S]*?)<\/[sS][cC][rR][iI][pP][tT]\s*>|<[sS][tT][yY][lL][eE]\b[^>]*>([\s\S]*?)<\/[sS][tT][yY][lL][eE]\s*>|<[nN][oO][sS][cC][rR][iI][pP][tT]\b[^>]*>[\s\S]*?<\/[nN][oO][sS][cC][rR][iI][pP][tT]\s*>|<!--[\s\S]*?-->|<![dD][oO][cC][tT][yY][pP][eE][^>]*>|<(\/?)([a-zA-Z][a-zA-Z0-9-]*)((?:\s+[^\s=\/>]+(?:\s*=\s*(?:"[^"]*"|'[^']*'|[^\s>]+))?)*)\s*(\/?)>/g;
  var stack = [parent], m;
  function cur() { return stack[stack.length - 1]; }
  while ((m = re.exec(html))) {
    if (m[1] !== undefined || (m[0].slice(0, 7).toLowerCase() === '<script')) {
      if (!top) continue;
      var attrs = parseAttrs(m[1] || '');
      var type = (attrs.type || '').toLowerCase();
      if (type && type !== 'text/javascript' && type !== 'application/javascript' && type !== 'module') continue;
      var s = document.createElement('script');
      for (var a in attrs) s.attributes[a] = attrs[a];
      cur().appendChild(s);
      if (attrs.src !== undefined) {
        var abs = resolveURL(attrs.src), rel = H.storedPath(abs);
        if (rel === null) { if (BOOT.debug) H.log(1, 'script not loaded: ' + abs.replace(/\?.*$/, '')); continue; }
        var code = H.readText(rel);
        if (code === null) { if (BOOT.debug) H.log(2, 'missing script ' + rel); continue; }
        currentScript = s;
        H.eval(editScript(rel, code), abs.replace(/\?.*$/, ''));
        if (rel === 'images/three.min.js') { installMixer(G.THREE); installThree(G.THREE); if (G.THREE && G.THREE.REVISION === '109') fastRays(G.THREE); }
      } else {
        currentScript = s;
        H.eval(m[2], BASE + '#inline');
      }
      currentScript = null;
      continue;
    }
    if (m[3] !== undefined) { parseCSS(m[3]); continue; }
    var tag = m[5];
    if (!tag) continue;
    tag = tag.toLowerCase();
    if (m[4] === '/') {
      for (var i = stack.length - 1; i > 0; i--) if (stack[i].localName === tag) { stack.length = i; break; }
      continue;
    }
    if (top && (tag === 'html' || tag === 'head' || tag === 'body')) {
      var el = tag === 'html' ? document._html : tag === 'head' ? document._head : document._body;
      if (!el) {
        el = document.createElement(tag);
        if (tag === 'html') { document._html = el; document.appendChild(el); }
        else { document._html.appendChild(el); if (tag === 'head') document._head = el; else document._body = el; }
      }
      var at = parseAttrs(m[6] || '');
      for (var k in at) el.setAttribute(k, at[k]);
      stack = [document, document._html, el].filter(Boolean);
      if (tag === 'html') stack = [document, el];
      continue;
    }
    if (tag === 'meta' || tag === 'link' || tag === 'title') continue;
    var e = document.createElement(tag);
    var at2 = parseAttrs(m[6] || '');
    for (var k2 in at2) e.setAttribute(k2, at2[k2]);
    cur().appendChild(e);
    if (!VOID[tag] && m[7] !== '/') stack.push(e);
  }
}
var currentScript = null;
Object.defineProperty(Document.prototype, 'currentScript', { get: function () { return currentScript; } });
