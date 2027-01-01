// RpgMV3DS boot script, linked into the runtime. Runs after browser.js.
// Starts the game. With RUN_CHECKS on, it first measures engine speed, compile times and the
// database's memory (milestone M1).
'use strict';

var RUN_CHECKS = false;
// Testing without a CIA (the game copied to the SD card): save the game canvas every 300 frames.
// On the console, the Screenshot button saves what the top screen shows instead.
if (RT.gameRoot.indexOf('sdmc:') === 0) RT.screenshotEvery = 300;

function fmt(ms) { return ms.toFixed(1) + ' ms'; }
function kb(n) { return Math.round(n / 1024) + ' KB'; }
function mem(label) {
    var m = RT.memory();
    console.log('  memory ' + label + ': JS ' + kb(m.jsMalloc) + ' (' + m.jsObjects + ' objects), heap used ' +
        kb(m.heapUsed) + ', app free ' + kb(m.appFree));
}

console.log('QuickJS-ng ' + RT.version);
RT.flush();
if (RUN_CHECKS) runChecks();
else if (RT.exists('sdmc:/rpgcia/rpgmv3ds/bench-js')) runChecks(true);   // engine speed only, for testing
if (RT.exists('sdmc:/rpgcia/rpgmv3ds/bench-calls')) {   // one steady loop, for sampling the native code
    (function () {
        function Base() { this.x = 0; this.y = 0; }
        Base.prototype.update = function () { this.x += 1; this.y = this.x & 7; };
        var o = new Base(), t0 = RT.now(), n = 0;
        console.log('bench-calls: start'); RT.flush();
        while (RT.now() - t0 < 40000) { for (var i = 0; i < 10000; i++) o.update(); n += 10000; }
        console.log('bench-calls: ' + n + ' calls in 40 s'); RT.flush();
    })();
}
if (RT.exists('sdmc:/rpgcia/rpgmv3ds/bench-canvas')) benchCanvas();   // drawing speed, for testing
loadAutoplay('sdmc:/rpgcia/rpgmv3ds/autoplay.txt');

// ---- Drawing speed: ns per pixel for the kinds of drawing games do ---------------------------
function benchCanvas() {
    function canvas(w, h) { var c = document.createElement('canvas'); c.width = w; c.height = h; return c; }
    var W = 816, H = 624, px = W * H;
    var dst = canvas(W, H), d = dst.getContext('2d');
    var opaque = canvas(W, H), o = opaque.getContext('2d');
    o.fillStyle = '#336699'; o.fillRect(0, 0, W, H);
    var half = canvas(W, H), hc = half.getContext('2d');
    hc.fillStyle = 'rgba(200,100,50,0.5)'; hc.fillRect(0, 0, W, H);
    var sparse = canvas(W, H), sc = sparse.getContext('2d');   // mostly transparent, like a window layer
    sc.fillStyle = 'rgba(0,0,0,0.75)'; sc.fillRect(150, 30, 500, 540);
    function run(name, fn) {
        d.globalAlpha = 1; d.globalCompositeOperation = 'source-over';
        d.fillStyle = '#000'; d.fillRect(0, 0, W, H);
        dst._surface.width;   // (keep the fill queue honest: next draw flushes it)
        var n = 4, t0 = RT.now();
        for (var i = 0; i < n; i++) fn();
        d.getImageData(0, 0, 1, 1);   // draws anything still queued
        var ms = (RT.now() - t0) / n;
        console.log('  ' + name + ': ' + ms.toFixed(1) + ' ms (' + (ms * 1e6 / px).toFixed(0) + ' ns/pixel)');
        RT.flush();
    }
    console.log('Drawing speed, ' + W + 'x' + H + ':');
    run('drawImage opaque', function () { d.drawImage(opaque, 0, 0); });
    run('drawImage half-transparent', function () { d.drawImage(half, 0, 0); });
    run('drawImage mostly transparent', function () { d.drawImage(sparse, 0, 0); });
    run('drawImage opaque, globalAlpha 0.75', function () { d.globalAlpha = 0.75; d.drawImage(opaque, 0, 0); });
    run('drawImage half, globalAlpha 0.75', function () { d.globalAlpha = 0.75; d.drawImage(half, 0, 0); });
    run('drawImage opaque, multiply', function () { d.globalCompositeOperation = 'multiply'; d.drawImage(opaque, 0, 0); });
    run('drawImage opaque, scaled 0.5', function () { d.drawImage(opaque, 0, 0, W / 2, H / 2); });
    run('fillRect opaque', function () { d.fillStyle = '#123456'; d.fillRect(0, 0, W, H); d.getImageData(0, 0, 1, 1); });
    run('fillRect half-transparent', function () { d.fillStyle = 'rgba(10,20,30,0.5)'; d.fillRect(0, 0, W, H); d.getImageData(0, 0, 1, 1); });
    run('fillRect difference white', function () { d.globalCompositeOperation = 'difference'; d.fillStyle = '#fff'; d.fillRect(0, 0, W, H); d.getImageData(0, 0, 1, 1); });
}
RT.startGame();

