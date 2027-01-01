// RpgMV3DS browser layer: the parts of a web browser that RPG Maker MV (and pixi.js on its canvas
// renderer) use, on top of the native canvas in canvas.c. Runs before any game script.
//
// What is real: canvas elements and their 2D context (native), images (decoded natively), file
// loading through XMLHttpRequest (from romfs), blobs and blob: URLs, timers, animation frames,
// keyboard events (from the 3DS buttons), localStorage (a file on the SD card), CSS @font-face.
// What is a stub: layout and styles, WebGL (reported as missing, so pixi uses its canvas renderer),
// audio (off for now: the game runs as if started with ?noaudio).
(function (global) {
    'use strict';

    var root = RT.gameRoot;               // romfs:/www/
    var logMissing = {};
    function note(what) {
        if (!logMissing[what]) { logMissing[what] = true; console.log('[browser] ' + what); }
    }

    global.window = global;
    global.self = global;
    global.top = global;
    global.parent = global;
    global.frames = global;
    global.devicePixelRatio = 1;
    global.innerWidth = 1280;
    global.innerHeight = 720;
    global.outerWidth = 1280;
    global.outerHeight = 720;
    global.screenX = 0;
    global.screenY = 0;
    global.pageXOffset = 0;
    global.pageYOffset = 0;
    global.screen = { width: 400, height: 240, availWidth: 400, availHeight: 240, colorDepth: 24, orientation: { angle: 0 } };
    global.name = '';
    global.closed = false;

    // ---- console extras --------------------------------------------------------------------
    ['debug', 'trace', 'group', 'groupCollapsed', 'groupEnd', 'time', 'timeEnd', 'table', 'dir', 'assert', 'count'].forEach(function (k) {
        if (!console[k]) console[k] = k === 'debug' || k === 'trace' || k === 'dir' ? console.log : function () {};
    });

    // ---- timing ------------------------------------------------------------------------------
    // performance.now() is the game's clock. MV runs one logic update for each 1/60 s that passed since
    // the last frame, up to 15 (plugins like TDDP_FluidTimestep do the same), so on a slow 3DS every
    // frame catches up with many updates and the screen is drawn rarely. Instead the clock lets a frame
    // advance it only as far as the game can catch up within about RT.catchUp.target ms of work (from
    // what its updates and drawing cost lately); the rest is skipped. The game then runs slower than
    // real time but is drawn more often, as RPG Maker's older engines do. Timers keep real time.
    // RT.catchUp.target = 0 turns this off.
    var startMs = RT.now(), clockSkipped = 0;
    function realNow() { return RT.now() - startMs; }
    var CU = RT.catchUp = {
        target: 125,        // ms of game work per frame to aim for
        minLogic: 50,       // ms of updates a frame may always have, however slow drawing is
        allowed: 250,       // ms the clock may advance in the next frame
        perUpdate: 0, drawMs: 0,    // what an update and a frame's drawing cost lately
        updates: 0, logicMs: 0, counting: false, lastFrame: -1,
        realMs: 0, gameMs: 0        // real time between frames, and how far the clock went (for the log)
    };
    // the game's clock for this frame's animation callbacks
    function clockForFrame() {
        var real = realNow();
        if (CU.lastFrame >= 0) {
            var passed = real - CU.lastFrame, skip = CU.target > 0 && passed > CU.allowed ? passed - CU.allowed : 0;
            clockSkipped += skip;
            CU.realMs += passed;
            CU.gameMs += passed - skip;
        }
        CU.lastFrame = real;
        CU.updates = 0;
        CU.logicMs = 0;
        return performance.now();
    }
    // after the callbacks: workMs is what they took, updates and drawing
    function catchUpAfterFrame(workMs) {
        if (!CU.counting) return;
        if (CU.updates > 0) {
            var u = CU.logicMs / CU.updates;
            CU.perUpdate = CU.perUpdate ? CU.perUpdate * 0.7 + u * 0.3 : u;
            var draw = Math.max(0, workMs - CU.logicMs);
            CU.drawMs = CU.drawMs ? CU.drawMs * 0.7 + draw * 0.3 : draw;
        }
        if (!CU.perUpdate) return;
        var budget = Math.max(CU.target - CU.drawMs, CU.minLogic);
        var n = Math.max(1, Math.min(15, Math.floor(budget / CU.perUpdate)));
        CU.allowed = n * 1000 / 60;
    }
    // counts MV's logic updates and their time (called once the plugins are in)
    function countUpdates() {
        var sm = global.SceneManager;
        if (!sm || typeof sm.updateScene !== 'function') return;
        var updateScene = sm.updateScene;
        sm.updateScene = function () {
            var t = RT.now();
            try { return updateScene.apply(this, arguments); }
            finally { CU.logicMs += RT.now() - t; CU.updates++; }
        };
        CU.counting = true;
    }
    global.performance = {
        now: function () { return RT.now() - startMs - clockSkipped; },
        timeOrigin: Date.now(),
        timing: { navigationStart: Date.now() },
        mark: function () {}, measure: function () {}, getEntriesByName: function () { return []; },
        memory: undefined
    };

    // ---- events --------------------------------------------------------------------------------
    function Event(type, init) {
        this.type = type;
        this.bubbles = !!(init && init.bubbles);
        this.cancelable = !!(init && init.cancelable);
        this.defaultPrevented = false;
        this.target = null;
        this.currentTarget = null;
        this.timeStamp = performance.now();
        this._stop = false;
        if (init) for (var k in init) if (!(k in this)) this[k] = init[k];
    }
    Event.prototype.preventDefault = function () { this.defaultPrevented = true; };
    Event.prototype.stopPropagation = function () { this._stop = true; };
    Event.prototype.stopImmediatePropagation = function () { this._stop = true; };
    global.Event = Event;
    function subEvent(name) {
        var E = function (type, init) { Event.call(this, type, init); };
        E.prototype = Object.create(Event.prototype);
        E.prototype.constructor = E;
        global[name] = E;
        return E;
    }
    subEvent('CustomEvent');
    subEvent('KeyboardEvent');
    subEvent('MouseEvent');
    subEvent('PointerEvent');
    subEvent('TouchEvent');
    subEvent('WheelEvent');
    subEvent('FocusEvent');
    subEvent('UIEvent');

    function EventTarget() {}
    EventTarget.prototype.addEventListener = function (type, fn, opts) {
        if (!fn) return;
        var map = this._listeners || (this._listeners = {});
        var list = map[type] || (map[type] = []);
        if (list.indexOf(fn) < 0) list.push(fn);
    };
    EventTarget.prototype.removeEventListener = function (type, fn) {
        var list = this._listeners && this._listeners[type];
        if (!list) return;
        var i = list.indexOf(fn);
        if (i >= 0) list.splice(i, 1);
    };
    EventTarget.prototype.dispatchEvent = function (ev) {
        if (!ev.target) ev.target = this;
        ev.currentTarget = this;
        var handler = this['on' + ev.type];
        var list = this._listeners && this._listeners[ev.type];
        if (list) {
            list = list.slice();
            for (var i = 0; i < list.length && !ev._stop; i++) {
                var fn = list[i];
                if (typeof fn === 'function') fn.call(this, ev);
                else if (fn && typeof fn.handleEvent === 'function') fn.handleEvent(ev);
            }
        }
        if (typeof handler === 'function' && !ev._stop) handler.call(this, ev);
        return !ev.defaultPrevented;
    };
    global.EventTarget = EventTarget;
    // window itself
    global.addEventListener = EventTarget.prototype.addEventListener;
    global.removeEventListener = EventTarget.prototype.removeEventListener;
    global.dispatchEvent = EventTarget.prototype.dispatchEvent;

    // ---- task queue, timers, animation frames ------------------------------------------------
    var tasks = [];              // run at the start of the next frame (file loads, image decodes)
    function queueTask(fn, what) { if (what) fn.what = what; tasks.push(fn); }

    var timers = [], timerId = 0;
    function addTimer(fn, ms, args, repeat) {
        var id = ++timerId;
        ms = +ms || 0;
        timers.push({ id: id, fn: fn, at: realNow() + ms, ms: ms, args: args, repeat: repeat });
        return id;
    }
    global.setTimeout = function (fn, ms) { return addTimer(fn, ms, Array.prototype.slice.call(arguments, 2), false); };
    global.setInterval = function (fn, ms) { return addTimer(fn, ms, Array.prototype.slice.call(arguments, 2), true); };
    global.clearTimeout = global.clearInterval = function (id) {
        for (var i = 0; i < timers.length; i++) if (timers[i].id === id) { timers.splice(i, 1); return; }
    };
    global.setImmediate = function (fn) { return addTimer(fn, 0, Array.prototype.slice.call(arguments, 1), false); };
    global.queueMicrotask = function (fn) { Promise.resolve().then(fn); };

    var rafs = [], rafId = 0;
    global.requestAnimationFrame = function (fn) { var id = ++rafId; rafs.push({ id: id, fn: fn }); return id; };
    global.cancelAnimationFrame = function (id) {
        for (var i = 0; i < rafs.length; i++) if (rafs[i].id === id) { rafs.splice(i, 1); return; }
    };
    global.webkitRequestAnimationFrame = global.requestAnimationFrame;

    function report(where, e) {
        console.error(where + ': ' + e + (e && e.stack ? '\n' + e.stack : ''));
        RT.flush();
    }

    // ---- DOM ---------------------------------------------------------------------------------
    function Style() {}
    Style.prototype.setProperty = function (k, v) { this[k] = v; };
    Style.prototype.getPropertyValue = function (k) { return this[k] || ''; };
    Style.prototype.removeProperty = function (k) { delete this[k]; };

    function Node() {}
    Node.prototype = Object.create(EventTarget.prototype);
    global.Node = Node;

    function Element(tag) {
        this.tagName = this.nodeName = String(tag).toUpperCase();
        this.localName = String(tag).toLowerCase();
        this.nodeType = 1;
        this.style = new Style();
        this.children = [];
        this.childNodes = this.children;
        this.parentNode = this.parentElement = null;
        this._attrs = {};
        this.id = '';
        this.className = '';
        this._html = '';
        this.dataset = {};
        var self = this;
        this.classList = {
            _set: [],
            add: function () { for (var i = 0; i < arguments.length; i++) if (this._set.indexOf(arguments[i]) < 0) this._set.push(arguments[i]); },
            remove: function () { for (var i = 0; i < arguments.length; i++) { var j = this._set.indexOf(arguments[i]); if (j >= 0) this._set.splice(j, 1); } },
            contains: function (c) { return this._set.indexOf(c) >= 0; },
            toggle: function (c) { if (this.contains(c)) { this.remove(c); return false; } this.add(c); return true; }
        };
    }
    Element.prototype = Object.create(Node.prototype);
    Element.prototype.constructor = Element;
    Element.prototype.appendChild = function (child) {
        if (child.parentNode) child.parentNode.removeChild(child);
        child.parentNode = child.parentElement = this;
        this.children.push(child);
        if (child.tagName === 'SCRIPT') scriptAdded(child);
        return child;
    };
    Element.prototype.insertBefore = function (child, ref) {
        if (child.parentNode) child.parentNode.removeChild(child);
        var i = ref ? this.children.indexOf(ref) : -1;
        child.parentNode = child.parentElement = this;
        if (i < 0) this.children.push(child); else this.children.splice(i, 0, child);
        if (child.tagName === 'SCRIPT') scriptAdded(child);
        return child;
    };
    Element.prototype.removeChild = function (child) {
        var i = this.children.indexOf(child);
        if (i >= 0) this.children.splice(i, 1);
        child.parentNode = child.parentElement = null;
        return child;
    };
    Element.prototype.remove = function () { if (this.parentNode) this.parentNode.removeChild(this); };
    Element.prototype.contains = function (el) {
        for (var e = el; e; e = e.parentNode) if (e === this) return true;
        return false;
    };
    Element.prototype.setAttribute = function (k, v) {
        this._attrs[k] = String(v);
        if (k === 'id') this.id = String(v);
        else if (k === 'class') this.className = String(v);
        else if (k === 'src') this.src = String(v);
        else if (k === 'width' || k === 'height') this[k] = +v;
    };
    Element.prototype.getAttribute = function (k) { return k in this._attrs ? this._attrs[k] : null; };
    Element.prototype.hasAttribute = function (k) { return k in this._attrs; };
    Element.prototype.removeAttribute = function (k) { delete this._attrs[k]; };
    Element.prototype.getBoundingClientRect = function () {
        var w = this.width || 0, h = this.height || 0;
        return { left: 0, top: 0, right: w, bottom: h, width: w, height: h, x: 0, y: 0 };
    };
    Element.prototype.getClientRects = function () { return [this.getBoundingClientRect()]; };
    Element.prototype.focus = Element.prototype.blur = Element.prototype.click = function () {};
    Element.prototype.requestFullscreen = function () { return Promise.reject(new Error('no fullscreen')); };
    Element.prototype.querySelector = function () { return null; };
    Element.prototype.querySelectorAll = function () { return []; };
    Element.prototype.getElementsByTagName = function (tag) {
        tag = String(tag).toUpperCase();
        var out = [];
        (function walk(el) {
            for (var i = 0; i < el.children.length; i++) {
                if (tag === '*' || el.children[i].tagName === tag) out.push(el.children[i]);
                walk(el.children[i]);
            }
        })(this);
        return out;
    };
    Element.prototype.getElementsByClassName = function () { return []; };
    Element.prototype.cloneNode = function () { return document.createElement(this.localName); };
    ['offsetWidth', 'offsetHeight', 'clientWidth', 'clientHeight', 'scrollWidth', 'scrollHeight'].forEach(function (k) {
        Object.defineProperty(Element.prototype, k, {
            get: function () { return (k.indexOf('Width') > 0 ? this.width : this.height) || 0; },
            configurable: true
        });
    });
    ['offsetLeft', 'offsetTop', 'clientLeft', 'clientTop', 'scrollLeft', 'scrollTop'].forEach(function (k) {
        Object.defineProperty(Element.prototype, k, { get: function () { return 0; }, set: function () {}, configurable: true });
    });
    function stripTags(html) {
        return String(html).replace(/<br\s*\/?>/gi, '\n').replace(/<[^>]*>/g, '').replace(/&lt;/g, '<')
            .replace(/&gt;/g, '>').replace(/&amp;/g, '&').replace(/&quot;/g, '"').replace(/&#39;/g, "'");
    }
    Object.defineProperty(Element.prototype, 'innerHTML', {
        get: function () { return this._html; },
        set: function (v) {
            this._html = String(v);
            this.children.length = 0;
            // MV shows its errors by writing them into the ErrorPrinter element.
            var text = stripTags(v).trim();
            if (text && (this.id === 'ErrorPrinter' || this.id === 'ErrorMessage' || this.id === 'ErrorName'))
                console.error('[game error] ' + text.replace(/\s+/g, ' '));
        },
        configurable: true
    });
    Object.defineProperty(Element.prototype, 'textContent', {
        get: function () { return stripTags(this._html); },
        set: function (v) { this.innerHTML = String(v).replace(/</g, '&lt;'); },
        configurable: true
    });
    Object.defineProperty(Element.prototype, 'innerText', Object.getOwnPropertyDescriptor(Element.prototype, 'textContent'));
    Object.defineProperty(Element.prototype, 'firstChild', { get: function () { return this.children[0] || null; }, configurable: true });
    Object.defineProperty(Element.prototype, 'lastChild', { get: function () { return this.children[this.children.length - 1] || null; }, configurable: true });
    global.Element = Element;
    global.HTMLElement = Element;

    function subElement(name, tag, init) {
        var C = function () { Element.call(this, tag); if (init) init.call(this); };
        C.prototype = Object.create(Element.prototype);
        C.prototype.constructor = C;
        global[name] = C;
        return C;
    }

    // canvas: a native surface plus its 2D context
    function HTMLCanvasElement() {
        Element.call(this, 'canvas');
        this._surface = RT.createSurface(300, 150);
        this._ctx = null;
    }
    HTMLCanvasElement.prototype = Object.create(Element.prototype);
    HTMLCanvasElement.prototype.constructor = HTMLCanvasElement;
    Object.defineProperty(HTMLCanvasElement.prototype, 'width', {
        get: function () { return this._surface.width; },
        set: function (v) {
            v = Math.max(0, Math.floor(+v || 0));
            this._surface.resize(v, this._surface.height);
            if (this._ctx) resetContext(this._ctx);
        },
        configurable: true
    });
    Object.defineProperty(HTMLCanvasElement.prototype, 'height', {
        get: function () { return this._surface.height; },
        set: function (v) {
            v = Math.max(0, Math.floor(+v || 0));
            this._surface.resize(this._surface.width, v);
            if (this._ctx) resetContext(this._ctx);
        },
        configurable: true
    });
    HTMLCanvasElement.prototype.getContext = function (type) {
        if (type === '2d') {
            if (!this._ctx) { this._ctx = this._surface.getContext2d(); this._ctx.canvas = this; }
            return this._ctx;
        }
        return null;   // no WebGL: pixi.js falls back to its canvas renderer
    };
    HTMLCanvasElement.prototype.toDataURL = function () { note('canvas.toDataURL (empty)'); return 'data:,'; };
    HTMLCanvasElement.prototype.toBlob = function (cb) { cb(null); };
    global.HTMLCanvasElement = HTMLCanvasElement;
    function resetContext(ctx) {
        // a resized canvas forgets its drawing state
        ctx.setTransform(1, 0, 0, 1, 0, 0);
        ctx.globalAlpha = 1;
        ctx.globalCompositeOperation = 'source-over';
    }

    var ctxProto = RT.contextPrototype;
    ctxProto.getImageData = function (x, y, w, h) {
        x = Math.floor(x); y = Math.floor(y); w = Math.floor(w); h = Math.floor(h);
        return { width: w, height: h, data: new Uint8ClampedArray(this._getPixels(x, y, w, h)) };
    };
    ctxProto.createImageData = function (w, h) {
        if (typeof w === 'object') { h = w.height; w = w.width; }
        return { width: w, height: h, data: new Uint8ClampedArray(w * h * 4) };
    };
    ctxProto.putImageData = function (img, x, y, dx, dy, dw, dh) {
        var data = img.data instanceof Uint8Array || img.data instanceof Uint8ClampedArray ? img.data : new Uint8ClampedArray(img.data);
        var bytes = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
        if (arguments.length >= 7) this._putPixels(bytes, img.width, img.height, Math.floor(x), Math.floor(y), dx, dy, dw, dh);
        else this._putPixels(bytes, img.width, img.height, Math.floor(x), Math.floor(y));
    };
    ctxProto.setLineDash = function () {};
    ctxProto.getLineDash = function () { return []; };
    ctxProto.isPointInPath = function () { return false; };
    ctxProto.getTransform = function () { return { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 }; };
    ['lineJoin', 'lineCap', 'miterLimit', 'shadowColor', 'shadowBlur', 'shadowOffsetX', 'shadowOffsetY', 'filter',
        'direction', 'lineDashOffset', 'imageSmoothingQuality'].forEach(function (k) {
        var store = '_' + k;
        Object.defineProperty(ctxProto, k, {
            get: function () { return this[store]; },
            set: function (v) { this[store] = v; },
            configurable: true
        });
    });
    ['webkitImageSmoothingEnabled', 'mozImageSmoothingEnabled', 'msImageSmoothingEnabled'].forEach(function (k) {
        Object.defineProperty(ctxProto, k, {
            get: function () { return this.imageSmoothingEnabled; },
            set: function (v) { this.imageSmoothingEnabled = v; },
            configurable: true
        });
    });
    global.CanvasRenderingContext2D = function () { throw new TypeError('Illegal constructor'); };
    global.CanvasRenderingContext2D.prototype = ctxProto;

    // images: decoded natively; loading always finishes on a later frame, as in a browser
    var blobs = {}, blobId = 0;
    function HTMLImageElement(w, h) {
        Element.call(this, 'img');
        this._surface = null;
        this._src = '';
        this._w = w || 0;
        this._h = h || 0;
        this.complete = false;
        this.crossOrigin = null;
        this.decoding = 'auto';
        this._gen = 0;
    }
    HTMLImageElement.prototype = Object.create(Element.prototype);
    HTMLImageElement.prototype.constructor = HTMLImageElement;
    Object.defineProperty(HTMLImageElement.prototype, 'src', {
        get: function () { return this._src; },
        set: function (v) {
            var img = this, gen = ++this._gen;
            this._src = String(v);
            this.complete = false;
            this._surface = null;
            if (!this._src) return;
            queueTask(function () { if (gen === img._gen) loadImage(img); }, 'image ' + this._src);
        },
        configurable: true
    });
    Object.defineProperty(HTMLImageElement.prototype, 'width', {
        get: function () { return this._w || (this._surface ? this._surface.width : 0); },
        set: function (v) { this._w = +v; }, configurable: true
    });
    Object.defineProperty(HTMLImageElement.prototype, 'height', {
        get: function () { return this._h || (this._surface ? this._surface.height : 0); },
        set: function (v) { this._h = +v; }, configurable: true
    });
    Object.defineProperty(HTMLImageElement.prototype, 'naturalWidth', { get: function () { return this._surface ? this._surface.width : 0; }, configurable: true });
    Object.defineProperty(HTMLImageElement.prototype, 'naturalHeight', { get: function () { return this._surface ? this._surface.height : 0; }, configurable: true });
    HTMLImageElement.prototype.decode = function () {
        var img = this;
        return new Promise(function (ok, fail) {
            if (img.complete) { if (img._surface) ok(); else fail(new Error('decode failed')); return; }
            img.addEventListener('load', function () { ok(); });
            img.addEventListener('error', function () { fail(new Error('decode failed')); });
        });
    };
    function base64ToBuffer(b64) {
        var chars = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
        b64 = b64.replace(/[^A-Za-z0-9+/]/g, '');
        var out = new Uint8Array(Math.floor(b64.length * 3 / 4)), o = 0, bits = 0, acc = 0;
        for (var i = 0; i < b64.length; i++) {
            acc = (acc << 6) | chars.indexOf(b64.charAt(i));
            bits += 6;
            if (bits >= 8) { bits -= 8; out[o++] = (acc >> bits) & 0xFF; }
        }
        return out.buffer.slice(0, o);
    }
    function loadImage(img) {
        var src = img._src, surface = null;
        try {
            if (src.indexOf('blob:') === 0) {
                var buf = blobs[src];
                surface = buf ? RT.decodeImage(buf) : null;
                if (!buf) console.error('image: unknown blob URL ' + src);
            } else if (src.indexOf('data:') === 0) {
                var comma = src.indexOf(',');
                if (src.slice(0, comma).indexOf(';base64') > 0) surface = RT.decodeImage(base64ToBuffer(src.slice(comma + 1)));
            } else {
                surface = RT.decodeImage(resolvePath(src));
            }
        } catch (e) { report('image ' + src, e); }
        img._surface = surface;
        img.complete = true;
        img.dispatchEvent(new Event(surface ? 'load' : 'error'));
    }
    global.HTMLImageElement = HTMLImageElement;
    global.Image = HTMLImageElement;

    // media elements: present but silent (audio and movies come later)
    function mediaInit() {
        this.src = '';
        this.currentTime = 0;
        this.duration = NaN;
        this.paused = true;
        this.ended = false;
        this.volume = 1;
        this.muted = false;
        this.loop = false;
        this.autoplay = false;
        this.readyState = 0;
        this.videoWidth = 0;
        this.videoHeight = 0;
    }
    var HTMLMediaElement = subElement('HTMLMediaElement', 'media', mediaInit);
    HTMLMediaElement.prototype.canPlayType = function (type) { return /ogg|vorbis/.test(type) ? 'maybe' : ''; };
    // Until audio and movies play: a media file "loads" on the next frame and, once played, ends on the
    // frame after, so a game waiting for a movie (MV's Play Movie) goes on instead of waiting for ever.
    HTMLMediaElement.prototype.play = function () {
        var el = this;
        if (el instanceof HTMLVideoElement) console.log('movie ' + el.src + ': skipped (movies don\'t play yet)');
        else note('media play() (no audio yet)');
        el.paused = false;
        el.ended = false;
        queueTask(function () {
            if (el.paused) return;
            el.paused = true; el.ended = true; el.currentTime = el.duration = 0;
            el.dispatchEvent(new Event('ended'));
        }, 'media end');
        return Promise.resolve();
    };
    HTMLMediaElement.prototype.pause = function () { this.paused = true; };
    HTMLMediaElement.prototype.load = function () {
        var el = this, src = el.src;
        if (!src) return;
        queueTask(function () {
            if (el.src !== src) return;
            el.readyState = 4;
            el.duration = 0;
            ['loadedmetadata', 'loadeddata', 'canplay', 'canplaythrough'].forEach(function (t) { el.dispatchEvent(new Event(t)); });
            if (el.autoplay) el.play();
        }, 'media load');
    };
    var HTMLVideoElement = subElement('HTMLVideoElement', 'video', mediaInit);
    HTMLVideoElement.prototype = Object.create(HTMLMediaElement.prototype);
    HTMLVideoElement.prototype.constructor = HTMLVideoElement;
    var HTMLAudioElement = subElement('HTMLAudioElement', 'audio', mediaInit);
    HTMLAudioElement.prototype = Object.create(HTMLMediaElement.prototype);
    HTMLAudioElement.prototype.constructor = HTMLAudioElement;
    global.Audio = function (src) { var a = new HTMLAudioElement(); if (src) a.src = src; return a; };

    var HTMLScriptElement = subElement('HTMLScriptElement', 'script', function () { this.src = ''; this.type = ''; this.async = true; });
    subElement('HTMLDivElement', 'div');
    subElement('HTMLStyleElement', 'style');
    subElement('HTMLLinkElement', 'link');
    subElement('HTMLBodyElement', 'body');
    subElement('HTMLInputElement', 'input', function () { this.value = ''; });
    subElement('HTMLAnchorElement', 'a', function () { this.href = ''; });

    // ---- document ------------------------------------------------------------------------------
    var fontsReady;
    var fontSet = {
        status: 'loaded',
        check: function () { return true; },
        load: function () { return Promise.resolve([]); },
        add: function () {},
        delete: function () {},
        forEach: function () {},
        addEventListener: function () {},
        removeEventListener: function () {}
    };
    fontsReady = Promise.resolve(fontSet);
    fontSet.ready = fontsReady;

    var html = new Element('html'), head = new Element('head'), body = new HTMLBodyElement();
    html.appendChild(head);
    html.appendChild(body);
    var document = Object.create(Node.prototype);
    document.nodeType = 9;
    document.documentElement = html;
    document.head = head;
    document.body = body;
    document.readyState = 'loading';
    document.visibilityState = 'visible';
    document.hidden = false;
    document.title = '';
    document.cookie = '';
    document.referrer = '';
    document.fonts = fontSet;
    document.fullscreenEnabled = false;
    document.fullscreenElement = null;
    document.activeElement = body;
    document.createElement = function (tag) {
        switch (String(tag).toLowerCase()) {
            case 'canvas': return new HTMLCanvasElement();
            case 'img': return new HTMLImageElement();
            case 'video': return new HTMLVideoElement();
            case 'audio': return new HTMLAudioElement();
            case 'script': return new HTMLScriptElement();
            case 'body': return new HTMLBodyElement();
            default: return new Element(tag);
        }
    };
    document.createElementNS = function (ns, tag) { return document.createElement(tag); };
    document.createTextNode = function (text) { var e = new Element('#text'); e.nodeType = 3; e.nodeValue = e.data = String(text); return e; };
    document.createDocumentFragment = function () { return new Element('#fragment'); };
    document.createEvent = function () { var e = new Event(''); e.initEvent = function (t) { this.type = t; }; return e; };
    document.getElementById = function (id) {
        var found = null;
        (function walk(el) {
            for (var i = 0; i < el.children.length && !found; i++) {
                if (el.children[i].id === id) found = el.children[i];
                else walk(el.children[i]);
            }
        })(html);
        return found;
    };
    document.getElementsByTagName = function (tag) { return html.getElementsByTagName(tag); };
    document.getElementsByClassName = function () { return []; };
    document.querySelector = function (sel) {
        if (sel && sel.charAt(0) === '#') return document.getElementById(sel.slice(1));
        if (sel === 'body') return body;
        if (sel === 'head') return head;
        return null;
    };
    document.querySelectorAll = function (sel) {
        if (/^[a-z]+$/i.test(sel)) return html.getElementsByTagName(sel);
        var one = document.querySelector(sel);
        return one ? [one] : [];
    };
    document.hasFocus = function () { return true; };
    document.exitFullscreen = function () { return Promise.resolve(); };
    document.execCommand = function () { return false; };
    global.document = document;
    global.HTMLDocument = function () {};
    global.getComputedStyle = function (el) { return el && el.style ? el.style : new Style(); };
    global.matchMedia = function () { return { matches: false, addListener: function () {}, removeListener: function () {}, addEventListener: function () {} }; };
    global.scrollTo = global.scroll = global.focus = global.blur = global.moveTo = global.resizeTo = function () {};
    global.open = function () { note('window.open'); return null; };
    global.close = function () { note('window.close'); };
    global.alert = function (msg) { console.log('[alert] ' + msg); };
    global.confirm = function (msg) { console.log('[confirm] ' + msg + ' -> yes'); return true; };
    global.prompt = function () { return null; };
    global.print = function () {};

    // ---- navigator, location, history -------------------------------------------------------------
    global.navigator = {
        userAgent: 'Mozilla/5.0 (Nintendo 3DS; RpgMV3DS) AppleWebKit/537.36 (KHTML, like Gecko)',
        appName: 'Netscape', appVersion: '5.0', platform: 'Nintendo 3DS', vendor: '', product: 'Gecko',
        language: 'en-US', languages: ['en-US'], onLine: true, cookieEnabled: false, maxTouchPoints: 0,
        hardwareConcurrency: 1, standalone: false,
        getGamepads: function () { return gamepads; },
        vibrate: function () { return false; },
        sendBeacon: function () { return false; },
        serviceWorker: undefined
    };
    global.location = {
        href: 'file:///www/index.html', protocol: 'file:', host: '', hostname: '', port: '',
        pathname: '/www/index.html', hash: '', origin: 'file://',
        search: '?noaudio',            // no audio yet: MV skips Web Audio entirely
        reload: function () { console.log('[browser] location.reload() requested'); },
        assign: function (u) { console.log('[browser] location.assign ' + u); },
        replace: function (u) { console.log('[browser] location.replace ' + u); },
        toString: function () { return this.href; }
    };
    global.history = { length: 1, state: null, pushState: function () {}, replaceState: function () {}, back: function () {}, go: function () {} };

    // ---- files: paths, XMLHttpRequest, Blob, URL --------------------------------------------------
    function resolvePath(url) {
        url = String(url);
        var q = url.search(/[?#]/);
        if (q >= 0) url = url.slice(0, q);
        if (url.indexOf('file:///') === 0) url = url.slice(8);
        try { url = decodeURIComponent(url); } catch (e) {}
        url = url.replace(/\\/g, '/');
        if (url.indexOf('www/') === 0) url = url.slice(4);
        while (url.indexOf('./') === 0) url = url.slice(2);
        if (url.charAt(0) === '/') url = url.slice(1);
        // fold "a/../b"
        var parts = url.split('/'), out = [];
        for (var i = 0; i < parts.length; i++) {
            if (parts[i] === '..') out.pop();
            else if (parts[i] !== '.' && parts[i] !== '') out.push(parts[i]);
        }
        return root + out.join('/');
    }
    RT.resolvePath = resolvePath;

    function XMLHttpRequest() {
        this.readyState = 0;
        this.status = 0;
        this.statusText = '';
        this.responseType = '';
        this.response = null;
        this.responseText = '';
        this.responseURL = '';
        this.timeout = 0;
        this.withCredentials = false;
        this._url = '';
        this._async = true;
    }
    XMLHttpRequest.prototype = Object.create(EventTarget.prototype);
    XMLHttpRequest.prototype.constructor = XMLHttpRequest;
    XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1; XMLHttpRequest.DONE = 4;
    XMLHttpRequest.prototype.open = function (method, url, async) {
        this._url = String(url);
        this._async = async !== false;
        this.readyState = 1;
    };
    XMLHttpRequest.prototype.overrideMimeType = function () {};
    XMLHttpRequest.prototype.setRequestHeader = function () {};
    XMLHttpRequest.prototype.getResponseHeader = function () { return null; };
    XMLHttpRequest.prototype.getAllResponseHeaders = function () { return ''; };
    XMLHttpRequest.prototype.abort = function () { this._aborted = true; };
    XMLHttpRequest.prototype.send = function () {
        var xhr = this;
        if (this._async) queueTask(function () { if (!xhr._aborted) finishRequest(xhr); }, 'file ' + this._url);
        else finishRequest(xhr);
    };
    // Big database files load lazily (lazyjson.c): the request hands back a marker that our JSON.parse
    // turns into the lazily loaded array.
    var LAZY_PREFIX = '\u0001RpgMV3DS-lazy:', LAZY_FILE_MIN = 1024 * 1024;
    var nativeParse = JSON.parse;
    JSON.parse = function (text, reviver) {
        if (typeof text === 'string' && text.charCodeAt(0) === 1 && text.indexOf(LAZY_PREFIX) === 0 && reviver === undefined)
            return RT.lazyJson(text.slice(LAZY_PREFIX.length));
        return reviver === undefined ? nativeParse(text) : nativeParse(text, reviver);
    };
    function finishRequest(xhr) {
        var path = resolvePath(xhr._url), data;
        if (xhr.responseType !== 'arraybuffer' && xhr.responseType !== 'blob' && /\.json$/i.test(path) && RT.fileSize(path) >= LAZY_FILE_MIN) {
            xhr.readyState = 4;
            xhr.status = 200;
            xhr.statusText = 'OK';
            xhr.responseURL = xhr._url;
            if (xhr.responseType === 'json') xhr.response = RT.lazyJson(path);
            else xhr.responseText = xhr.response = LAZY_PREFIX + path;
            xhr.dispatchEvent(new Event('readystatechange'));
            xhr.dispatchEvent(new Event('load'));
            xhr.dispatchEvent(new Event('loadend'));
            return;
        }
        try {
            if (xhr.responseType === 'arraybuffer' || xhr.responseType === 'blob') data = RT.readBinary(path);
            else data = RT.readText(path);
        } catch (e) { report('reading ' + path, e); data = null; }
        xhr.readyState = 4;
        xhr.responseURL = xhr._url;
        if (data === null) {
            xhr.status = 404;
            xhr.statusText = 'Not Found';
            console.log('[browser] not found: ' + xhr._url);
            xhr.dispatchEvent(new Event('readystatechange'));
            xhr.dispatchEvent(new Event('error'));
            xhr.dispatchEvent(new Event('loadend'));
            return;
        }
        xhr.status = 200;
        xhr.statusText = 'OK';
        if (xhr.responseType === 'arraybuffer') xhr.response = data;
        else if (xhr.responseType === 'blob') { xhr.response = new Blob([data]); }
        else if (xhr.responseType === 'json') { try { xhr.response = JSON.parse(data); } catch (e) { xhr.response = null; } }
        else { xhr.responseText = data; xhr.response = data; }
        xhr.dispatchEvent(new Event('readystatechange'));
        xhr.dispatchEvent(new Event('load'));
        xhr.dispatchEvent(new Event('loadend'));
    }
    global.XMLHttpRequest = XMLHttpRequest;

    function toBytes(part) {
        if (part instanceof ArrayBuffer) return new Uint8Array(part);
        if (ArrayBuffer.isView(part)) return new Uint8Array(part.buffer, part.byteOffset, part.byteLength);
        if (part instanceof Blob) return new Uint8Array(part._buffer);
        var s = unescape(encodeURIComponent(String(part))), out = new Uint8Array(s.length);
        for (var i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
        return out;
    }
    function Blob(parts, opts) {
        parts = parts || [];
        var arrays = parts.map(toBytes), size = 0, i;
        for (i = 0; i < arrays.length; i++) size += arrays[i].length;
        var buf;
        if (arrays.length === 1 && arrays[0].byteOffset === 0 && arrays[0].byteLength === arrays[0].buffer.byteLength) buf = arrays[0].buffer;
        else {
            var out = new Uint8Array(size), o = 0;
            for (i = 0; i < arrays.length; i++) { out.set(arrays[i], o); o += arrays[i].length; }
            buf = out.buffer;
        }
        this._buffer = buf;
        this.size = size;
        this.type = (opts && opts.type) || '';
    }
    Blob.prototype.arrayBuffer = function () { return Promise.resolve(this._buffer.slice(0)); };
    Blob.prototype.slice = function (a, b, type) { return new Blob([this._buffer.slice(a || 0, b === undefined ? this.size : b)], { type: type }); };
    global.Blob = Blob;
    global.File = Blob;
    global.URL = global.webkitURL = {
        createObjectURL: function (blob) {
            var url = 'blob:rpgmv3ds/' + (++blobId);
            blobs[url] = blob && blob._buffer ? blob._buffer : blob;
            return url;
        },
        revokeObjectURL: function (url) { delete blobs[url]; }
    };
    global.FileReader = function () {};
    global.FileReader.prototype = Object.create(EventTarget.prototype);
    global.FileReader.prototype.readAsArrayBuffer = function (blob) {
        var r = this;
        queueTask(function () { r.result = blob._buffer; r.dispatchEvent(new Event('load')); r.dispatchEvent(new Event('loadend')); });
    };

    // atob / btoa
    global.btoa = function (s) {
        var chars = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', out = '';
        for (var i = 0; i < s.length; i += 3) {
            var a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
            var n = (a << 16) | ((b || 0) << 8) | (c || 0);
            out += chars.charAt(n >> 18 & 63) + chars.charAt(n >> 12 & 63) +
                (i + 1 < s.length ? chars.charAt(n >> 6 & 63) : '=') + (i + 2 < s.length ? chars.charAt(n & 63) : '=');
        }
        return out;
    };
    global.atob = function (s) {
        var bytes = new Uint8Array(base64ToBuffer(s)), out = '';
        for (var i = 0; i < bytes.length; i++) out += String.fromCharCode(bytes[i]);
        return out;
    };

    // ---- storage --------------------------------------------------------------------------------
    // The PC's save files (save/file1.rpgsave, global.rpgsave) hold the same text MV keeps in localStorage. A save
    // that isn't in localStorage is looked for among the ones copied to the SD card, then the ones in the CIA
    // (RpgPug puts them there when asked). They are only read: the game's own saves go to localStorage.
    function makePcSaves(dirs) {
        var cache = {};
        function nameOf(k) {
            var m = /^RPG File([0-9]+)$/.exec(k);
            return m ? 'file' + m[1] + '.rpgsave' : k === 'RPG Global' ? 'global.rpgsave' : null;
        }
        function read(dir, k) {
            var path = dir + nameOf(k);
            if (!(path in cache)) cache[path] = RT.fileSize(path) >= 0 ? RT.readText(path) : null;
            return cache[path];
        }
        function dirOf(k) {
            for (var i = 0; nameOf(k) && i < dirs.length; i++) if (read(dirs[i], k)) return dirs[i];
            return null;
        }
        function parse(text) {
            try { return text && JSON.parse(LZString.decompressFromBase64(text)) || []; }
            catch (e) { console.error('global.rpgsave is damaged: ' + e); return []; }
        }
        return {
            get: function (k) { var d = dirOf(k); return d ? read(d, k) : null; },
            // The list of saves: own (the 3DS's list), plus the PC saves in slots the 3DS hasn't used (isOwn).
            mergeList: function (own, isOwn) {
                var lists = dirs.map(function (d) { return parse(read(d, 'RPG Global')); });
                var n = Math.max.apply(null, lists.map(function (l) { return l.length; }));
                var list = null;
                for (var i = 1; i < n; i++) {
                    var d = isOwn('RPG File' + i) ? null : dirOf('RPG File' + i);
                    var entry = d && lists[dirs.indexOf(d)][i];
                    if (!entry) continue;
                    list = list || parse(own);
                    while (list.length < i) list.push(null);
                    list[i] = entry;
                }
                return list ? LZString.compressToBase64(JSON.stringify(list)) : own;
            }
        };
    }
    function makeStorage(file, pcSaves) {
        var data = {}, dirty = false, list;   // data[k] null: a PC save the game deleted
        function isOwn(k) { return Object.prototype.hasOwnProperty.call(data, k); }
        if (file) {
            var text = RT.readText(file);
            if (text) { try { data = JSON.parse(text) || {}; } catch (e) { console.error('localStorage file is damaged: ' + e); } }
        }
        var st = {
            getItem: function (k) {
                k = String(k);
                if (pcSaves && k === 'RPG Global') {
                    if (list === undefined) list = pcSaves.mergeList(isOwn(k) ? data[k] : null, isOwn);
                    return list;
                }
                return isOwn(k) ? data[k] : pcSaves ? pcSaves.get(k) : null;
            },
            setItem: function (k, v) { data[String(k)] = String(v); dirty = true; list = undefined; },
            removeItem: function (k) {
                k = String(k);
                if (pcSaves && pcSaves.get(k)) data[k] = null; else delete data[k];
                dirty = true; list = undefined;
            },
            clear: function () { data = {}; dirty = true; list = undefined; },
            key: function (i) { return Object.keys(data)[i] || null; },
            _flush: function () {
                if (!dirty || !file) return;
                dirty = false;
                if (!RT.writeText(file, JSON.stringify(data))) console.error('Can\'t write ' + file);
            }
        };
        Object.defineProperty(st, 'length', { get: function () { return Object.keys(data).length; } });
        return st;
    }
    var localStore = makeStorage(RT.saveDir + '/localStorage.json',
        makePcSaves([RT.saveDir + '/save/', RT.gameRoot + 'save/']));
    global.localStorage = localStore;
    global.sessionStorage = makeStorage(null);

    // ---- fonts (CSS @font-face) -------------------------------------------------------------------
    function loadCss(path) {
        var css = RT.readText(path);
        if (!css) return;
        var dir = path.slice(0, path.lastIndexOf('/') + 1);
        var re = /@font-face\s*{([^}]*)}/g, m;
        while ((m = re.exec(css))) {
            var fam = /font-family\s*:\s*["']?([^;"']+)["']?/.exec(m[1]);
            var src = /url\(\s*["']?([^"')]+)["']?\s*\)/.exec(m[1]);
            if (fam && src) RT.registerFont(fam[1].trim(), dir + src[1]);
        }
    }
    global.FontFace = function (family, source) {
        this.family = family;
        this.status = 'unloaded';
        this._src = source;
    };
    global.FontFace.prototype.load = function () {
        var m = /url\(\s*["']?([^"')]+)["']?\s*\)/.exec(String(this._src));
        if (m) RT.registerFont(this.family, resolvePath(m[1]));
        this.status = 'loaded';
        return Promise.resolve(this);
    };

    // ---- input: the Controls panel's map (controls.c) as a keyboard or a gamepad -------------------------
    // Windows virtual-key codes are the browser's keyCodes. [key, code] of each:
    var KEY_NAMES = {
        8: ['Backspace', 'Backspace'], 9: ['Tab', 'Tab'], 13: ['Enter', 'Enter'], 16: ['Shift', 'ShiftLeft'],
        17: ['Control', 'ControlLeft'], 18: ['Alt', 'AltLeft'], 19: ['Pause', 'Pause'], 20: ['CapsLock', 'CapsLock'],
        27: ['Escape', 'Escape'], 32: [' ', 'Space'], 33: ['PageUp', 'PageUp'], 34: ['PageDown', 'PageDown'],
        35: ['End', 'End'], 36: ['Home', 'Home'], 37: ['ArrowLeft', 'ArrowLeft'], 38: ['ArrowUp', 'ArrowUp'],
        39: ['ArrowRight', 'ArrowRight'], 40: ['ArrowDown', 'ArrowDown'], 44: ['PrintScreen', 'PrintScreen'],
        45: ['Insert', 'Insert'], 46: ['Delete', 'Delete'], 106: ['*', 'NumpadMultiply'], 107: ['+', 'NumpadAdd'],
        109: ['-', 'NumpadSubtract'], 110: ['.', 'NumpadDecimal'], 111: ['/', 'NumpadDivide'],
        144: ['NumLock', 'NumLock'], 145: ['ScrollLock', 'ScrollLock'], 186: [';', 'Semicolon'], 187: ['=', 'Equal'],
        188: [',', 'Comma'], 189: ['-', 'Minus'], 190: ['.', 'Period'], 191: ['/', 'Slash'], 192: ['`', 'Backquote'],
        219: ['[', 'BracketLeft'], 220: ['\\', 'Backslash'], 221: [']', 'BracketRight'], 222: ["'", 'Quote']
    };
    (function () {
        var i, c;
        for (i = 65; i <= 90; i++) { c = String.fromCharCode(i); KEY_NAMES[i] = [c.toLowerCase(), 'Key' + c]; }
        for (i = 0; i < 10; i++) { KEY_NAMES[48 + i] = ['' + i, 'Digit' + i]; KEY_NAMES[96 + i] = ['' + i, 'Numpad' + i]; }
        for (i = 1; i <= 12; i++) KEY_NAMES[111 + i] = ['F' + i, 'F' + i];
    })();
    var keysDown = [];
    function keyEvent(type, vk) {
        var k = KEY_NAMES[vk] || ['Unidentified', ''];
        var ev = new KeyboardEvent(type, { keyCode: vk, which: vk, key: k[0], code: k[1], bubbles: true, cancelable: true });
        ev.ctrlKey = ev.shiftKey = ev.altKey = ev.metaKey = false;
        ev.repeat = false;
        document.dispatchEvent(ev);
        if (!ev._stop) global.dispatchEvent(ev);
    }
    // The standard layout's buttons, as XInput bits (0: the triggers, which are numbers of their own).
    var PAD_BITS = [0x1000, 0x2000, 0x4000, 0x8000, 0x100, 0x200, 0, 0, 0x20, 0x10, 0x40, 0x80, 1, 2, 4, 8, 0];
    var gamepads = [];
    function updateInput(buttons, canvas) {
        var now = RT.controls(buttons, canvas), was = keysDown;
        if (now) {
            keysDown = now;
            was.forEach(function (vk) { if (now.indexOf(vk) < 0) keyEvent('keyup', vk); });
            now.forEach(function (vk) { if (was.indexOf(vk) < 0) keyEvent('keydown', vk); });
        }
        var p = RT.gamepad();
        if (!p) { if (gamepads.length) gamepads = []; return; }
        gamepads = [{
            id: 'Xbox 360 Controller (XInput STANDARD GAMEPAD)', index: 0, connected: true, mapping: 'standard', timestamp: RT.now(),
            buttons: PAD_BITS.map(function (bit, i) {
                var v = i === 6 || i === 7 ? p[i - 5] : (p[0] & bit) ? 1 : 0;
                return { pressed: v > 0.1, touched: v > 0, value: v };
            }),
            axes: [p[3], -p[4], p[5], -p[6]]   // down is positive in a browser
        }];
    }

    // ---- require(): what plugins ask node.js / NW.js for -------------------------------------------
    // process stays undefined, so MV itself runs in browser mode (Utils.isNwjs() is false).
    function stubAll(base) {
        // every unknown member is a function that does nothing and returns false
        return new Proxy(base, { get: function (t, k) { return k in t ? t[k] : function () { return false; }; } });
    }
    var nwWindow = stubAll({ on: function () {}, isDevToolsOpen: function () { return false; } });
    var modules = {
        greenworks: stubAll({ initAPI: function () { return false; }, init: function () { return false; } }),
        'nw.gui': { Window: { get: function () { return nwWindow; } }, App: stubAll({ argv: [], dataPath: RT.saveDir }), Shell: stubAll({}) },
        path: {
            sep: '/', delimiter: ':',
            join: function () { return Array.prototype.join.call(arguments, '/').replace(/\/+/g, '/'); },
            resolve: function () { return Array.prototype.join.call(arguments, '/').replace(/\/+/g, '/'); },
            dirname: function (p) { p = String(p); var i = p.lastIndexOf('/'); return i > 0 ? p.slice(0, i) : '.'; },
            basename: function (p, ext) { p = String(p).replace(/.*\//, ''); return ext && p.slice(-ext.length) === ext ? p.slice(0, -ext.length) : p; },
            extname: function (p) { var m = /\.[^./]*$/.exec(String(p)); return m ? m[0] : ''; },
            normalize: function (p) { return String(p); }
        },
        fs: {
            existsSync: function (p) { return RT.fileSize(String(p)) >= 0; },
            readFileSync: function (p, opt) {
                var enc = typeof opt === 'string' ? opt : opt && opt.encoding;
                var r = enc ? RT.readText(String(p)) : RT.readBinary(String(p));
                if (r === null) throw new Error("ENOENT: no such file '" + p + "'");
                return enc ? r : new Uint8Array(r);
            },
            writeFileSync: function (p, data) { RT.writeText(String(p), String(data)); },
            mkdirSync: function () {}, unlinkSync: function () {}, readdirSync: function () { return []; },
            statSync: function (p) { var n = RT.fileSize(String(p)); if (n < 0) throw new Error('ENOENT'); return { size: n, isFile: function () { return true; }, isDirectory: function () { return false; } }; }
        },
        os: stubAll({ platform: function () { return '3ds'; }, homedir: function () { return 'sdmc:/'; }, EOL: '\n' })
    };
    global.require = function (name) {
        var key = String(name).replace(/^.*\//, '').replace(/\.(js|node)$/, '');
        if (Object.prototype.hasOwnProperty.call(modules, key)) { note('require("' + name + '"): stand-in'); return modules[key]; }
        throw new Error("Cannot find module '" + name + "'");
    };

    // ---- scripts and start-up ------------------------------------------------------------------------
    var pendingScripts = [], booted = false;
    // Returns false only if the file is missing: as in a browser, a script that throws while it
    // runs is reported (window 'error') but still counts as loaded.
    function runScript(path) {
        var full = resolvePath(path);
        if (RT.fileSize(full) < 0) { console.error('script ' + path + ': file not found'); return false; }
        try {
            var r = RT.compile(full, true);
            console.log('script ' + path + ': ' + Math.round(r.bytes / 1024) + ' KB, compiled ' + r.compileMs.toFixed(0) +
                ' ms, ran ' + r.runMs.toFixed(0) + ' ms');
        } catch (e) {
            report('script ' + path + ' (it threw while running; the game goes on, as in a browser)', e);
            var ev = new Event('error');
            ev.message = String(e && e.message || e);
            ev.filename = path;
            ev.lineno = 0;
            ev.error = e;
            try { global.dispatchEvent(ev); } catch (e2) {}
        }
        return true;
    }
    // A script element added to the page (PluginManager.loadScript): runs in order, after the
    // script that added it (main.js), before the page's load event.
    function scriptAdded(el) {
        if (!el.src) return;
        pendingScripts.push(el);
        if (booted) queueTask(runPendingScripts);
    }
    function runPendingScripts() {
        while (pendingScripts.length) {
            var el = pendingScripts.shift();
            var ok = runScript(el.src);
            el.dispatchEvent(new Event(ok ? 'load' : 'error'));
            RT.flush();
        }
    }

    RT.startGame = function () {
        var htmlText = RT.readText(root + 'index.html');
        if (!htmlText) { console.error('No ' + root + 'index.html: no game to run.'); return false; }
        var t = /<title>([^<]*)<\/title>/i.exec(htmlText);
        if (t) document.title = stripTags(t[1]);
        var re = /<link[^>]*rel\s*=\s*["']stylesheet["'][^>]*>/gi, m;
        while ((m = re.exec(htmlText))) {
            var href = /href\s*=\s*["']([^"']+)["']/i.exec(m[0]);
            if (href) loadCss(resolvePath(href[1]));
        }
        var scripts = [], sre = /<script[^>]*src\s*=\s*["']([^"']+)["'][^>]*>/gi;
        while ((m = sre.exec(htmlText))) scripts.push(m[1]);
        // the page's own scripts are in the document too (Utils.canReadGameFiles looks at the last one)
        for (var i = 0; i < scripts.length; i++) {
            var el = new HTMLScriptElement();
            el.src = scripts[i];
            body.children.push(el);
            el.parentNode = body;
        }
        for (var j = 0; j < scripts.length; j++) {
            if (!runScript(scripts[j])) console.error('(continuing after the error)');
            runPendingScripts();
            RT.flush();
        }
        booted = true;
        document.readyState = 'interactive';
        document.dispatchEvent(new Event('DOMContentLoaded'));
        document.readyState = 'complete';
        try { global.dispatchEvent(new Event('load')); } catch (e) { report('window.onload', e); }
        // Memory: MV caches up to 10 million pixels of pictures (40 MB) by default, sized for a PC.
        var CACHE_PIXELS = 2500000;
        if (global.ImageCache && ImageCache.limit > CACHE_PIXELS) {
            console.log('Image cache limit ' + ImageCache.limit + ' -> ' + CACHE_PIXELS + ' pixels (3DS memory)');
            ImageCache.limit = CACHE_PIXELS;
        }
        countUpdates();
        logMemoryDetail('page loaded');
        console.log('Page loaded; starting the game loop.');
        RT.flush();
        return true;
    };

    function logMemory() {
        var m = RT.memory(), sf = RT.surfaceStats();
        console.log('memory: JS ' + Math.round(m.jsMalloc / 1024) + ' KB (' + m.jsObjects + ' objects), pictures ' +
            Math.round(sf.bytes / 1024) + ' KB in ' + sf.drawn + ' of ' + sf.count + ' canvases, heap used ' + Math.round(m.heapUsed / 1024) +
            ' KB (' + Math.round(m.heapFree / 1024) + ' KB of it free gaps), big blocks ' + Math.round(m.pagesMapped / 1024) +
            ' KB, app free ' + Math.round(m.appFree / 1024) + ' KB; addresses: heap up to ' + m.heapTop.toString(16) +
            ', big blocks from ' + m.pagesLowest.toString(16) + ', maps refused ' + m.mapsRefused + (sf.imagesDropped ? '; pictures dropped ' + sf.imagesDropped + ' (' +
            Math.round(sf.imagesDroppedBytes / 1024) + ' KB), decoded again ' + sf.imagesRedecoded + ' in ' + sf.imagesRedecodeMs + ' ms' : '') +
            (sf.scaledCacheBuilds ? '; scaled copies ' + Math.round(sf.scaledCacheBytes / 1024) + ' KB, used ' + sf.scaledCacheHits + ' times, made ' + sf.scaledCacheBuilds : '') +
            '; shapes made ' + m.shapesMade + ', prototype changes ' + m.protoChanges);
    }
    RT.logMemory = logMemory;
    // what the JS heap and the pictures are made of
    function logMemoryDetail(label) {
        var m = RT.memory(), k = function (n) { return Math.round(n / 1024) + ' KB'; };
        console.log('memory detail (' + label + '): strings ' + k(m.jsStrings) + ' in ' + m.strCount + ', objects ' + k(m.objSize) +
            ' + properties ' + k(m.propSize) + ' + shapes ' + k(m.shapeSize) + ', atoms ' + k(m.atomSize) + ', functions ' +
            m.funcCount + ': ' + k(m.funcSize) + ' + code ' + k(m.funcCode) + ' + line tables ' + k(m.pc2line) +
            ', arrays ' + m.arrays + ' (' + m.arrayElems + ' elements), binary ' + k(m.binarySize));
        var sf = RT.surfaceStats(200 * 1024);
        console.log('pictures over 200 KB (' + label + '): ' + sf.big.join(' '));
        RT.flush();
    }
    RT.logMemoryDetail = logMemoryDetail;
    var lowMemoryReported = false;

    // ---- the frame -----------------------------------------------------------------------------------
    var frameNo = 0, lastShown = -1, shots = 0, lastScene = null;
    var sceneGcAt = -1;
    var lastMemoryLog = 0;
    var perf = { start: RT.now(), frames: 0, loads: 0, timers: 0, game: 0, screen: 0, updates: 0 };
    RT.screenshotEvery = 0;            // boot.js may set this (frames between screenshots, for testing)
    RT.onFrame = null;
    global.__rtFrame = function () {
        frameNo++;
        var shownCanvas = global.Graphics && global.Graphics._canvas;
        updateInput(RT.autoInput ? RT.autoInput(frameNo) : 0, shownCanvas && shownCanvas._surface);
        // queued loads (file reads, image decodes)
        var t0 = RT.now(), ntasks = 0;
        while (tasks.length) {
            var task = tasks.shift(), ts = RT.now();
            try { task(); } catch (e) { report('a queued task', e); }
            ntasks++;
            var took = RT.now() - ts;
            if (took > 200) console.log('slow load: ' + (task.what || '?') + ' took ' + Math.round(took) + ' ms');
            if (RT.now() - t0 > 50 && tasks.length) break;   // the rest next frame
        }
        var tTasks = RT.now() - t0;
        // timers
        var t1 = RT.now();
        var now = realNow();
        var due = timers.filter(function (tm) { return tm.at <= now; });
        for (var i = 0; i < due.length; i++) {
            var tm = due[i];
            if (timers.indexOf(tm) < 0) continue;
            if (tm.repeat) tm.at = now + Math.max(tm.ms, 1);
            else timers.splice(timers.indexOf(tm), 1);
            try {
                if (typeof tm.fn === 'function') tm.fn.apply(global, tm.args);
                else (0, eval)(String(tm.fn));
            } catch (e) { report('a timer', e); }
        }
        // animation frames
        var t2 = RT.now();
        var list = rafs;
        rafs = [];
        var stamp = clockForFrame();
        for (var j = 0; j < list.length; j++) {
            try { list[j].fn(stamp); } catch (e) { report('an animation frame', e); }
        }
        if (list.length) catchUpAfterFrame(RT.now() - t2);
        perf.updates += CU.updates;
        // show the game canvas when it changed
        var t3 = RT.now();
        var screenCanvas = global.Graphics && global.Graphics._canvas;
        if (screenCanvas && screenCanvas._surface) {
            var v = screenCanvas._surface.version;
            var again = RT.needPresent();
            if (v !== lastShown || again) { lastShown = v; RT.present(screenCanvas); }
            var wanted = !!RT.shotWanted;
            RT.shotWanted = false;
            if ((wanted || (RT.screenshotEvery && frameNo % RT.screenshotEvery === 0)) && shots < 40) {
                var path = 'sdmc:/rpgcia/rpgmv3ds/shot' + (++shots) + '.png';
                if (RT.screenshot(screenCanvas, path)) console.log('screenshot ' + path + ' (frame ' + frameNo + ')');
            }
        }
        var t4 = RT.now();
        if (t4 - t0 > 1000)
            console.log('slow frame ' + frameNo + ': ' + Math.round(t4 - t0) + ' ms (loads ' + Math.round(tTasks) + ' ms for ' + ntasks +
                ', timers ' + Math.round(t2 - t1) + ', game update+draw ' + Math.round(t3 - t2) + ', screen ' + Math.round(t4 - t3) + ')' +
                '; drawing: ' + RT.canvasTimes());
        else RT.canvasFrameReset();
        // frame rate every 10 s, with the average frame split
        perf.frames++; perf.loads += tTasks; perf.timers += t2 - t1; perf.game += t3 - t2; perf.screen += t4 - t3;
        if (t4 - perf.start >= 10000) {
            var nf = perf.frames, secs = (t4 - perf.start) / 1000;
            var sc2 = global.SceneManager && SceneManager._scene;
            console.log('fps ' + (nf / secs).toFixed(1) + ' (' + (sc2 && sc2.constructor ? sc2.constructor.name : '?') + '); per frame: game ' +
                (perf.game / nf).toFixed(0) + ' ms, screen ' + (perf.screen / nf).toFixed(0) + ' ms, loads ' + (perf.loads / nf).toFixed(0) +
                ' ms; drawing: ' + RT.canvasPeriod(nf) + (CU.counting ? '; updates per frame ' + (perf.updates / nf).toFixed(1) +
                ' (' + CU.perUpdate.toFixed(0) + ' ms each, allowed ' + Math.round(CU.allowed / (1000 / 60)) + '), game time ' +
                Math.round(100 * CU.gameMs / Math.max(CU.realMs, 1)) + '% of real time' : ''));
            CU.realMs = CU.gameMs = 0;
            perf = { start: t4, frames: 0, loads: 0, timers: 0, game: 0, screen: 0, updates: 0 };
        }
        // name the scene when it changes (progress in logs from the console)
        var sm = global.SceneManager, sc = sm && sm._scene;
        if (sc !== lastScene) {
            lastScene = sc;
            if (sc) {
                var scName = sc.constructor && sc.constructor.name || '?';
                console.log('scene: ' + scName + ' (frame ' + frameNo + ')');
                if (scName !== 'Scene_Boot') RT.loaded();
                // Collect the last scene's windows and pictures (QuickJS doesn't count their pixels, so it
                // wouldn't soon). A few frames later: until the new scene is drawn, pixi's renderer still
                // holds the old one.
                sceneGcAt = frameNo + 3;
                if (RT.canvasSlowReset) RT.canvasSlowReset();
            }
        }
        if (frameNo === sceneGcAt) {
            var before = RT.surfaceStats(), tg = RT.now();
            RT.gc();
            var after = RT.surfaceStats();
            console.log('  scene change GC: canvases ' + Math.round(before.bytes / 1024) + ' -> ' + Math.round(after.bytes / 1024) +
                ' KB, ' + Math.round(RT.now() - tg) + ' ms');
            logMemoryDetail('scene start');
        }
        if (RT.onFrame) RT.onFrame(frameNo);
        if (RT.now() - lastMemoryLog >= 15000) { lastMemoryLog = RT.now(); logMemory(); }
        if (!lowMemoryReported && frameNo % 30 === 0 && RT.memory().appFree < 4 * 1024 * 1024) {
            lowMemoryReported = true;
            logMemoryDetail('memory low');
        }
        localStore._flush();
    };
})(globalThis);
