// RpgMV3DS boot script, linked into the runtime. Runs after browser.js.
// Starts the game. With RUN_CHECKS on, it first measures engine speed, compile times and the
// database's memory (milestone M1).
'use strict';

var RUN_CHECKS = false;
// Testing without a CIA (the game copied to the SD card): save the game canvas every 300 frames.
// In a CIA, L + R + SELECT saves one on demand instead.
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
RT.startGame();

function runChecks() {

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