// ---- Autoplay, for testing without hands on the buttons --------------------------------------
// If autoplay.txt is on the SD card, its steps run in order, one per line:
//   <scene> <wait> <buttons> [hold]   when <scene> is up (or * for any), wait <wait> frames, then hold
//                                     <buttons> (A, B, X, Y, L, R, START, SELECT, UP, DOWN, LEFT, RIGHT,
//                                     joined with +, or - for none) for [hold] frames (default 4)
//   <scene> <wait> shot               the same, then save a screenshot
//   <scene> <wait> trace <n>          log the next n fillRect/drawImage calls (RT.traceCanvas)
//   <scene> <wait> profile <frames>   sample the JS for that many frames, then log where time went
//   <scene> <wait> eval <file>        run a script from sdmc:/rpgcia/rpgmv3ds/ in the game (for measuring)
//   # comment
function loadAutoplay(path) {
    if (!RT.exists(path)) return;
    var BITS = { A: 1, B: 2, SELECT: 4, START: 8, RIGHT: 16, LEFT: 32, UP: 64, DOWN: 128, R: 256, L: 512, X: 1024, Y: 2048 };
    var steps = [];
    RT.readText(path).split(/\r?\n/).forEach(function (line, n) {
        line = line.replace(/#.*/, '').trim();
        if (!line) return;
        var f = line.split(/\s+/);
        var st = { scene: f[0], wait: +f[1] || 0, bits: 0, shot: f[2] === 'shot', hold: +f[3] || 4, line: n + 1 };
        if (f[2] === 'trace' || f[2] === 'profile') { st.cmd = f[2]; st.arg = +f[3] || 100; }
        if (f[2] === 'eval') { st.cmd = 'eval'; st.file = f[3]; }
        else if (!st.shot && f[2] && f[2] !== '-')
            f[2].toUpperCase().split('+').forEach(function (b) {
                if (BITS[b] === undefined) console.log('autoplay line ' + (n + 1) + ': unknown button ' + b);
                else st.bits |= BITS[b];
            });
        steps.push(st);
    });
    console.log('Autoplay: ' + steps.length + ' steps from ' + path);
    var i = 0, phase = 0, count = 0;
    RT.autoInput = function (frame) {
        var st = steps[i];
        if (!st) return 0;
        if (phase === 0) {   // waiting for the scene
            var sc = window.SceneManager && SceneManager._scene;
            var name = sc && sc.constructor && sc.constructor.name;
            if (st.scene !== '*' && name !== st.scene) return 0;
            if (!SceneManager._sceneStarted) return 0;
            phase = 1; count = 0;
        }
        if (phase === 1) {   // waiting
            if (count++ < st.wait) return 0;
            phase = 2; count = 0;
            if (st.shot) { RT.shotWanted = true; console.log('autoplay ' + st.line + ': screenshot'); next(); return 0; }
            if (st.cmd === 'trace') { RT.traceCanvas(st.arg); next(); return 0; }
            if (st.cmd === 'eval') {
                var code = RT.readText('sdmc:/rpgcia/rpgmv3ds/' + st.file);
                if (code == null) console.log('autoplay ' + st.line + ': no file ' + st.file);
                else { try { (0, eval)(code); } catch (e) { console.log('autoplay ' + st.line + ': ' + st.file + ' threw ' + e + '\n' + (e && e.stack || '')); } }
                next(); return 0;
            }
            if (st.cmd === 'profile') {
                RT.profile(true);
                var stopAt = frame + st.arg;
                var prev = RT.onFrame;
                RT.onFrame = function (n) { if (prev) prev(n); if (n >= stopAt) { RT.profile(false); RT.onFrame = prev; } };
                next(); return 0;
            }
            console.log('autoplay ' + st.line + ': ' + (st.bits ? 'press' : 'release') + ' (frame ' + frame + ')');
        }
        if (count++ < st.hold) return st.bits;
        next();
        return 0;
    };
    function next() {
        i++; phase = 0;
        if (i === steps.length) console.log('Autoplay finished');
    }
}

function runChecks(speedOnly) {

// ---- 1. Engine speed --------------------------------------------------------------------------
// Small loops shaped like what MV does every frame: method calls through prototypes, plugin-style
// aliases (fn.apply(this, arguments)), arrays, strings, notetag regexes, JSON.
function bench(name, fn) {
    var t0 = RT.now();
    var r = fn();
    console.log('  bench ' + name + ': ' + fmt(RT.now() - t0) + (r !== undefined ? '  (' + r + ')' : ''));
    RT.flush();
}

console.log('Benchmarks:');
bench('fib(24) calls', function () {
    function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
    return fib(24);
});
bench('200k method calls', function () {
    function Base() { this.x = 0; this.y = 0; }
    Base.prototype.update = function () { this.x += 1; this.y = this.x & 7; };
    function Child() { Base.call(this); }
    Child.prototype = Object.create(Base.prototype);
    Child.prototype.constructor = Child;
    var o = new Child();
    for (var i = 0; i < 200000; i++) o.update();
    return o.x;
});
bench('100k aliased calls (.apply(this, arguments))', function () {
    function Sprite() { this.n = 0; }
    Sprite.prototype.update = function (a) { this.n += a; };
    var _update = Sprite.prototype.update;
    Sprite.prototype.update = function () { _update.apply(this, arguments); };
    var _update2 = Sprite.prototype.update;
    Sprite.prototype.update = function () { _update2.apply(this, arguments); };
    var s = new Sprite();
    for (var i = 0; i < 100000; i++) s.update(1);
    return s.n;
});
bench('property get/set via defineProperty getters (100k)', function () {
    function Battler() { this._hp = 100; }
    Object.defineProperty(Battler.prototype, 'hp', { get: function () { return this._hp; }, configurable: true });
    var b = new Battler(), t = 0;
    for (var i = 0; i < 100000; i++) t += b.hp;
    return t;
});
bench('array push/sort/filter (50k)', function () {
    var a = [];
    for (var i = 0; i < 50000; i++) a.push((i * 7919) % 50021);
    a.sort(function (x, y) { return x - y; });
    return a.filter(function (v) { return v & 1; }).length;
});
bench('string build + notetag regex (5k notes)', function () {
    var notes = [];
    for (var i = 0; i < 5000; i++) notes.push('<Price: ' + i + '>\n<Element: Fire>\nSome text ' + i);
    var re = /<Price:\s*(\d+)>/i, sum = 0;
    for (var j = 0; j < notes.length; j++) { var m = re.exec(notes[j]); if (m) sum += parseInt(m[1], 10); }
    return sum;
});
bench('JSON stringify + parse (~1 MB)', function () {
    var list = [];
    for (var i = 0; i < 8000; i++) list.push({ id: i, name: 'Item ' + i, note: '<x:' + i + '>', params: [1, 2, 3, 4, 5, 6, 7, 8] });
    var s = JSON.stringify(list);
    return JSON.parse(s).length + ' items, ' + kb(s.length);
});
bench('eval of small formulas (2k)', function () {
    var t = 0, a = { atk: 10 }, b = { def: 3 };
    for (var i = 0; i < 2000; i++) t += eval('a.atk * 4 - b.def * 2 + ' + (i & 3));
    return t;
});
mem('after benchmarks');

if (speedOnly) return;

// ---- 2. The game's scripts: compile time ------------------------------------------------------
var root = RT.gameRoot;
if (!RT.exists(root + 'index.html')) {
    console.log('No game in ' + root + ' (no index.html): skipping the game checks.');
} else {
    console.log('Game scripts (compile only, nothing runs yet):');
    var html = RT.readText(root + 'index.html');
    var scripts = [], m, re = /<script[^>]*src\s*=\s*["']([^"']+)["']/gi;
    while ((m = re.exec(html))) scripts.push(m[1]);

    var total = 0, totalBytes = 0, failures = 0;
    function compileOne(path, run) {
        try {
            var r = RT.compile(root + path, run);
            total += r.compileMs; totalBytes += r.bytes;
            if (r.compileMs > 50 || run)
                console.log('  ' + path + ': ' + kb(r.bytes) + ' compiled in ' + fmt(r.compileMs) + (run ? ', ran in ' + fmt(r.runMs) : ''));
        } catch (e) {
            failures++;
            console.error('  ' + path + ': ' + e + (e && e.stack ? '\n' + e.stack : ''));
        }
        RT.flush();
    }
    for (var i = 0; i < scripts.length; i++) {
        // plugins.js only fills in $plugins, so run it to find the plugin list.
        compileOne(scripts[i], scripts[i] === 'js/plugins.js');
    }
    var plugins = (typeof $plugins !== 'undefined') ? $plugins.filter(function (p) { return p.status; }) : [];
    console.log('  ' + scripts.length + ' engine files from index.html, then ' + plugins.length + ' active plugins:');
    for (var j = 0; j < plugins.length; j++) compileOne('js/plugins/' + plugins[j].name + '.js', false);
    console.log('  total: ' + kb(totalBytes) + ' compiled in ' + fmt(total) + ', ' + failures + ' failed');
    mem('after compiling');

    // ---- 3. The database: parse time and memory -----------------------------------------------
    // The files MV's DataManager loads at boot (rpg_managers.js, DataManager._databaseFiles).
    console.log('Database (JSON.parse, kept in memory like the game does):');
    var files = ['Actors', 'Classes', 'Skills', 'Items', 'Weapons', 'Armors', 'Enemies', 'Troops', 'States',
        'Animations', 'Tilesets', 'CommonEvents', 'System', 'MapInfos'];
    var db = {}, parseTotal = 0;
    for (var k = 0; k < files.length; k++) {
        var path = root + 'data/' + files[k] + '.json';
        var t0 = RT.now();
        var text = RT.readText(path);
        var t1 = RT.now();
        if (text === null) { console.error('  can\'t read ' + path); continue; }
        try { db[files[k]] = JSON.parse(text); } catch (e) { console.error('  ' + files[k] + ': ' + e); }
        var t2 = RT.now();
        parseTotal += t2 - t0;
        console.log('  ' + files[k] + '.json: ' + kb(text.length) + ' chars, read ' + fmt(t1 - t0) + ', parsed ' + fmt(t2 - t1));
        text = null;
        RT.flush();
    }
    RT.gc();
    console.log('  total ' + fmt(parseTotal));
    mem('with the database loaded');
    db = null;
    RT.gc();
    mem('after dropping it');
}

console.log('CHECKS DONE');
RT.flush();
}
