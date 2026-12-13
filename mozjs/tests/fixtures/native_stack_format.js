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
    return site.getScriptNameOrSourceURL() === '__DISPLAY_URL__';
})()
