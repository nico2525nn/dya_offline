// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ XMLHttpRequest
// Stored files (https://dya.jp/d11/...) come from app storage; other dya.jp URLs answer an empty
// 204 like the WebView's interceptor; the online hosts (NetPolicy.java, given by Boot) go to the
// network, where Java checks them again; anything else fails as the page's CSP makes it fail.
var xhrs = {}, xhrSeq = 1;
var ONLINE_HOSTS = {};
BOOT.onlineHosts.forEach(function (h) { ONLINE_HOSTS[h] = true; });
function requestKind(abs) {
  var p = URLParts(abs);
  if (p.protocol !== 'https:' && p.protocol !== 'http:') return abs.indexOf('blob:') === 0 ? 'blob' : abs.indexOf('data:') === 0 ? 'data' : 'fail';
  if (p.hostname === 'dya.jp') return p.protocol === 'https:' ? (localPath(abs) !== null ? 'file' : 'blocked') : 'fail';
  if (ONLINE_HOSTS[p.hostname] === true && p.protocol === 'https:') return 'net';
  return 'fail';
}
function XMLHttpRequest() {
  this.readyState = 0;
  this.status = 0;
  this.statusText = '';
  this.responseType = '';
  this.response = null;
  this.responseURL = '';
  this.timeout = 0;
  this.withCredentials = false;
  this.upload = new EventTarget();
  this._headers = [];
  this._respHeaders = '';
  this._id = 0;
  this._gen = 0;
}
XMLHttpRequest.prototype = Object.create(EventTarget.prototype);
XMLHttpRequest.prototype.constructor = XMLHttpRequest;
XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1; XMLHttpRequest.HEADERS_RECEIVED = 2; XMLHttpRequest.LOADING = 3; XMLHttpRequest.DONE = 4;
Object.defineProperty(XMLHttpRequest.prototype, 'responseText', { get: function () {
  if (this.responseType !== '' && this.responseType !== 'text') throw domError('InvalidStateError', 'responseText: the response is not text');
  return this._text || '';
} });
Object.defineProperty(XMLHttpRequest.prototype, 'responseXML', { get: function () { return null; } });
// What is under way for this object ends here: its answer is dropped (open, abort, timeout).
XMLHttpRequest.prototype._drop = function () {
  this._gen++;
  if (this._id) { delete xhrs[this._id]; this._id = 0; }
};
XMLHttpRequest.prototype.open = function (method, url, async) {
  this._drop();
  this._method = String(method).toUpperCase();
  this._url = resolveURL(url);
  this._async = async !== false;
  this._headers = [];        // [name, value]
  this._sent = false;
  this.readyState = 1;
  this.status = 0;
  this.response = null;
  this._text = '';
  this._fire('readystatechange');
};
// Headers only the browser sets: a page's attempt is ignored, as browsers do (Fetch standard, plus
// User-Agent, which Chrome does not let pages set).
var FORBIDDEN_HEADER = /^(?:accept-charset|accept-encoding|access-control-request-(?:headers|method|private-network)|connection|content-length|cookie2?|date|dnt|expect|host|keep-alive|origin|referer|set-cookie|te|trailer|transfer-encoding|upgrade|user-agent|via|proxy-.*|sec-.*)$/;
function domError(name, message) { var e = new Error(message); e.name = name; return e; }
XMLHttpRequest.prototype.setRequestHeader = function (k, v) {
  if (this.readyState !== 1 || this._sent) throw domError('InvalidStateError', 'setRequestHeader: the request is not open');
  k = String(k);
  v = String(v).replace(/^[\t\n\r ]+|[\t\n\r ]+$/g, '');
  // a line break inside would add headers of its own (they travel to Java one per line)
  if (!/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/.test(k) || /[\0\r\n]/.test(v)) throw domError('SyntaxError', 'setRequestHeader: not a valid header');
  if (/[^\0-\xff]/.test(v)) throw new TypeError('setRequestHeader: the value has characters above U+00FF');
  if (FORBIDDEN_HEADER.test(k.toLowerCase())) return;
  for (var i = 0; i < this._headers.length; i++) {
    if (this._headers[i][0].toLowerCase() === k.toLowerCase()) { this._headers[i][1] += ', ' + v; return; }
  }
  this._headers.push([k, v]);
};
XMLHttpRequest.prototype.overrideMimeType = function (m) { this._mime = m; };
XMLHttpRequest.prototype.getResponseHeader = function (k) {
  k = String(k).toLowerCase();
  var lines = this._respHeaders.split('\r\n');
  for (var i = 0; i < lines.length; i++) { var j = lines[i].indexOf(':'); if (j > 0 && lines[i].slice(0, j).trim().toLowerCase() === k) return lines[i].slice(j + 1).trim(); }
  return null;
};
XMLHttpRequest.prototype.getAllResponseHeaders = function () { return this._respHeaders; };
XMLHttpRequest.prototype._fire = function (type, extra) {
  var ev = new Event(type);
  if (extra) for (var k in extra) ev[k] = extra[k];
  this.dispatchEvent(ev);
};
XMLHttpRequest.prototype._end = function (type) {   // abort, error, timeout
  var gen = this._gen;
  this.readyState = 4;
  this.status = 0;
  this._fire('readystatechange');
  if (this._gen === gen) this._fire(type);
  if (this._gen === gen) this._fire('loadend');
};
XMLHttpRequest.prototype.abort = function () {
  var active = this._sent && this.readyState > 0 && this.readyState < 4;
  this._drop();
  if (active) this._end('abort');
  if (this.readyState === 4) this.readyState = 0;
};
XMLHttpRequest.prototype.send = function (body) {
  var self = this;
  if (this.readyState !== 1 || this._sent) throw domError('InvalidStateError', 'send: the request is not open');
  this._sent = true;
  var kind = requestKind(this._url), gen = this._gen;
  function later(fn) { setTimeoutInternal(function () { if (self._gen === gen) fn(); }); }
  this._fire('loadstart', { loaded: 0, total: 0, lengthComputable: false });
  if (this._gen !== gen) return;   // opened again or aborted by a loadstart handler
  if (kind === 'fail') { later(function () { self._end('error'); }); return; }
  if (kind === 'blocked') { later(function () { self._done(204, 'Access-Control-Allow-Origin: https://dya.jp\r\nCache-Control: no-store\r\nContent-Type: text/plain', new ArrayBuffer(0)); }); return; }
  if (kind === 'blob' || kind === 'data') {
    var bytes = kind === 'blob' ? (blobStore[this._url] ? blobStore[this._url]._bytes : null) : dataURLBytes(this._url);
    later(function () {
      if (!bytes) { self._end('error'); return; }
      self._done(200, 'Content-Type: ' + (kind === 'blob' ? blobStore[self._url].type : 'text/plain'), bytes.slice().buffer);
    });
    return;
  }
  var id = this._id = xhrSeq++;
  xhrs[id] = this;
  if (kind === 'file') {
    H.readFileAsync(id, localPath(this._url));
  } else {
    var data = null, type = null, headers = this._headers.slice();
    if (body !== undefined && body !== null && this._method !== 'GET' && this._method !== 'HEAD') {
      if (body instanceof FormData) {
        var boundary = '----WebKitFormBoundary' + Math.random().toString(36).slice(2, 18);
        var s = '';
        // names are escaped and line breaks normalized like browsers do (HTML, multipart/form-data)
        var esc = function (n) { return crlf(n).replace(/\r\n/g, '%0D%0A').replace(/"/g, '%22'); };
        var crlf = function (t) { return String(t).replace(/\r\n|\r|\n/g, '\r\n'); };
        body._l.forEach(function (p) { s += '--' + boundary + '\r\nContent-Disposition: form-data; name="' + esc(p[0]) + '"\r\n\r\n' + crlf(p[1]) + '\r\n'; });
        s += '--' + boundary + '--\r\n';
        data = H.utf8Encode(s);
        type = 'multipart/form-data; boundary=' + boundary;
      } else if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) {
        data = toBytes(body);
      } else if (body instanceof Blob) {
        data = body._bytes;
      } else if (body instanceof URLSearchParams) {
        data = H.utf8Encode(body.toString());
        type = 'application/x-www-form-urlencoded;charset=UTF-8';
      } else {
        data = H.utf8Encode(String(body));
        type = 'text/plain;charset=UTF-8';
      }
    }
    if (type && !headers.some(function (h) { return h[0].toLowerCase() === 'content-type'; })) headers.push(['Content-Type', type]);
    try {
      H.http(id, this._method, this._url, headers.map(function (h) { return h[0] + ': ' + h[1]; }).join('\n'), data, !!this.withCredentials);
    } catch (e) { this._drop(); throw e; }   // no memory for the body
  }
  if (this.timeout > 0) {
    var to = this.timeout;
    G.setTimeout(function () { if (self._id === id) { self._drop(); self._end('timeout'); } }, to);
  }
};
XMLHttpRequest.prototype._done = function (status, headers, body) {
  var gen = this._gen;   // a handler may abort or open again: the rest is dropped then
  this.status = status;
  this.statusText = status === 200 ? 'OK' : status === 204 ? 'No Content' : status === 404 ? 'Not Found' : '';
  this.responseURL = this._url;
  this._respHeaders = headers || '';
  this.readyState = 2;
  this._fire('readystatechange');
  if (this._gen !== gen) return;
  this.readyState = 3;
  this._fire('readystatechange');
  if (this._gen !== gen) return;
  var n = body ? body.byteLength : 0;
  this._fire('progress', { loaded: n, total: n, lengthComputable: true });
  if (this._gen !== gen) return;
  var rt = this.responseType;
  if (rt === 'arraybuffer') this.response = body || new ArrayBuffer(0);
  else if (rt === 'blob') this.response = new Blob([body || new ArrayBuffer(0)], { type: this.getResponseHeader('content-type') || '' });
  else {
    var text = body ? H.utf8Decode(body) : '';
    if (text.charCodeAt(0) === 0xFEFF) text = text.slice(1);
    this._text = text;
    if (rt === 'json') { try { this.response = JSON.parse(text); } catch (e) { this.response = null; } }
    else this.response = text;
  }
  this.readyState = 4;
  this._fire('readystatechange');
  if (this._gen === gen) this._fire('load', { loaded: n, total: n, lengthComputable: true });
  if (this._gen === gen) this._fire('loadend', { loaded: n, total: n, lengthComputable: true });
};
function onHttp(id, status, headers, body) {
  var x = xhrs[id];
  if (!x) return;
  delete xhrs[id];
  x._id = 0;
  if (status <= 0) x._end('error'); else x._done(status, headers, body);
}
G.XMLHttpRequest = XMLHttpRequest;
// The game aborts its database requests with an AbortController timeout; without these the
// call throws and a logged-in match never records its result.
function AbortSignal() { EventTarget.call(this); this.aborted = false; this.reason = undefined; this.onabort = null; }
AbortSignal.prototype = Object.create(EventTarget.prototype);
AbortSignal.prototype.throwIfAborted = function () { if (this.aborted) throw this.reason; };
function AbortController() { this.signal = new AbortSignal(); }
AbortController.prototype.abort = function (reason) {
  var s = this.signal;
  if (s.aborted) return;
  s.aborted = true;
  if (reason !== undefined) s.reason = reason;
  else { s.reason = new Error('AbortError'); s.reason.name = 'AbortError'; }
  var ev = new Event('abort');
  s.dispatchEvent(ev);   // invoke() calls onabort
};
G.AbortController = AbortController;
G.AbortSignal = AbortSignal;
G.fetch = function (input, init) {
  return new Promise(function (resolve, reject) {
    var signal = init && init.signal;
    if (signal && signal.aborted) { reject(signal.reason); return; }
    var x = new XMLHttpRequest();
    x.open((init && init.method) || 'GET', typeof input === 'string' ? input : input.url, true);
    if (init && init.headers) {
      var hs = init.headers;
      if (typeof hs.forEach === 'function') hs.forEach(function (v, k) { x.setRequestHeader(k, v); });
      else if (Array.isArray(hs)) hs.forEach(function (h) { x.setRequestHeader(h[0], h[1]); });
      else for (var k in hs) x.setRequestHeader(k, hs[k]);
    }
    if (init && init.credentials === 'include') x.withCredentials = true;
    var onAbort = null;
    if (signal) { onAbort = function () { x.abort(); reject(signal.reason); }; signal.addEventListener('abort', onAbort); }
    x.responseType = 'arraybuffer';
    x.onload = function () {
      if (signal && onAbort) signal.removeEventListener('abort', onAbort);
      var buf = x.response;
      resolve({ ok: x.status >= 200 && x.status < 300, status: x.status, url: x.responseURL,
                arrayBuffer: function () { return Promise.resolve(buf); },
                text: function () { return Promise.resolve(H.utf8Decode(buf)); },
                json: function () { return Promise.resolve(JSON.parse(H.utf8Decode(buf))); },
                blob: function () { return Promise.resolve(new Blob([buf])); } });
    };
    x.onerror = function () { if (signal && onAbort) signal.removeEventListener('abort', onAbort); reject(new TypeError('Failed to fetch')); };
    x.send(init && init.body);
  });
};
