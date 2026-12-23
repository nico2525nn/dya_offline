// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ DOM
var docDirty = true;       // layout needs recomputing
function markLayout() { docDirty = true; }

function parsePx(v, ref) {
  if (v === undefined || v === null || v === '' || v === 'auto') return null;
  v = String(v).trim();
  if (/px$/.test(v)) return parseFloat(v);
  if (/%$/.test(v)) return ref == null ? null : parseFloat(v) * ref / 100;
  if (/v[hw]$/.test(v)) needViewport();
  if (/vh$/.test(v)) return parseFloat(v) * VH / 100;
  if (/vw$/.test(v)) return parseFloat(v) * VW / 100;
  if (/^-?[\d.]+$/.test(v)) return parseFloat(v);
  return null;
}
function cssName(k) { return k.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }); }
function jsName(k) { return k.trim().toLowerCase().replace(/-([a-z])/g, function (m, c) { return c.toUpperCase(); }); }

function makeStyle(el) {
  var store = {};
  var api = {
    setProperty: function (k, v) { k = jsName(k); v = String(v); if (store[k] === v) return; store[k] = v; markLayout(); },
    getPropertyValue: function (k) { return store[jsName(k)] || ''; },
    removeProperty: function (k) { delete store[jsName(k)]; markLayout(); }
  };
  Object.defineProperty(api, 'cssText', {
    get: function () { return Object.keys(store).map(function (k) { return cssName(k) + ': ' + store[k] + ';'; }).join(' '); },
    set: function (v) {
      store = {};
      String(v).split(';').forEach(function (d) { var i = d.indexOf(':'); if (i > 0) store[jsName(d.slice(0, i))] = d.slice(i + 1).trim(); });
      markLayout();
    }
  });
  return new Proxy(api, {
    get: function (t, k) { if (k in t) return t[k]; return typeof k === 'string' ? (store[k] !== undefined ? store[k] : '') : undefined; },
    set: function (t, k, v) {
      if (k === 'cssText') { t.cssText = v; return true; }
      v = v === null || v === undefined ? '' : String(v);
      if (store[k] === v) return true;   // the same value: nothing to lay out again
      store[k] = v;
      markLayout();
      return true;
    },
    has: function (t, k) { return true; }
  });
}

// Named access on window: elements with an id are visible as globals (behind real globals)
var namedProps = Object.create(Object.getPrototypeOf(G));
Object.setPrototypeOf(G, namedProps);
function registerId(id) {
  if (!id || Object.prototype.hasOwnProperty.call(namedProps, id)) return;
  Object.defineProperty(namedProps, id, { get: function () { return document.getElementById(id) || undefined; }, configurable: true });
}
var nodeId = 1;
function Node() {}
Node.prototype = Object.create(EventTarget.prototype);
Node.prototype.constructor = Node;
Node.ELEMENT_NODE = 1; Node.TEXT_NODE = 3; Node.DOCUMENT_NODE = 9;
Node.prototype.appendChild = function (c) {
  if (c.parentNode) c.parentNode.removeChild(c);
  this.childNodes.push(c);
  c.parentNode = this;
  markLayout();
  return c;
};
Node.prototype.insertBefore = function (c, ref) {
  if (!ref) return this.appendChild(c);
  if (c.parentNode) c.parentNode.removeChild(c);
  var i = this.childNodes.indexOf(ref);
  this.childNodes.splice(i < 0 ? this.childNodes.length : i, 0, c);
  c.parentNode = this;
  markLayout();
  return c;
};
Node.prototype.removeChild = function (c) {
  var i = this.childNodes.indexOf(c);
  if (i >= 0) this.childNodes.splice(i, 1);
  c.parentNode = null;
  markLayout();
  return c;
};
Node.prototype.replaceChild = function (n, old) { this.insertBefore(n, old); return this.removeChild(old); };
Node.prototype.remove = function () { if (this.parentNode) this.parentNode.removeChild(this); };
Node.prototype.contains = function (n) { for (; n; n = n.parentNode) if (n === this) return true; return false; };
Node.prototype.hasChildNodes = function () { return this.childNodes.length > 0; };
Object.defineProperty(Node.prototype, 'firstChild', { get: function () { return this.childNodes[0] || null; } });
Object.defineProperty(Node.prototype, 'lastChild', { get: function () { return this.childNodes[this.childNodes.length - 1] || null; } });
Object.defineProperty(Node.prototype, 'children', { get: function () { return this.childNodes.filter(function (n) { return n.nodeType === 1; }); } });
Object.defineProperty(Node.prototype, 'parentElement', { get: function () { return this.parentNode && this.parentNode.nodeType === 1 ? this.parentNode : null; } });
Object.defineProperty(Node.prototype, 'ownerDocument', { get: function () { return document; } });
Object.defineProperty(Node.prototype, 'nextSibling', { get: function () { var p = this.parentNode; if (!p) return null; return p.childNodes[p.childNodes.indexOf(this) + 1] || null; } });
Object.defineProperty(Node.prototype, 'previousSibling', { get: function () { var p = this.parentNode; if (!p) return null; return p.childNodes[p.childNodes.indexOf(this) - 1] || null; } });
G.Node = Node;

