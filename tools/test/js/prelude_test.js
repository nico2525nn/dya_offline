// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the prelude (the native runtime's browser environment) in Node on a fake __host.
'use strict';
const assert = require('assert');
const vm = require('vm');
const { execFileSync } = require('child_process');
const path = require('path');

const source = execFileSync(path.join(__dirname, '../../prelude.sh'), { encoding: 'utf8' });

function page(boot) {
  const calls = [];
  let now = 0;
  const host = new Proxy({
    log() {}, now: () => now, wallNow: () => 1e12 + now,
    utf8Encode: (s) => ctx.eval('Uint8Array').from(Buffer.from(s, 'utf8')),
    utf8Decode: (b) => Buffer.from(b).toString('utf8'),
    canvasCreate: () => 1, readText: () => null, WebGLRenderingContext: function () {}, CanvasRenderingContext2D: function () {},
    http: (id, method, url, headers, body, credentials) => { calls.push({ id, method, url, headers: headers.split('\n').filter(Boolean), body: body && Buffer.from(body).toString('utf8'), credentials }); },
  }, { get: (t, k) => t[k] || ((...a) => { calls.push({ fn: k, a }); }) });
  const ctx = vm.createContext({ __host: host, __boot: JSON.stringify(Object.assign({
    dpr: 2, width: 400, height: 800, userAgent: 'Mozilla/5.0 test', language: 'ja', online: true, debug: false,
    onlineHosts: ['db.dya.jp', 'sv2.splaxserver.net', 'play.splax.net'], socketHost: 'sv2.splaxserver.net', cookies: '{}' }, boot)) });
  ctx.eval = (c) => vm.runInContext(c, ctx);
  vm.runInContext(source, ctx, { filename: 'prelude.js' });
  return { ctx, calls, run: (c) => ctx.eval(c), tick: (ms) => { now += ms; return ctx.__rt.timers(); }, http: () => calls.filter((c) => c.method) };
}
function throws(p, code, name) {
  assert.strictEqual(p.run(`(function(){try{${code}}catch(e){return e.name}return 'nothing'})()`), name, code);
}
const tests = {
  'a header cannot carry another header'() {
    const p = page();
    p.run("var x=new XMLHttpRequest();x.open('POST','https://db.dya.jp/a')");
    for (const v of ['a\\nX-Evil: 1', 'a\\r\\nX-Evil: 1', 'a\\rb', 'a\\0b']) throws(p, `x.setRequestHeader('X-A','${v}')`, 'SyntaxError');
    for (const k of ['X A', 'X:A', 'X\\nA', '']) throws(p, `x.setRequestHeader('${k}','1')`, 'SyntaxError');
    throws(p, "x.setRequestHeader('X-A','野球')", 'TypeError');
    p.run("x.setRequestHeader('X-A','  ok \\n');x.setRequestHeader('x-a','2');x.send('b')");
    assert.deepStrictEqual(p.http()[0].headers, ['X-A: ok, 2', 'Content-Type: text/plain;charset=UTF-8']);
  },
  'headers only the browser sets are ignored'() {
    const p = page();
    p.run(`var x=new XMLHttpRequest();x.open('GET','https://db.dya.jp/a');
      ['Cookie','Host','Origin','Referer','User-Agent','Content-Length','Sec-Fetch-Site','Proxy-Authorization','Connection'].forEach(function(k){x.setRequestHeader(k,'evil')});x.send()`);
    assert.deepStrictEqual(p.http()[0].headers, []);
  },
  'credentials are not a header'() {
    const p = page();
    p.run("var x=new XMLHttpRequest();x.open('GET','https://db.dya.jp/a');x.setRequestHeader('X-Dya-Credentials','1');x.send();");
    p.run("var y=new XMLHttpRequest();y.open('GET','https://db.dya.jp/a');y.withCredentials=true;y.send();");
    assert.deepStrictEqual(p.http().map((c) => c.credentials), [false, true]);
  },
  'request state'() {
    const p = page();
    p.run('var x=new XMLHttpRequest()');
    throws(p, "x.setRequestHeader('A','1')", 'InvalidStateError');
    throws(p, 'x.send()', 'InvalidStateError');
    p.run("x.open('GET','https://db.dya.jp/a');x.send()");
    throws(p, 'x.send()', 'InvalidStateError');
    throws(p, "x.setRequestHeader('A','1')", 'InvalidStateError');
    p.run("x.open('GET','https://db.dya.jp/b');x.setRequestHeader('A','1');x.send()");
    assert.strictEqual(p.http().length, 2);
  },
  'form data names are escaped'() {
    const p = page();
    p.run(`var f=new FormData();f.append('a"\\r\\nX-Evil: 1\\r\\n\\r\\n','1\\n2');var x=new XMLHttpRequest();x.open('POST','https://db.dya.jp/a');x.send(f)`);
    const c = p.http()[0], b = /boundary=(.*)$/.exec(c.headers[0])[1];
    assert.strictEqual(c.body, `--${b}\r\nContent-Disposition: form-data; name="a%22%0D%0AX-Evil: 1%0D%0A%0D%0A"\r\n\r\n1\r\n2\r\n--${b}--\r\n`);
  },
  'only the online hosts are reached'() {
    const p = page();
    const urls = ['https://evil.example/', 'http://db.dya.jp/', 'https://dya.jp/cgi/log', 'https://db.dya.jp@evil.example/', 'https://constructor/', 'https://__proto__/'];
    p.run(`var err=0,load=[];${JSON.stringify(urls)}.forEach(function(u){var x=new XMLHttpRequest();x.open('GET',u);x.onerror=function(){err++};x.onload=function(){load.push(x.status)};x.send()})`);
    p.tick(10);
    assert.strictEqual(p.http().length, 0);
    assert.strictEqual(p.run('err'), 5);
    assert.strictEqual(p.run('load.join()'), '204');
  },
  'a malformed path is no file'() {
    const p = page();
    p.run("var st=null,x=new XMLHttpRequest();x.open('GET','https://dya.jp/d11/%E0%A4%A');x.onload=function(){st=x.status};x.send()");
    p.tick(10);
    assert.strictEqual(p.run('st'), 204);
  },
  'fetch: headers, credentials, abort'() {
    const p = page();
    p.run(`var out=[];var ac=new AbortController();ac.signal.onabort=function(){out.push('onabort')};
      fetch('https://db.dya.jp/a',{method:'POST',headers:{'X-A':'1'},credentials:'include',body:'b',signal:ac.signal}).catch(function(e){out.push(e.name)});
      ac.abort();ac.abort();`);
    const c = p.http()[0];
    assert.deepStrictEqual(c.headers, ['X-A: 1', 'Content-Type: text/plain;charset=UTF-8']);
    assert.strictEqual(c.credentials, true);
    return Promise.resolve().then(() => new Promise((r) => setImmediate(r))).then(() => {
      assert.strictEqual(p.run('out.join()'), 'onabort,AbortError');
      p.ctx.__rt.onHttp(c.id, 200, '', null);   // the late answer changes nothing
      assert.strictEqual(p.run('out.length'), 2);
    });
  },
  'only the game server gets a WebSocket'() {
    const p = page();
    p.run("var code=0,w=new WebSocket('wss://db.dya.jp/');w.onclose=function(e){code=e.code};var g=new WebSocket('wss://sv2.splaxserver.net/x')");
    p.tick(10);
    assert.strictEqual(p.run('code'), 1006);
    assert.deepStrictEqual(p.calls.filter((c) => c.fn === 'wsOpen').map((c) => c.a[1]), ['wss://sv2.splaxserver.net/x']);
  },
  'cookies: loaded, and a damaged jar is reported'() {
    assert.strictEqual(page({ cookies: '{"a":{"v":"1","e":0}}' }).run('document.cookie'), 'a=1');
    const p = page({ cookies: '{broken' });
    assert.strictEqual(p.run('document.cookie'), '');
    assert.strictEqual(p.ctx.__rt.errors.length, 1);
  },
  'touches keep their order and positions'() {
    const p = page();
    p.run("document._body=document.createElement('body');document.appendChild(document._body);var ev=[];['touchstart','touchmove','touchend'].forEach(function(t){document.addEventListener(t,function(e){ev.push(t+e.changedTouches[0].clientX)})})");
    p.ctx.__rt.touch(0, [7, 10, 20], 7); p.ctx.__rt.touch(1, [7, 15, 20], -1); p.ctx.__rt.touch(2, [7, 16, 20], 7);
    assert.strictEqual(p.run('ev.join()'), 'touchstart10,touchmove15,touchend16');
    assert.strictEqual(p.ctx.__rt.errors.length, 0);
  },
};
(async () => {
  for (const [name, fn] of Object.entries(tests)) {
    try { await fn(); } catch (e) { console.error(`FAIL prelude: ${name}\n${e.stack}`); process.exitCode = 1; }
  }
  if (!process.exitCode) console.log(`prelude_test ok (${Object.keys(tests).length})`);
})();
