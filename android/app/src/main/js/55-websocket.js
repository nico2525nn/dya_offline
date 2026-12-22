// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ WebSocket
var sockets = {}, wsSeq = 1;
function WebSocket(url) {
  var abs = String(url);
  this.url = abs;
  this.readyState = 0;
  this.protocol = '';
  this.extensions = '';
  this.binaryType = 'blob';
  this.bufferedAmount = 0;
  var p = URLParts(abs);
  this._id = wsSeq++;
  sockets[this._id] = this;
  if (p.protocol !== 'wss:' || p.hostname !== BOOT.socketHost) {
    var self = this;
    setTimeoutInternal(function () { self.readyState = 3; self.dispatchEvent(new Event('error')); var ev = new Event('close'); ev.code = 1006; ev.reason = ''; ev.wasClean = false; self.dispatchEvent(ev); delete sockets[self._id]; });
    return;
  }
  H.wsOpen(this._id, abs);
}
WebSocket.prototype = Object.create(EventTarget.prototype);
WebSocket.prototype.constructor = WebSocket;
WebSocket.CONNECTING = 0; WebSocket.OPEN = 1; WebSocket.CLOSING = 2; WebSocket.CLOSED = 3;
WebSocket.prototype.CONNECTING = 0; WebSocket.prototype.OPEN = 1; WebSocket.prototype.CLOSING = 2; WebSocket.prototype.CLOSED = 3;
WebSocket.prototype.send = function (d) {
  if (this.readyState === 0) throw new Error("Failed to execute 'send' on 'WebSocket': Still in CONNECTING state.");
  if (this.readyState !== 1) return;
  H.wsSend(this._id, String(d));
};
WebSocket.prototype.close = function () {
  if (this.readyState >= 2) return;
  this.readyState = 2;
  H.wsClose(this._id);
};
function onWs(id, type, data) {
  var s = sockets[id];
  if (!s) return;
  if (type < 2 && s.readyState >= 2) return;   // the page has closed it: only the end is told
  if (type === 0) { s.readyState = 1; s.dispatchEvent(new Event('open')); }
  else if (type === 1) { var ev = new Event('message'); ev.data = data; ev.origin = s.url.replace(/^(wss?:\/\/[^\/]+).*$/, '$1'); s.dispatchEvent(ev); }
  else if (type === 2) { s.dispatchEvent(new Event('error')); }
  else if (type === 3) {
    s.readyState = 3;
    delete sockets[id];
    var c = new Event('close');
    var i = data.indexOf(' ');
    c.code = parseInt(i < 0 ? data : data.slice(0, i), 10) || 1006;
    c.reason = i < 0 ? '' : data.slice(i + 1);
    c.wasClean = c.code === 1000;
    s.dispatchEvent(c);
  }
}
G.WebSocket = WebSocket;
