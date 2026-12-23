// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the prelude (the native runtime's browser environment) in Node on a fake __host.
'use strict';
const assert = require('assert');
const vm = require('vm');
const { execFileSync } = require('child_process');
const fs = require('fs');
const path = require('path');

const source = execFileSync(path.join(__dirname, '../../prelude.sh'), { encoding: 'utf8' });

function page(boot, hostToo) {
  const calls = [];
  let now = 0;
  const host = new Proxy({
    log() {}, viewport: () => '400,800', now: () => now, wallNow: () => 1e12 + now,
    utf8Encode: (s) => ctx.eval('Uint8Array').from(Buffer.from(s, 'utf8')),
    utf8Decode: (b) => Buffer.from(b).toString('utf8'),
    canvasCreate: () => 1, readText: () => null, WebGLRenderingContext: function () {}, CanvasRenderingContext2D: function () {},
    request: (id, method, url, headers, body, credentials) => { calls.push({ id, method, url, headers: headers.split('\n').filter(Boolean), body: body && Buffer.from(body).toString('utf8'), credentials }); },
    ...hostToo,
  }, { get: (t, k) => t[k] || ((...a) => { calls.push({ fn: k, a }); }) });
  const ctx = vm.createContext({ __host: host, __boot: JSON.stringify(Object.assign({
    dpr: 2, userAgent: 'Mozilla/5.0 test', language: 'ja', online: true, debug: false, cookies: '{}' }, boot)) });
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
  'every http(s) request goes to Java, which decides'() {
    const p = page();
    const urls = ['https://evil.example/', 'http://db.dya.jp/', 'https://dya.jp/cgi/log', 'https://dya.jp/d11/a.glb', 'HTTPS://db.dya.jp/x'];
    p.run(`var err=0,load=[];${JSON.stringify(urls.concat('ftp://db.dya.jp/', 'file:///etc/passwd'))}.forEach(function(u){var x=new XMLHttpRequest();x.open('GET',u);x.onerror=function(){err++};x.onload=function(){load.push(x.status)};x.send()})`);
    p.tick(10);
    assert.deepStrictEqual(p.http().map((c) => c.url), urls);
    assert.strictEqual(p.run('err'), 2);   // no http(s): Java is not asked
    p.http().forEach((c, i) => p.ctx.__rt.onHttp(c.id, [0, 0, 204, 200, 200][i], '', p.run('new ArrayBuffer(0)')));
    assert.strictEqual(p.run('err'), 4);
    assert.strictEqual(p.run('load.join()'), '204,200,200');
  },
  'the cursor is drawn ahead, the game keeps its position'() {
    const ahead = [];
    const p = page({}, { fingerAhead: (x, y) => { ahead.push([x, y]); return p.ctx.eval('[8, -20]'); } });
    p.run(`document._body=document.createElement('body');document.appendChild(document._body);
      var run_mode=10,dmd=1,lt=.5,ltl=1.25,qwx=0,bat_x=100,bat_y=200,bat_stx=-1,bat_sty=-1,str_y1=185;
      function bat_area(){if(bat_y<str_y1)bat_y=str_y1}
      function told(e){bat_stx=(e.touches[0].pageX/lt|0)/ltl;bat_sty=(e.touches[0].pageY/lt|0)/ltl}
      document.addEventListener('touchstart',told);document.addEventListener('touchmove',told);
      var seen=[];function draw(){__cursor(true);seen.push([bat_x,bat_y]);__cursor(false);seen.push([bat_x,bat_y])}`);
    const seen = () => { p.run('seen=[];draw()'); return JSON.parse(p.run('JSON.stringify(seen)')); };
    assert.deepStrictEqual(seen(), [[100, 200], [100, 200]]);   // no finger
    p.ctx.__rt.touch(0, [3, 10.3, 20.7], 3);
    p.ctx.__rt.touch(1, [3, 11.3, 21.7], -1);
    assert.deepStrictEqual(seen(), [[106.4, 185], [100, 200]]);   // half of (8, -20) / .5 / 1.25, inside the zone
    assert.deepStrictEqual(ahead, [[11.3, 21.7]]);
    p.run('bat_x=-1');
    assert.deepStrictEqual(seen(), [[-1, 200], [-1, 200]]);   // hidden between pitches, the finger still down
    p.run('bat_x=100;bat_stx=0');
    assert.deepStrictEqual(seen(), [[100, 200], [100, 200]]);   // the game follows something else
    p.ctx.__rt.touch(1, [3, 11.3, 21.7], -1);
    p.run("requestAnimationFrame(function(){__cursor(true);throw new Error('drawing failed')})");
    p.ctx.__rt.frame(0);
    assert.deepStrictEqual(p.run('[bat_x,bat_y].join()'), '100,200');
    p.ctx.__rt.touch(2, [3, 11.3, 21.7], 3);
    assert.deepStrictEqual(seen(), [[100, 200], [100, 200]]);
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
  'a WebSocket Java refuses closes'() {
    const p = page();
    p.run("var ev=[],w=new WebSocket('wss://db.dya.jp/');w.onerror=function(){ev.push('error')};w.onclose=function(e){ev.push(e.code+':'+w.readyState)}");
    const [open] = p.calls.filter((c) => c.fn === 'wsOpen');
    assert.strictEqual(open.a[1], 'wss://db.dya.jp/');
    p.ctx.__rt.onWs(open.a[0], 2, ''); p.ctx.__rt.onWs(open.a[0], 3, '1006 ');
    assert.strictEqual(p.run('ev.join()'), 'error,1006:3');
  },
  'WebSocket: states, messages, close'() {
    const p = page();
    p.run("var ev=[],w=new WebSocket('wss://sv2.splaxserver.net/x');['open','message','error','close'].forEach(function(t){w.addEventListener(t,function(e){ev.push(t+(e.data||e.code||'')+w.readyState)})})");
    const on = (type, data) => p.ctx.__rt.onWs(p.calls.find((c) => c.fn === 'wsOpen').a[0], type, data), sent = (fn) => p.calls.filter((c) => c.fn === fn).length;
    throws(p, "w.send('x')", 'Error');
    on(0, ''); on(1, 'hi'); p.run("w.send('a')");
    assert.strictEqual(sent('wsSend'), 1);
    p.run('w.close();w.close()');
    assert.strictEqual(sent('wsClose'), 1);
    p.run("w.send('b')"); on(1, 'late');
    assert.strictEqual(sent('wsSend'), 1);
    on(3, '1000 bye'); on(1, 'later');
    assert.strictEqual(p.run('ev.join()'), 'open1,messagehi1,close10003');
  },
  'WebSocket closed while connecting never opens'() {
    const p = page();
    p.run("var ev=[],w=new WebSocket('wss://sv2.splaxserver.net/x');w.onopen=w.onmessage=w.onclose=function(e){ev.push(e.type+w.readyState)};w.close()");
    const id = p.calls.find((c) => c.fn === 'wsOpen').a[0];
    p.ctx.__rt.onWs(id, 0, ''); p.ctx.__rt.onWs(id, 1, 'x');
    assert.strictEqual(p.run('w.readyState'), 2);
    p.ctx.__rt.onWs(id, 3, '1006 ');
    assert.strictEqual(p.run('ev.join()'), 'close3');
  },
  'XHR opened again or aborted: the old answer is dropped'() {
    const p = page(), bytes = (s) => p.ctx.eval('Uint8Array').from(Buffer.from(s)).buffer;
    p.run("var ev=[],x=new XMLHttpRequest();['load','error','abort','timeout','loadend'].forEach(function(t){x.addEventListener(t,function(){ev.push(t+x.responseText)})});x.open('GET','https://db.dya.jp/a');x.send();x.open('GET','https://db.dya.jp/b');x.send()");
    const [a, b] = p.http().map((c) => c.id);
    p.ctx.__rt.onHttp(a, 200, '', bytes('A'));
    assert.strictEqual(p.run('ev.length'), 0);
    p.ctx.__rt.onHttp(b, 200, '', bytes('B'));
    assert.strictEqual(p.run('ev.join()+x.readyState'), 'loadB,loadendB4');
    // aborted: abort and loadend, then nothing, also for an address that is refused
    for (const url of ['https://db.dya.jp/c', 'https://evil.example/', 'https://dya.jp/cgi/log']) {
      p.run(`ev=[];x.open('GET','${url}');x.send();x.abort()`);
      const c = p.http().pop();
      p.ctx.__rt.onHttp(c.id, 200, '', bytes('C')); p.tick(10);
      assert.strictEqual(p.run('ev.join()+x.readyState'), 'abort,loadend0', url);
    }
    // from inside a handler
    p.run("ev=[];x.onreadystatechange=function(){if(x.readyState===2){x.onreadystatechange=null;x.abort()}};x.open('GET','https://db.dya.jp/d');x.send()");
    p.ctx.__rt.onHttp(p.http().pop().id, 200, '', bytes('D'));
    assert.strictEqual(p.run('ev.join()+x.readyState'), 'abort,loadend0');
    p.run("ev=[];x.timeout=50;x.open('GET','https://db.dya.jp/e');x.send()");
    p.tick(60); p.ctx.__rt.onHttp(p.http().pop().id, 200, '', bytes('E'));
    assert.strictEqual(p.run('ev.join()'), 'timeout,loadend');
  },
  'dya.js: the edits around the cursor match, and a changed script stays as it is'() {
    const load = (script) => {
      const ran = [];
      const p = page({}, { readText: (f) => (f === 'm.html' ? '<html><head><script src="dya.js"></script></head><body></body></html>' : script),
        storedPath: (u) => u.replace('https://dya.jp/d11/', ''), eval: (code) => { ran.push(code); } });
      p.ctx.__rt.start();
      return ran[0];
    };
    assert.strictEqual(load('var a;'), 'var a;');
    const original = path.join(__dirname, '../../../src/original/dya.js');
    if (!fs.existsSync(original)) return;   // tools/mirror.sh
    const code = load(fs.readFileSync(original, 'utf8'));
    assert.strictEqual(code.split('__cursor(true)').length + code.split('__cursor(false)').length, 6);
    new vm.Script(code);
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
