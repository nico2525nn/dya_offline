// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ Blob, FormData, TextDecoder
function toBytes(part) {
  if (part instanceof ArrayBuffer) return new Uint8Array(part);
  if (ArrayBuffer.isView(part)) return new Uint8Array(part.buffer, part.byteOffset, part.byteLength);
  if (part instanceof Blob) return part._bytes;
  return H.utf8Encode(String(part));
}
function Blob(parts, opts) {
  var chunks = (parts || []).map(toBytes), n = 0;
  chunks.forEach(function (c) { n += c.length; });
  var out = new Uint8Array(n), o = 0;
  chunks.forEach(function (c) { out.set(c, o); o += c.length; });
  this._bytes = out;
  this.size = n;
  this.type = opts && opts.type ? String(opts.type) : '';
}
Blob.prototype.arrayBuffer = function () { var b = this._bytes; return Promise.resolve(b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength)); };
Blob.prototype.text = function () { return Promise.resolve(H.utf8Decode(this._bytes)); };
Blob.prototype.slice = function (a, b, t) { var r = new Blob([], { type: t }); r._bytes = this._bytes.slice(a, b); r.size = r._bytes.length; return r; };
G.Blob = Blob;
G.File = function (parts, name, opts) { Blob.call(this, parts, opts); this.name = name; };
function FormData() { this._l = []; }
FormData.prototype.append = function (k, v) { this._l.push([String(k), v]); };
FormData.prototype.set = function (k, v) { this.delete(k); this.append(k, v); };
FormData.prototype.delete = function (k) { this._l = this._l.filter(function (p) { return p[0] !== k; }); };
FormData.prototype.get = function (k) { for (var i = 0; i < this._l.length; i++) if (this._l[i][0] === k) return this._l[i][1]; return null; };
FormData.prototype.has = function (k) { return this.get(k) !== null; };
G.FormData = FormData;
function TextDecoder(enc) { this.encoding = 'utf-8'; }
TextDecoder.prototype.decode = function (b) {
  if (b === undefined) return '';
  var s = H.utf8Decode(b);
  return s.charCodeAt(0) === 0xFEFF ? s.slice(1) : s;
};
G.TextDecoder = TextDecoder;
function TextEncoder() { this.encoding = 'utf-8'; }
TextEncoder.prototype.encode = function (s) { return H.utf8Encode(s === undefined ? '' : String(s)); };
G.TextEncoder = TextEncoder;
G.atob = function (s) {
  s = String(s).replace(/[\s=]+/g, '');
  var tbl = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', out = '', buf = 0, bits = 0;
  for (var i = 0; i < s.length; i++) {
    var v = tbl.indexOf(s.charAt(i));
    if (v < 0) throw new Error('InvalidCharacterError');
    buf = (buf << 6) | v; bits += 6;
    if (bits >= 8) { bits -= 8; out += String.fromCharCode((buf >> bits) & 255); }
  }
  return out;
};
G.btoa = function (s) {
  s = String(s);
  var tbl = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', out = '';
  for (var i = 0; i < s.length; i += 3) {
    var a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
    if (a > 255 || b > 255 || c > 255) throw new Error('InvalidCharacterError');
    var n = (a << 16) | ((b || 0) << 8) | (c || 0);
    out += tbl.charAt(n >> 18) + tbl.charAt((n >> 12) & 63) + (i + 1 < s.length ? tbl.charAt((n >> 6) & 63) : '=') + (i + 2 < s.length ? tbl.charAt(n & 63) : '=');
  }
  return out;
};
function dataURLBytes(u) {
  var i = u.indexOf(',');
  if (i < 0) return null;
  var meta = u.slice(5, i), data = u.slice(i + 1);
  if (/;base64$/i.test(meta)) {
    var bin = G.atob(data), out = new Uint8Array(bin.length);
    for (var j = 0; j < bin.length; j++) out[j] = bin.charCodeAt(j);
    return out;
  }
  return H.utf8Encode(decodeURIComponent(data));
}
