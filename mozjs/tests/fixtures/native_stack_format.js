(() => {
    const check = (ok, label) => { if (!ok) throw new Error(label); };
    const object = { alias: function getError() { return new Error('λ'); } };
    function Constructor() { return new TypeError('built'); }
    function intentionalEval() {
        return eval('new Error("eval")\n//# sourceURL=inner-λ.js');
    }
    const factories = [
        () => object.alias(),
        () => new Constructor(),
        () => intentionalEval(),
        () => { const e = new Error(); e.name = ''; return e; },
    ];

    // Capture each pair at the same location. One read uses the native
    // formatter and one exposes the structured frames to a custom hook.
    let captured;
    for (const make of factories) {
        for (const limit of [1, 10]) {
            Error.stackTraceLimit = limit;
            let plain;
            for (let i = 0; i < 2; ++i) {
                if (i) {
                    Error.prepareStackTrace = (error, frames) => {
                        captured = frames;
                        return String(error) + frames.map(f => '\n    at ' + f.toString()).join('');
                    };
                } else {
                    delete Error.prepareStackTrace;
                }
                const error = make();
                const text = error.stack;
                check(typeof text === 'string' && text === error.stack, 'cached stack string');
                if (!i) {
                    plain = text;
                } else {
                    check(plain === text, 'default rendering differs from CallSite.toString');
                    check(captured.length && captured.length <= limit, 'frame limit');
                }
            }
        }
    }
    const site = captured[0];
    check(site.getFileName() === 'original-λ.js', 'original filename');
    check(site.getLineNumber() > 0 && site.getColumnNumber() > 0, 'position');
    delete Error.prepareStackTrace;

    // An eval origin comes from the introducing script. Debugger-only
    // guesses for anonymous callbacks are not ECMAScript function names.
    function readOrigin(make, expected) {
        delete Error.prepareStackTrace;
        const marker = 'eval at ' + expected + ' (';
        check(make().stack.split('\n')[1].includes(marker), 'formatted origin for ' + expected);
        Error.prepareStackTrace = (error, frames) => frames;
        const frame = make().stack[0];
        const origin = frame.getEvalOrigin();
        check(frame.isEval() && origin.startsWith(marker), 'origin for ' + expected);
        check(frame.toString().includes(origin), 'structured eval origin');
        delete Error.prepareStackTrace;
    }
    function byArrow() { return [0].map(() => eval('new Error()'))[0]; }
    function byCallback() {
        return [0].map(function () { return eval('new Error()'); })[0];
    }
    function named() { return eval('new Error()'); }
    const inferred = () => eval('new Error()');
    const obj = {
        method() { return eval('new Error()'); },
        get prop() { return eval('new Error()'); }
    };
    readOrigin(byArrow, '<anonymous>');
    readOrigin(byCallback, '<anonymous>');
    readOrigin(named, 'named');
    readOrigin(inferred, 'inferred');
    readOrigin(obj.method, 'method');
    readOrigin(() => obj.prop, 'get prop');

    // Source locations use one-based line/column numbers and a zero-based
    // UTF-16 offset. The digest covers the original UTF-8 source bytes.
    Error.prepareStackTrace = (_, frames) => frames;
    const code = '/*🚀*/\r\n/*🦅*/new Error()';
    const evaluated = eval(code).stack[0];
    check(evaluated.getLineNumber() === 2 && evaluated.getColumnNumber() === 7,
          'Unicode column');
    check(evaluated.getPosition() === code.indexOf('new Error'), 'UTF-16 offset');
    check(evaluated.getEnclosingLineNumber() === 1 &&
          evaluated.getEnclosingColumnNumber() === 1, 'eval script start');
    check(evaluated.getScriptHash() ===
          '4c7ef425476c38912ddb9e08e01e07ed25b4c32bfd37e35ad0b1097c58490c06',
          'SHA-256 of UTF-8 script text with CRLF and astral characters');
    for (const newline of ['\r', '\n', '\r\n', '\u2028', '\u2029']) {
        const text = '/*é⚡*/' + newline + '  function test() {' + newline +
                     '    return new Error();' + newline + '} test()';
        const frame = eval(text).stack[0];
        check(frame.getPosition() === text.indexOf('new Error'), 'offset after line break');
        check(frame.getEnclosingLineNumber() === 2 &&
              frame.getEnclosingColumnNumber() === 3, 'function start');
    }
    const alias = object.alias().stack[0];
    check(alias.toString().startsWith('Object.getError [as alias] ('), 'method alias');
    const normal = obj.method().stack[1];
    check(normal.getFunctionName() === 'method' && normal.getMethodName() === 'method',
          'method identity');
    check(normal.getScriptHash() === alias.getScriptHash(), 'shared script text');
    const example = {
        get title() { return new Error(); },
        [Symbol.iterator]() { return new Error(); }
    };
    check(example.title.stack[0].toString().startsWith('get title ('), 'getter name');
    check(example[Symbol.iterator]().stack[0].toString().startsWith('[Symbol.iterator] ('),
          'computed symbol name');
    example.work = function () { return new Error(); };
    check(example.work().stack[0].toString().startsWith('example.work ('), 'assigned member');
    class Item {}
    Item.prototype.view = function () { return new Error(); };
    check(new Item().view().stack[0].toString().startsWith('Item.view ('), 'prototype member');
    const callback = [0].map(() => new Error().stack)[0];
    check(callback[0].getFunctionName() === null, 'anonymous callback');
    const builtin = callback[1];
    check(builtin.getPosition() === 0 && builtin.getEnclosingLineNumber() === null &&
          builtin.getEnclosingColumnNumber() === null && builtin.getScriptHash() === '',
          'builtin without source');
    const proto = Object.getPrototypeOf(builtin);
    check(proto.constructor.name === 'CallSite' && proto.constructor.prototype === proto,
          'CallSite constructor and prototype');
    for (const invoke of [() => proto.constructor(), () => new proto.constructor()]) {
        let thrown = false;
        try { invoke(); } catch (error) { thrown = error instanceof Error; }
        check(thrown, 'CallSites are created only by stack capture');
    }
    delete Error.prepareStackTrace;

    return site.getScriptNameOrSourceURL() === '__DISPLAY_URL__';
})()