function Text(s) { this.nodeType = 3; this.nodeName = '#text'; this.data = String(s); this.childNodes = []; this.parentNode = null; }
Text.prototype = Object.create(Node.prototype);
Object.defineProperty(Text.prototype, 'textContent', { get: function () { return this.data; }, set: function (v) { this.data = String(v); } });

function Element(tag) {
  this.nodeType = 1;
  this.tagName = this.nodeName = tag.toUpperCase();
  this.localName = tag.toLowerCase();
  this.childNodes = [];
  this.parentNode = null;
  this.attributes = {};
  this.style = makeStyle(this);
  this._uid = nodeId++;
}
Element.prototype = Object.create(Node.prototype);
Element.prototype.constructor = Element;
Element.prototype.setAttribute = function (k, v) {
  k = String(k).toLowerCase(); v = String(v);
  this.attributes[k] = v;
  if (k === 'style') this.style.cssText = v;
  else if (k === 'id') { this._id = v; registerId(v); }
  else if (k === 'class') this._cls = v;
  else if (this._attrHook) this._attrHook(k, v);
  markLayout();
};
Element.prototype.getAttribute = function (k) { k = String(k).toLowerCase(); if (k === 'style') return this.style.cssText; return k in this.attributes ? this.attributes[k] : null; };
Element.prototype.hasAttribute = function (k) { return String(k).toLowerCase() in this.attributes; };
Element.prototype.removeAttribute = function (k) { delete this.attributes[String(k).toLowerCase()]; markLayout(); };
Object.defineProperty(Element.prototype, 'id', { get: function () { return this._id || ''; }, set: function (v) { this._id = String(v); this.attributes.id = this._id; registerId(this._id); } });
Object.defineProperty(Element.prototype, 'className', { get: function () { return this._cls || ''; }, set: function (v) { this._cls = String(v); } });
Object.defineProperty(Element.prototype, 'classList', { get: function () {
  var el = this;
  function list() { return (el._cls || '').split(/\s+/).filter(Boolean); }
  return { add: function (c) { var l = list(); if (l.indexOf(c) < 0) l.push(c); el._cls = l.join(' '); markLayout(); },
           remove: function (c) { el._cls = list().filter(function (x) { return x !== c; }).join(' '); markLayout(); },
           contains: function (c) { return list().indexOf(c) >= 0; },
           toggle: function (c) { if (this.contains(c)) this.remove(c); else this.add(c); } };
} });
Object.defineProperty(Element.prototype, 'innerHTML', {
  get: function () { return ''; },
  set: function (html) {
    this.childNodes.forEach(function (c) { c.parentNode = null; });
    this.childNodes = [];
    parseHTML(String(html), this, false);
    markLayout();
  }
});
Object.defineProperty(Element.prototype, 'textContent', {
  get: function () { return this.childNodes.map(function (c) { return c.textContent; }).join(''); },
  set: function (v) { this.childNodes = []; this.appendChild(new Text(v)); }
});
Object.defineProperty(Element.prototype, 'innerText', Object.getOwnPropertyDescriptor(Element.prototype, 'textContent'));
Element.prototype.getElementsByTagName = function (tag) {
  tag = tag.toUpperCase();
  var out = [];
  walk(this, function (n) { if (n.nodeType === 1 && (tag === '*' || n.tagName === tag)) out.push(n); });
  return out;
};
Element.prototype.getElementsByClassName = function (c) { var out = []; walk(this, function (n) { if (n.nodeType === 1 && n.classList.contains(c)) out.push(n); }); return out; };
Element.prototype.querySelectorAll = function (sel) { return querySelectorAll(this, sel); };
Element.prototype.querySelector = function (sel) { return querySelectorAll(this, sel)[0] || null; };
Element.prototype.getBoundingClientRect = function () {
  flushLayout();
  var b = this._box || { x: 0, y: 0, w: 0, h: 0 };
  var sy = this._fixed ? 0 : scrollY;
  return { x: b.x, y: b.y - sy, left: b.x, top: b.y - sy, right: b.x + b.w, bottom: b.y - sy + b.h, width: b.w, height: b.h };
};
['offsetWidth', 'clientWidth', 'scrollWidth'].forEach(function (k) { Object.defineProperty(Element.prototype, k, { get: function () { flushLayout(); return Math.round(this._box ? this._box.w : 0); } }); });
['offsetHeight', 'clientHeight', 'scrollHeight'].forEach(function (k) { Object.defineProperty(Element.prototype, k, { get: function () { flushLayout(); return Math.round(this._box ? this._box.h : 0); } }); });
Object.defineProperty(Element.prototype, 'offsetLeft', { get: function () { flushLayout(); return Math.round(this._box ? this._box.x : 0); } });
Object.defineProperty(Element.prototype, 'offsetTop', { get: function () { flushLayout(); return Math.round(this._box ? this._box.y : 0); } });
Element.prototype.focus = function () {};
Element.prototype.blur = function () {};
Element.prototype.click = function () { this.dispatchEvent(new Event('click', { bubbles: true, cancelable: true })); };
Element.prototype.cloneNode = function () { var e = document.createElement(this.localName); for (var k in this.attributes) e.setAttribute(k, this.attributes[k]); return e; };
G.Element = G.HTMLElement = Element;
['HTMLDivElement', 'HTMLAnchorElement', 'HTMLBodyElement', 'HTMLHeadElement', 'HTMLHtmlElement', 'HTMLScriptElement', 'HTMLIFrameElement', 'HTMLSpanElement'].forEach(function (n) { G[n] = Element; });

function walk(n, f) { for (var i = 0; i < n.childNodes.length; i++) { f(n.childNodes[i]); walk(n.childNodes[i], f); } }
function matches(n, sel) {
  if (n.nodeType !== 1) return false;
  var m = /^([a-zA-Z0-9]*)(?:#([\w-]+))?(?:\.([\w-]+))?$/.exec(sel.trim());
  if (!m) return false;
  if (m[1] && n.tagName !== m[1].toUpperCase()) return false;
  if (m[2] && n.id !== m[2]) return false;
  if (m[3] && !n.classList.contains(m[3])) return false;
  return true;
}
function querySelectorAll(root, sel) {
  var out = [];
  var parts = String(sel).split(',');
  walk(root, function (n) { for (var i = 0; i < parts.length; i++) if (matches(n, parts[i])) { out.push(n); return; } });
  return out;
}

// ---- anchors
function Anchor() { Element.call(this, 'a'); }
Anchor.prototype = Object.create(Element.prototype);
Object.defineProperty(Anchor.prototype, 'href', { get: function () { return resolveURL(this.attributes.href || ''); }, set: function (v) { this.attributes.href = String(v); } });
