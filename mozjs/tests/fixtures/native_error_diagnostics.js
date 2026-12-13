(() => {
    'use strict';
    const compact = __COMPACT__;
    const check = (ok, label) => { if (!ok) throw Error(label); };
    const capture = fn => {
        try { fn(); } catch (e) { return e.name + ': ' + e.message; }
        throw Error('operation should throw');
    };
    const expect = (fn, chromium, gecko) => {
        const actual = capture(fn), expected = compact ? chromium : gecko;
        check(actual === expected, JSON.stringify({actual, expected}));
    };
    for (const count of [-2, -1.5, -Infinity, Infinity]) {
        expect(() => 'ab'.repeat(count),
               'RangeError: Invalid count value: ' + count,
               count < 0 ? 'RangeError: repeat count must be non-negative'
                         : 'RangeError: repeat count must be less than infinity and not overflow maximum string size');
        expect(() => new Int16Array(count),
               'RangeError: Invalid typed array length: ' + count,
               'RangeError: invalid array length');
    }
    expect(() => 'a'.repeat(' -2.5 '),
           'RangeError: Invalid count value:  -2.5 ',
           'RangeError: repeat count must be non-negative');
    let conversions = 0;
    const count = {valueOf() { conversions++; return -2.5; },
                   toString() { throw Error('diagnostics must not call toString'); }};
    check(capture(() => 'a'.repeat(count)).startsWith('RangeError: '), 'object repeat count rejects');
    check(conversions === 1, 'repeat converts once');
    check('ab'.repeat(2.9) === 'abab' && 'a'.repeat(NaN) === '' && ''.repeat(10000) === '', 'valid repeat conversion');
    check(new Uint8Array(-0.5).length === 0 && new Uint8Array('2.9').length === 2, 'valid typed array ToIndex');
    const index = {valueOf() { conversions++; return -2.5; }};
    expect(() => new DataView(new ArrayBuffer(8), index),
           'RangeError: invalid or out-of-range index',
           'RangeError: invalid or out-of-range index');
    check(conversions === 2, 'non-typed-array ToIndex converts once');
    for (const method of ['toFixed', 'toExponential']) {
        expect(() => (1)[method](102),
               'RangeError: ' + method + '()' + (method === 'toFixed' ? ' digits' : '') + ' argument must be between 0 and 100',
               'RangeError: precision 102 out of range');
    }
    expect(() => (1).toPrecision(0),
           'RangeError: toPrecision() argument must be between 1 and 100',
           'RangeError: precision 0 out of range');
    check((1).toFixed(2) === '1.00' && (1).toExponential(2) === '1.00e+0' && (1).toPrecision(2) === '1.0', 'valid precision');
    expect(() => new Array(2.5), 'RangeError: Invalid array length', 'RangeError: invalid array length');
    expect(() => { const a = []; a.length = -2; }, 'RangeError: Invalid array length', 'RangeError: invalid array length');
    expect(() => BigInt(-2.5), 'RangeError: The number -2.5 cannot be converted to a BigInt because it is not an integer', "RangeError: -2.5 can't be converted to BigInt because it isn't an integer");
    expect(() => 2n * 3, 'TypeError: Cannot mix BigInt and other types, use explicit conversions', "TypeError: can't convert BigInt to number");
    expect(() => 2n ** 3, 'TypeError: Cannot mix BigInt and other types, use explicit conversions', "TypeError: can't convert BigInt to number");
    check(2n ** 3n === 8n, 'valid BigInt arithmetic');
    expect(() => '' + Symbol('key'), 'TypeError: Cannot convert a Symbol value to a string', "TypeError: can't convert symbol to string");
    expect(() => [].reduceRight((a, b) => a + b), 'TypeError: Reduce of empty array with no initial value', 'TypeError: reduce of empty array with no initial value');
    expect(() => decodeURIComponent('%FF'), 'URIError: URI malformed', 'URIError: malformed URI sequence');
    expect(() => new Date(NaN).toISOString(), 'RangeError: Invalid time value', 'RangeError: invalid date');
    expect(() => 'a'.normalize('other'), 'RangeError: The normalization form should be one of NFC, NFD, NFKC, NFKD.', "RangeError: form must be one of 'NFC', 'NFD', 'NFKC', or 'NFKD'");
    expect(() => new Intl.DateTimeFormat('en-'), 'RangeError: Invalid language tag: en-', 'RangeError: invalid language tag: "en-"');
    expect(() => new Intl.Locale('en-'), 'RangeError: Incorrect locale information provided', 'RangeError: invalid language tag: "en-"');
    expect(() => new Intl.DateTimeFormat('en_Us'), 'RangeError: Incorrect locale information provided', 'RangeError: invalid language tag: "en_Us"');
    let symbolicWeakKeys = false;
    try { new WeakMap().set(Symbol(), 1); symbolicWeakKeys = true; } catch (_) {}
    expect(() => new WeakMap().set(2, 0), 'TypeError: Invalid value used as weak map key',
           'TypeError: WeakMap key 2 must be an object' + (symbolicWeakKeys ? ' or an unregistered symbol' : ''));
    expect(() => { const fixed = 1; fixed = 2; }, 'TypeError: Assignment to constant variable.', "TypeError: invalid assignment to const 'fixed'");
    expect(() => 1 instanceof null, "TypeError: Right-hand side of 'instanceof' is not an object", "TypeError: invalid 'instanceof' operand null");
    expect(() => new Proxy(2, {}), 'TypeError: Cannot create proxy with a non-object as target or handler', 'TypeError: `target` argument of Proxy must be an object, got the number 2');
    expect(() => new Proxy({}, null), 'TypeError: Cannot create proxy with a non-object as target or handler', 'TypeError: `handler` argument of Proxy must be an object, got null');
    expect(() => null['different key'], "TypeError: Cannot read properties of null (reading 'different key')", 'TypeError: can\'t access property "different key" of null');
    expect(() => undefined[42], "TypeError: Cannot read properties of undefined (reading '42')", "TypeError: can't access property 42 of undefined");
    expect(() => undefined[Symbol('named')], "TypeError: Cannot read properties of undefined (reading 'Symbol(named)')", 'TypeError: can\'t access property Symbol("named") of undefined');
    expect(() => Object.defineProperty(2, 'x', {}), 'TypeError: Object.defineProperty called on non-object', 'TypeError: 2 is not a non-null object');
    expect(() => Reflect.defineProperty(null, 'x', {}), 'TypeError: Reflect.defineProperty called on non-object', 'TypeError: null is not a non-null object');
    expect(() => Object.defineProperty({}, 'x', 2), 'TypeError: Property descriptor must be an object, got 2', 'TypeError: Property descriptor must be an object, got 2');
    const Original = class {};
    Object.defineProperty(Original, 'name', {get() { throw Error('public name getter must not run'); }});
    expect(() => Original(), "TypeError: Class constructor Original cannot be invoked without 'new'", "TypeError: class constructors must be invoked with 'new'");
    expect(() => (class {})(), "TypeError: Class constructors cannot be invoked without 'new'", "TypeError: class constructors must be invoked with 'new'");
    expect(() => new (class extends null {})(), 'TypeError: Super constructor null of anonymous class is not a constructor', 'TypeError: super is not a constructor');
    expect(() => { class Child extends null {}; new Child(); }, 'TypeError: Super constructor null of Child is not a constructor', 'TypeError: super is not a constructor');
    expect(() => new (() => {})(), 'TypeError: (intermediate value) is not a constructor', 'TypeError: () => {} is not a constructor');
    expect(() => 'key' in 2, "TypeError: Cannot use 'in' operator to search for 'key' in 2", "TypeError: right-hand side of 'in' should be an object, got number");
    expect(() => 'key' in 'text', "TypeError: Cannot use 'in' operator to search for 'key' in text", "TypeError: cannot use 'in' operator to search for \"key\" in \"text\"");
    expect(() => { const [x] = null; }, 'TypeError: null is not iterable', "TypeError: can't access property Symbol.iterator of null");
    expect(() => undefined[Symbol.iterator], 'TypeError: undefined is not iterable (cannot read property Symbol(Symbol.iterator))', "TypeError: can't access property Symbol.iterator of undefined");
    expect(() => new RegExp('(', 'ig'), 'SyntaxError: Invalid regular expression: /(/gi: Unterminated group', 'SyntaxError: unterminated parenthetical');
    expect(() => new RegExp('[z-a]'), 'SyntaxError: Invalid regular expression: /[z-a]/: Range out of order in character class', 'SyntaxError: invalid range in character class');
    expect(() => new RegExp('text', 'zgi'), "SyntaxError: Invalid flags supplied to RegExp constructor 'zgi'", 'SyntaxError: invalid regular expression flag z');
    expect(() => new RegExp('text', 'ii'), "SyntaxError: Invalid flags supplied to RegExp constructor 'ii'", 'SyntaxError: invalid regular expression flag i');
    check(new RegExp('a', 'ig').test('A'), 'valid native regexp');
    // Frontend diagnostics use the same policy before construction for a
    // realm-local dynamic compilation, including expressions beyond the probe.
    expect(() => new Function('return 8identifier'), 'SyntaxError: Invalid or unexpected token', 'SyntaxError: identifier starts immediately after numeric literal');
    expect(() => JSON.parse(''), 'SyntaxError: Unexpected end of JSON input', 'SyntaxError: JSON.parse: unexpected end of data at line 1 column 1 of the JSON data');
    expect(() => JSON.parse('{\n  '), "SyntaxError: Expected property name or '}' in JSON at position 4 (line 2 column 3)", 'SyntaxError: JSON.parse: end of data while reading object contents at line 2 column 3 of the JSON data');
    expect(() => JSON.parse('{"different":2, }'), 'SyntaxError: Expected double-quoted property name in JSON at position 16 (line 1 column 17)', 'SyntaxError: JSON.parse: expected double-quoted property name at line 1 column 17 of the JSON data');
    expect(() => JSON.parse('[1,,2]'), 'SyntaxError: Unexpected token \',\', "[1,,2]" is not valid JSON', 'SyntaxError: JSON.parse: unexpected character at line 1 column 4 of the JSON data');
    expect(() => JSON.parse('["あ",]'), 'SyntaxError: Unexpected token \']\', "["あ",]" is not valid JSON', 'SyntaxError: JSON.parse: unexpected character at line 1 column 6 of the JSON data');
    expect(() => JSON.parse(' '.repeat(20) + '?' + ' '.repeat(20)), 'SyntaxError: Unexpected token \'?\', ..."          ?         "... is not valid JSON', 'SyntaxError: JSON.parse: unexpected character at line 1 column 21 of the JSON data');
    expect(() => JSON.parse('[2'), "SyntaxError: Expected ',' or ']' after array element in JSON at position 2 (line 1 column 3)", "SyntaxError: JSON.parse: end of data when ',' or ']' was expected at line 1 column 3 of the JSON data");
    expect(() => JSON.parse('2 3'), 'SyntaxError: Unexpected non-whitespace character after JSON at position 2 (line 1 column 3)', 'SyntaxError: JSON.parse: unexpected non-whitespace character after JSON data at line 1 column 3 of the JSON data');
    check(JSON.parse('{"x":[1,true,null]}').x[1] === true, 'valid native parser');
    expect(() => JSON.parse('[012]'),
           'SyntaxError: Unexpected number in JSON at position 2 (line 1 column 3)',
           "SyntaxError: JSON.parse: expected ',' or ']' after array element at line 1 column 3 of the JSON data");
    expect(() => JSON.parse('3e-'),
           'SyntaxError: Exponent part is missing a number in JSON at position 3 (line 1 column 4)',
           'SyntaxError: JSON.parse: missing digits after exponent sign at line 1 column 4 of the JSON data');
    expect(() => JSON.parse('2.'),
           'SyntaxError: Unterminated fractional number in JSON at position 2 (line 1 column 3)',
           'SyntaxError: JSON.parse: missing digits after decimal point at line 1 column 3 of the JSON data');
    expect(() => JSON.parse('"a\\u23'),
           'SyntaxError: Bad Unicode escape in JSON at position 6 (line 1 column 7)',
           'SyntaxError: JSON.parse: bad Unicode escape at line 1 column 7 of the JSON data');
    expect(() => JSON.parse('"\uD83D\uDE00\\q"'),
           'SyntaxError: Bad escaped character in JSON at position 4 (line 1 column 5)',
           'SyntaxError: JSON.parse: bad escaped character at line 1 column 5 of the JSON data');
    expect(() => JSON.parse('tru'),
           'SyntaxError: Unexpected end of JSON input',
           'SyntaxError: JSON.parse: unexpected keyword at line 1 column 1 of the JSON data');
    expect(() => JSON.parse('turn'),
           'SyntaxError: Unexpected token \'u\', "turn" is not valid JSON',
           'SyntaxError: JSON.parse: unexpected keyword at line 1 column 1 of the JSON data');
    let jsonConversions = 0;
    expect(() => JSON.parse({toString() { jsonConversions++; return "undefined"; }}),
           'SyntaxError: "undefined" is not valid JSON',
           'SyntaxError: JSON.parse: unexpected character at line 1 column 1 of the JSON data');
    check(jsonConversions === 1, 'JSON conversion must only run once');
    check(JSON.parse('[0,-0,1.22e+2]')[2] === 122, 'valid numbers');
    for (const [text, canonical] of [
        ['2016-02-29t05:27:22.700z', '2016-02-29T05:27:22.700Z'],
        ['2018-01-01t17:32-0300', '2018-01-01T17:32-03:00'],
        ['10 2 UTC', '2001-10-02T00:00Z'],
        ['9 28', '2001-09-28T00:00'],
        ['1980 12', '1980-12-01T00:00'],
        ['2017-02 05:27:22.7-0330', '2017-02-01T08:57:22.700Z'],
    ]) {
        const ms = Date.parse(text);
        check(compact ? ms === Date.parse(canonical) : Number.isNaN(ms), 'parse ' + text);
        check(Object.is(new Date(text).getTime(), ms), 'constructor ' + text);
    }
    check(Date.parse('-000000-01-02') === new Date(compact ? 2001 : 2000, 0, 2).getTime(),
          'invalid expanded year and legacy month/day');
    for (const invalid of ['13 7', '4 32', '2023-01-01t24:01z']) {
        check(Number.isNaN(Date.parse(invalid)), 'invalid date ' + invalid);
    }
    for (const [value, base, chrome, firefox] of [
        [1.23456789e22, 36, '20dgohwn51sw000', '20dgohwn51t9wxs'],
        [9007199254740994, 3, '1121202011211211122211100012101111', '1121202011211211122211100012101121'],
        [255.5, 7, '513.33333333333333334', '513.33333333333333333'],
        [1 - 2 ** -53, 3, '0.' + '2'.repeat(33), '0.' + '2'.repeat(33) + '1'],
    ]) {
        const expected = compact ? chrome : firefox;
        check(value.toString(base) === expected, 'radix ' + base);
        check((-value).toString(base) === '-' + expected, 'negative radix ' + base);
        check(value.toString(base) === expected, 'cached radix ' + base);
    }
    check(Number.MIN_VALUE.toString(2) === '0.' + '0'.repeat(1073) + '1', 'smallest binary fraction');
    check((-Number.MAX_VALUE).toString(2) === '-' + '1'.repeat(53) + '0'.repeat(971), 'largest integer');
    check((-0).toString(16) === '0' && (Infinity).toString(2) === 'Infinity', 'special numbers');
    check((3.5).toString(2.9) === '11.1' && (1.5).toString() === '1.5', 'base coercion and default');
    for (const receiver of [123, 123n]) {
        let calls = 0;
        expect(() => receiver.toString({valueOf() { ++calls; return 37; }}),
               'RangeError: toString() radix argument must be between 2 and 36',
               'RangeError: radix must be an integer at least 2 and no greater than 36');
        check(calls === 1, 'convert radix once');
    }
    for (const divide of [() => 7n / 0n, () => -4n % 0n]) {
        expect(divide, 'RangeError: Division by zero', 'RangeError: BigInt division by zero');
    }
    if (typeof WebAssembly === 'object') {
        for (const kind of ['Memory', 'Table']) {
            const ctor = WebAssembly[kind];
            const prefix = 'WebAssembly.' + kind + "(): Property '";
            let initialReads = 0, maximumReads = 0;
            expect(() => new ctor({
                element: 'anyfunc',
                get initial() { ++initialReads; return 23; },
                get maximum() { ++maximumReads; return 7; }
            }), 'RangeError: ' + prefix + "maximum': value 7 is below the lower bound 17",
                'RangeError: initial ' + kind + ' size cannot be greater than maximum');
            check(initialReads === 1 && maximumReads === 1, 'read each limit once');
            expect(() => new ctor({element: 'anyfunc', initial: -3}),
                   'TypeError: ' + prefix + "initial' must be non-negative",
                   'TypeError: bad ' + kind + ' initial size');
            const sentinel = new Error('descriptor getter');
            let thrown;
            try { new ctor({element: 'anyfunc', get initial() { throw sentinel; }}); }
            catch (e) { thrown = e; }
            check(thrown === sentinel, 'propagate getter exceptions');
        }
        expect(() => new WebAssembly.Memory({initial: 65537}),
               "RangeError: WebAssembly.Memory(): Property 'initial': value 65537 is above the upper bound 65536",
               'RangeError: bad Memory initial size');
        expect(() => new WebAssembly.Memory({initial: 0, maximum: 65537}),
               "RangeError: WebAssembly.Memory(): Property 'maximum': value 65537 is above the upper bound 65536",
               'RangeError: bad Memory maximum size');
        check(new WebAssembly.Memory({initial: 0, maximum: 65536}).buffer.byteLength === 0,
              'valid maximum does not allocate the maximum');
        // Two imports of type () => void, one from "a" and one from "b".
        const module = new WebAssembly.Module(new Uint8Array([
            0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0,
            2, 13, 2, 1, 97, 1, 102, 0, 0, 1, 98, 1, 102, 0, 0
        ]));
        let moduleReads = 0;
        expect(() => new WebAssembly.Instance(module, {
            a: {f() {}}, get b() { ++moduleReads; return null; }
        }), 'TypeError: WebAssembly.Instance(): Import #1 "b": module is not an object or function',
            "TypeError: import object field 'b' is not an Object");
        check(moduleReads === 1, 'read module once');
        check(new WebAssembly.Instance(module, {a: {f() {}}, b: {f() {}}}) instanceof WebAssembly.Instance,
              'valid imports');
    }
    return true;
})()
