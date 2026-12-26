// What Chrome 158 tells the error handlers of a page: a script's name and text,
// and the message, URL and position. PAGE is for code that has no name; there the
// event has the address of the page. Recorded without DevTools, which change the
// positions. Evaluates to true, or to a list of what this realm does differently.
(() => {
  const programs = [
 [
  "",
  "\n  throw 5",
  "Uncaught 5 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw NaN",
  "Uncaught NaN | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw -0",
  "Uncaught 0 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw 'abc'",
  "Uncaught abc | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw ''",
  "Uncaught  | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw 'a\\nb'",
  "Uncaught a\nb | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw null",
  "Uncaught null | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw undefined",
  "Uncaught undefined | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw true",
  "Uncaught true | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw 10n",
  "Uncaught 10 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Symbol('q')",
  "Uncaught Symbol(q) | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Symbol()",
  "Uncaught Symbol() | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {}",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {a:1}",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw [1,2]",
  "Uncaught 1,2 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw []",
  "Uncaught  | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw function ff(){}",
  "Uncaught function ff(){} | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw ()=>1",
  "Uncaught ()=>1 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw class KK{}",
  "Uncaught class KK{} | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Date(0)",
  "Uncaught Thu Jan 01 1970 01:00:00 GMT+0100 (Greenwich Mean Time) | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw /r/g",
  "Uncaught /r/g | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Map",
  "Uncaught [object Map] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Promise.resolve()",
  "Uncaught [object Promise] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.create(null)",
  "Uncaught exception | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {toString(){return 'TS'}}",
  "Uncaught TS | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {toString(){throw 1}}",
  "Uncaught exception | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {message:'m'}",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {name:'N',message:'m'}",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {stack:'s'}",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new (class QQ{})",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new (class QQ{toString(){return 'qq'}})",
  "Uncaught qq | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {[Symbol.toStringTag]:'TT'}",
  "Uncaught [object TT] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Proxy({},{})",
  "Uncaught #<Object> | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Proxy(new Error('pe'),{})",
  "Uncaught Error: pe | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new ArrayBuffer(1)",
  "Uncaught [object ArrayBuffer] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Number(3)",
  "Uncaught 3 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new String('s2')",
  "Uncaught s2 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Error('x')",
  "Uncaught Error: x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Error",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{name:'NN'})",
  "Uncaught NN: x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{name:''})",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{message:'changed'})",
  "Uncaught Error: changed | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{message:{a:1}})",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{toString(){return 'own'}})",
  "Uncaught Error: x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new (class EE extends Error{})('y')",
  "Uncaught Error: y | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new (class EE extends Error{get name(){return 'GN'}})('y')",
  "Uncaught y | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new (class EE extends Error{constructor(m){super(m);this.name='CN'}})('y')",
  "Uncaught CN: y | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.create(new Error('proto'))",
  "Uncaught Error: proto | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Error('l1\\nl2')",
  "Uncaught Error: l1\nl2 | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new TypeError('t')",
  "Uncaught TypeError: t | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new AggregateError([1],'ag')",
  "Uncaught AggregateError: ag | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new SuppressedError(1,2,'su')",
  "Uncaught SuppressedError: su | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new EvalError('e')",
  "Uncaught EvalError: e | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Error('c',{cause:1})",
  "Uncaught Error: c | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new WebAssembly.RuntimeError('wr')",
  "Uncaught RuntimeError: wr | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new WebAssembly.Exception(new WebAssembly.Tag({parameters:[]}),[])",
  "Uncaught [object WebAssembly.Exception] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.freeze(new Error('fz'))",
  "Uncaught Error: fz | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (()=>{const e=new Error('ns');delete e.stack;return e})()",
  "Uncaught Error: ns | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{stack:'custom'})",
  "Uncaught Error: x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (globalThis.__re=globalThis.__re||new Error(\"re\"))",
  "Uncaught Error: re | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw JSON.parse('{\"message\":\"jm\",\"stack\":\"js\"}')",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\nzz1",
  "Uncaught ReferenceError: zz1 is not defined | PAGE | 2:1"
 ],
 [
  "https://example.test/a.js",
  "\nzz1",
  "Uncaught ReferenceError: zz1 is not defined | https://example.test/a.js | 2:1"
 ],
 [
  "",
  "\n(void 0)()",
  "Uncaught TypeError: (void 0) is not a function | PAGE | 2:9"
 ],
 [
  "https://example.test/a.js",
  "\n(void 0)()",
  "Uncaught TypeError: (void 0) is not a function | https://example.test/a.js | 2:9"
 ],
 [
  "",
  "\nzz1()",
  "Uncaught ReferenceError: zz1 is not defined | PAGE | 2:1"
 ],
 [
  "https://example.test/a.js",
  "\nzz1()",
  "Uncaught ReferenceError: zz1 is not defined | https://example.test/a.js | 2:1"
 ],
 [
  "",
  "\nnull.x",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:6"
 ],
 [
  "https://example.test/a.js",
  "\nnull.x",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/a.js | 2:6"
 ],
 [
  "",
  "\nfunction a1(){b1()}\nfunction b1(){\n    null.q}\na1()",
  "Uncaught TypeError: Cannot read properties of null (reading 'q') | PAGE | 4:10"
 ],
 [
  "https://example.test/a.js",
  "\nfunction a1(){b1()}\nfunction b1(){\n    null.q}\na1()",
  "Uncaught TypeError: Cannot read properties of null (reading 'q') | https://example.test/a.js | 4:10"
 ],
 [
  "",
  "\nJSON.parse('{\\n  \"a\": x}')",
  "Uncaught SyntaxError: Unexpected token 'x', \"{\n  \"a\": x}\" is not valid JSON | PAGE | 2:8"
 ],
 [
  "https://example.test/a.js",
  "\nJSON.parse('{\\n  \"a\": x}')",
  "Uncaught SyntaxError: Unexpected token 'x', \"{\n  \"a\": x}\" is not valid JSON | PAGE | 2:8"
 ],
 [
  "",
  "\nJSON.parse('')",
  "Uncaught SyntaxError: Unexpected end of JSON input | PAGE | 1:1"
 ],
 [
  "https://example.test/a.js",
  "\nJSON.parse('')",
  "Uncaught SyntaxError: Unexpected end of JSON input | PAGE | 1:1"
 ],
 [
  "",
  "\nJSON.parse('{\"a\":1,}')",
  "Uncaught SyntaxError: Expected double-quoted property name in JSON at position 7 (line 1 column 8) | PAGE | 1:8"
 ],
 [
  "https://example.test/a.js",
  "\nJSON.parse('{\"a\":1,}')",
  "Uncaught SyntaxError: Expected double-quoted property name in JSON at position 7 (line 1 column 8) | PAGE | 1:8"
 ],
 [
  "",
  "\neval('a b')",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "https://example.test/a.js",
  "\neval('a b')",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "\neval('\\n null.x')",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:7"
 ],
 [
  "https://example.test/a.js",
  "\neval('\\n null.x')",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:7"
 ],
 [
  "",
  "\n(0,eval)('\\n null.x')",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:7"
 ],
 [
  "https://example.test/a.js",
  "\n(0,eval)('\\n null.x')",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:7"
 ],
 [
  "",
  "\nnew Function('null.x')()",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 3:6"
 ],
 [
  "https://example.test/a.js",
  "\nnew Function('null.x')()",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 3:6"
 ],
 [
  "",
  "\nnew Function('a b')",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 3:3"
 ],
 [
  "https://example.test/a.js",
  "\nnew Function('a b')",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 3:3"
 ],
 [
  "",
  "\n[1,2].sort(()=>{throw new Error(\"s\")})",
  "Uncaught Error: s | PAGE | 2:17"
 ],
 [
  "https://example.test/a.js",
  "\n[1,2].sort(()=>{throw new Error(\"s\")})",
  "Uncaught Error: s | https://example.test/a.js | 2:17"
 ],
 [
  "",
  "\nnew Array(-1)",
  "Uncaught RangeError: Invalid array length | PAGE | 2:1"
 ],
 [
  "https://example.test/a.js",
  "\nnew Array(-1)",
  "Uncaught RangeError: Invalid array length | https://example.test/a.js | 2:1"
 ],
 [
  "",
  "\ndecodeURIComponent('%')",
  "Uncaught URIError: URI malformed | PAGE | 2:1"
 ],
 [
  "https://example.test/a.js",
  "\ndecodeURIComponent('%')",
  "Uncaught URIError: URI malformed | https://example.test/a.js | 2:1"
 ],
 [
  "",
  "\nnew RegExp('(')",
  "Uncaught SyntaxError: Invalid regular expression: /(/: Unterminated group | PAGE | 2:1"
 ],
 [
  "https://example.test/a.js",
  "\nnew RegExp('(')",
  "Uncaught SyntaxError: Invalid regular expression: /(/: Unterminated group | https://example.test/a.js | 2:1"
 ],
 [
  "",
  "\n(function r(){r()})()",
  "Uncaught RangeError: Maximum call stack size exceeded | PAGE | 2:12"
 ],
 [
  "https://example.test/a.js",
  "\n(function r(){r()})()",
  "Uncaught RangeError: Maximum call stack size exceeded | https://example.test/a.js | 2:12"
 ],
 [
  "",
  "\nnew WebAssembly.Module(new Uint8Array([1,2,3,4]))",
  "Uncaught CompileError: WebAssembly.Module(): expected magic word 00 61 73 6d, found 01 02 03 04 @+0 | PAGE | 2:1"
 ],
 [
  "https://example.test/a.js",
  "\nnew WebAssembly.Module(new Uint8Array([1,2,3,4]))",
  "Uncaught CompileError: WebAssembly.Module(): expected magic word 00 61 73 6d, found 01 02 03 04 @+0 | https://example.test/a.js | 2:1"
 ],
 [
  "",
  "\neval('\\n null.x//# sourceURL=named.js')",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | named.js | 2:7"
 ],
 [
  "https://example.test/a.js",
  "\neval('\\n null.x//# sourceURL=named.js')",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | named.js | 2:7"
 ],
 [
  "",
  "\neval('\\n a b//# sourceURL=named.js')",
  "Uncaught SyntaxError: Unexpected identifier 'b' | named.js | 2:4"
 ],
 [
  "https://example.test/a.js",
  "\neval('\\n a b//# sourceURL=named.js')",
  "Uncaught SyntaxError: Unexpected identifier 'b' | named.js | 2:4"
 ],
 [
  "",
  "\n''+Symbol()",
  "Uncaught TypeError: Cannot convert a Symbol value to a string | PAGE | 2:3"
 ],
 [
  "https://example.test/a.js",
  "\n''+Symbol()",
  "Uncaught TypeError: Cannot convert a Symbol value to a string | https://example.test/a.js | 2:3"
 ],
 [
  "",
  "\nclass A extends B2{}",
  "Uncaught ReferenceError: B2 is not defined | PAGE | 2:17"
 ],
 [
  "https://example.test/a.js",
  "\nclass A extends B2{}",
  "Uncaught SyntaxError: Identifier 'A' has already been declared | https://example.test/a.js | 1:1"
 ],
 [
  "",
  "\nt1;let t1",
  "Uncaught ReferenceError: Cannot access 't1' before initialization | PAGE | 2:1"
 ],
 [
  "https://example.test/a.js",
  "\nt1;let t1",
  "Uncaught SyntaxError: Identifier 't1' has already been declared | https://example.test/a.js | 1:1"
 ],
 [
  "",
  "\nconst c1=1;c1=2",
  "Uncaught TypeError: Assignment to constant variable. | PAGE | 2:14"
 ],
 [
  "https://example.test/a.js",
  "\nconst c1=1;c1=2",
  "Uncaught SyntaxError: Identifier 'c1' has already been declared | https://example.test/a.js | 1:1"
 ],
 [
  "",
  "\n({get g(){null.z}}).g",
  "Uncaught TypeError: Cannot read properties of null (reading 'z') | PAGE | 2:16"
 ],
 [
  "https://example.test/a.js",
  "\n({get g(){null.z}}).g",
  "Uncaught TypeError: Cannot read properties of null (reading 'z') | https://example.test/a.js | 2:16"
 ],
 [
  "",
  "\nnew Proxy({},{get(){null.p}}).q",
  "Uncaught TypeError: Cannot read properties of null (reading 'p') | PAGE | 2:26"
 ],
 [
  "https://example.test/a.js",
  "\nnew Proxy({},{get(){null.p}}).q",
  "Uncaught TypeError: Cannot read properties of null (reading 'p') | https://example.test/a.js | 2:26"
 ],
 [
  "",
  "\n[...{}]",
  "Uncaught TypeError: {} is not iterable | PAGE | 2:5"
 ],
 [
  "https://example.test/a.js",
  "\n[...{}]",
  "Uncaught TypeError: {} is not iterable | https://example.test/a.js | 2:5"
 ],
 [
  "",
  "\nvar {a}=null",
  "Uncaught TypeError: Cannot destructure property 'a' of 'null' as it is null. | PAGE | 2:6"
 ],
 [
  "https://example.test/a.js",
  "\nvar {a}=null",
  "Uncaught TypeError: Cannot destructure property 'a' of 'null' as it is null. | https://example.test/a.js | 2:6"
 ],
 [
  "",
  "\n(function*(){null.g})().next()",
  "Uncaught TypeError: Cannot read properties of null (reading 'g') | PAGE | 2:19"
 ],
 [
  "https://example.test/a.js",
  "\n(function*(){null.g})().next()",
  "Uncaught TypeError: Cannot read properties of null (reading 'g') | https://example.test/a.js | 2:19"
 ],
 [
  "",
  "\n(()=>null.w)()",
  "Uncaught TypeError: Cannot read properties of null (reading 'w') | PAGE | 2:11"
 ],
 [
  "https://example.test/a.js",
  "\n(()=>null.w)()",
  "Uncaught TypeError: Cannot read properties of null (reading 'w') | https://example.test/a.js | 2:11"
 ],
 [
  "",
  "\n     1;    null  .  x",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:21"
 ],
 [
  "https://example.test/a.js",
  "\n     1;    null  .  x",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/a.js | 2:21"
 ],
 [
  "https://example.test/a.js",
  "a b",
  "Uncaught SyntaxError: Unexpected identifier 'b' | https://example.test/a.js | 1:3"
 ],
 [
  "https://example.test/a.js",
  "\n\n  a b",
  "Uncaught SyntaxError: Unexpected identifier 'b' | https://example.test/a.js | 3:5"
 ],
 [
  "https://example.test/a.js",
  "'abc",
  "Uncaught SyntaxError: Invalid or unexpected token | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "`abc",
  "Uncaught SyntaxError: Unexpected end of input | https://example.test/a.js | 1:5"
 ],
 [
  "https://example.test/a.js",
  "/*",
  "Uncaught SyntaxError: Invalid or unexpected token | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "<!DOCTYPE html><html></html>",
  "Uncaught SyntaxError: Unexpected token '<' | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "function f(){",
  "Uncaught SyntaxError: Unexpected end of input | https://example.test/a.js | 1:14"
 ],
 [
  "https://example.test/a.js",
  "'use strict';with(1){}",
  "Uncaught SyntaxError: Strict mode code may not include a with statement | https://example.test/a.js | 1:14"
 ],
 [
  "https://example.test/a.js",
  "return 1",
  "Uncaught SyntaxError: Illegal return statement | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "await 1",
  "Uncaught SyntaxError: await is only valid in async functions and the top level bodies of modules | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "import 1",
  "Uncaught SyntaxError: Cannot use import statement outside a module | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "import x from 'y'",
  "Uncaught SyntaxError: Cannot use import statement outside a module | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "/(/",
  "Uncaught SyntaxError: Invalid regular expression: /(/: Unterminated group | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "1a",
  "Uncaught SyntaxError: Invalid or unexpected token | https://example.test/a.js | 1:1"
 ],
 [
  "https://example.test/a.js",
  "'\\u{'",
  "Uncaught SyntaxError: Invalid Unicode escape sequence | https://example.test/a.js | 1:5"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{name:undefined})",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{name:null})",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{name:5})",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{name:{}})",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{name:Symbol('s')})",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.defineProperty(new Error('x'),'name',{get(){return 'G'}})",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{message:undefined})",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{message:null})",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{message:5})",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.assign(new Error('x'),{message:''})",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.defineProperty(new Error('x'),'message',{get(){return 'G'}})",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (()=>{const e=new Error('x');delete e.message;return e})()",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.setPrototypeOf(new Error,{message:'pm',name:'pn'})",
  "Uncaught pn: pm | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.setPrototypeOf(new Error('x'),null)",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.setPrototypeOf(new Error('x'),new Proxy({},{get(){return 'px'}}))",
  "Uncaught x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new (class E3 extends Error{toString(){return 'Z'}})('x')",
  "Uncaught Error: x | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new (class E3 extends Error{})('')",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new String('')",
  "Uncaught  | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {[Symbol.toPrimitive](h){return 'h:'+h}}",
  "Uncaught h:string | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {[Symbol.toPrimitive](){throw new Error('in')}}",
  "Uncaught exception | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {valueOf(){return 'vo'}}",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw {toString:null,valueOf:null}",
  "Uncaught exception | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw [1,[2,3],null]",
  "Uncaught 1,2,3, | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (()=>{try{JSON.parse('{x')}catch(e){return e}})()",
  "Uncaught SyntaxError: Expected property name or '}' in JSON at position 1 (line 1 column 2) | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (()=>{try{(0,eval)('\\n\\n a b')}catch(e){return e}})()",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (()=>{try{new RegExp('(')}catch(e){return e}})()",
  "Uncaught SyntaxError: Invalid regular expression: /(/: Unterminated group | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Proxy(new Proxy([1],{}),{})",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new Proxy(function pf(){},{})",
  "Uncaught function pf(){} | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (function*(){})()",
  "Uncaught [object Generator] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Symbol.iterator",
  "Uncaught Symbol(Symbol.iterator) | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw 'q'.repeat(3000)",
  "Uncaught qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (()=>{const o={};Error.captureStackTrace(o);return o})()",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw (()=>{const o={name:'cn',message:'cm'};Error.captureStackTrace(o);return o})()",
  "Uncaught [object Object] | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Object.create(Error.prototype)",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw Error.prototype",
  "Uncaught Error | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new AggregateError([new Error('i')])",
  "Uncaught AggregateError | PAGE | 2:3"
 ],
 [
  "",
  "\n  throw new WebAssembly.CompileError('wc')",
  "Uncaught CompileError: wc | PAGE | 2:3"
 ],
 [
  "",
  "\ntry{\n throw 5}finally{\n 1}",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\ntry{\n throw 5}catch(e){\n   throw e}",
  "Uncaught 5 | PAGE | 4:4"
 ],
 [
  "",
  "\ntry{\n null.x}catch(e){\n   throw e}",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 4:4"
 ],
 [
  "",
  "\ntry{\n null.x}finally{\n  1}",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 3:7"
 ],
 [
  "",
  "\n(function*(){\n throw 5})().next()",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nconst g1=(function*(){\n yield 1})();g1.next();g1.throw(5)",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\n+{valueOf(){\n throw 5}}",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\n[1].forEach(()=>{\n throw 5})",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nArray.from({length:1},()=>{\n throw 5})",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nnew Proxy({},{get(){\n throw 5}}).x",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\n'a'.replace(/a/,()=>{\n throw 5})",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nReflect.apply(()=>{\n throw 5})",
  "Uncaught TypeError: CreateListFromArrayLike called on non-object | PAGE | 2:9"
 ],
 [
  "",
  "\nclass S1{static{\n throw 5}}",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nnew (class{a=(()=>{\n throw 5})()})",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\n((a=(()=>{\n throw 5})())=>1)()",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nfor(const x of {[Symbol.iterator](){return {next(){return {value:1}},return(){\n throw 5}}}}){break}",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nfor(const x of {[Symbol.iterator](){return {next(){return {value:1}},return(){\n throw 5}}}}){\n throw 6}",
  "Uncaught 6 | PAGE | 4:2"
 ],
 [
  "",
  "\n((a)=>{\n throw 5})`x`",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nMath.max(...{[Symbol.iterator](){\n throw 5}})",
  "Uncaught 5 | PAGE | 3:2"
 ],
 [
  "",
  "\nconst {a=(()=>{\n throw 5})()}={}",
  "Uncaught SyntaxError: Identifier 'a' has already been declared | PAGE | 1:1"
 ],
 [
  "",
  "\nnew RegExp('a','qq')",
  "Uncaught SyntaxError: Invalid flags supplied to RegExp constructor 'qq' | PAGE | 2:1"
 ],
 [
  "",
  "\neval('/(/')",
  "Uncaught SyntaxError: Invalid regular expression: /(/: Unterminated group | PAGE | 1:1"
 ],
 [
  "",
  "\n'a'.repeat(-1)",
  "Uncaught RangeError: Invalid count value: -1 | PAGE | 2:5"
 ],
 [
  "",
  "\n1n+1",
  "Uncaught TypeError: Cannot mix BigInt and other types, use explicit conversions | PAGE | 2:3"
 ],
 [
  "",
  "\nSymbol()+1",
  "Uncaught TypeError: Cannot convert a Symbol value to a number | PAGE | 2:9"
 ],
 [
  "",
  "\nclass P1{#a;static t(o){o.#a}}P1.t({})",
  "Uncaught TypeError: Cannot read private member #a from an object whose class did not declare it | PAGE | 2:27"
 ],
 [
  "",
  "\n'use strict';zz9=1",
  "Uncaught ReferenceError: zz9 is not defined | PAGE | 2:17"
 ],
 [
  "",
  "\nconst c9=1;c9=2",
  "Uncaught TypeError: Assignment to constant variable. | PAGE | 2:14"
 ],
 [
  "",
  "\n1 instanceof 1",
  "Uncaught TypeError: Right-hand side of 'instanceof' is not an object | PAGE | 2:3"
 ],
 [
  "",
  "\n'a' in 'b'",
  "Uncaught TypeError: Cannot use 'in' operator to search for 'a' in b | PAGE | 2:5"
 ],
 [
  "",
  "\nlet u;u()",
  "Uncaught TypeError: u is not a function | PAGE | 2:7"
 ],
 [
  "",
  "\nlet u2;new u2",
  "Uncaught TypeError: u2 is not a constructor | PAGE | 2:8"
 ],
 [
  "",
  "\n'use strict';delete Object.freeze({a:1}).a",
  "Uncaught TypeError: Cannot delete property 'a' of #<Object> | PAGE | 2:28"
 ],
 [
  "",
  "\nnew WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([0,97,115,109,1,0,0,0,1,4,1,96,0,0,3,2,1,0,7,5,1,1,97,0,0,10,5,1,3,0,0,11]))).exports.a()",
  "Uncaught RuntimeError: unreachable | wasm://wasm/5cc7c8fe | 1:31"
 ],
 [
  "",
  "\nnull.x\n//# sourceURL=ins.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | ins.js | 2:6"
 ],
 [
  "",
  "\nnull.x\n//# sourceURL=http://ex.test/a.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | http://ex.test/a.js | 2:6"
 ],
 [
  "",
  "\nnull.x\n//# sourceURL=a b.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:6"
 ],
 [
  "https://example.test/a.js",
  "\nnull.x\n//# sourceURL=bl.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | bl.js | 2:6"
 ],
 [
  "",
  "\n throw 5\n//# sourceURL=ins.js",
  "Uncaught 5 | ins.js | 2:2"
 ],
 [
  "",
  "\n throw 5\n//# sourceURL=http://ex.test/a.js",
  "Uncaught 5 | http://ex.test/a.js | 2:2"
 ],
 [
  "",
  "\n throw 5\n//# sourceURL=a b.js",
  "Uncaught 5 | PAGE | 2:2"
 ],
 [
  "https://example.test/a.js",
  "\n throw 5\n//# sourceURL=bl.js",
  "Uncaught 5 | bl.js | 2:2"
 ],
 [
  "",
  "\n a b\n//# sourceURL=ins.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | ins.js | 2:4"
 ],
 [
  "",
  "\n a b\n//# sourceURL=http://ex.test/a.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | http://ex.test/a.js | 2:4"
 ],
 [
  "",
  "\n a b\n//# sourceURL=a b.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 2:4"
 ],
 [
  "https://example.test/a.js",
  "\n a b\n//# sourceURL=bl.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | bl.js | 2:4"
 ],
 [
  "",
  "\n throw new Error(\"se\")\n//# sourceURL=ins.js",
  "Uncaught Error: se | ins.js | 2:2"
 ],
 [
  "",
  "\n throw new Error(\"se\")\n//# sourceURL=http://ex.test/a.js",
  "Uncaught Error: se | http://ex.test/a.js | 2:2"
 ],
 [
  "",
  "\n throw new Error(\"se\")\n//# sourceURL=a b.js",
  "Uncaught Error: se | PAGE | 2:2"
 ],
 [
  "https://example.test/a.js",
  "\n throw new Error(\"se\")\n//# sourceURL=bl.js",
  "Uncaught Error: se | bl.js | 2:2"
 ],
 [
  "",
  "\nJSON.parse(\"{y\")\n//# sourceURL=ins.js",
  "Uncaught SyntaxError: Expected property name or '}' in JSON at position 1 (line 1 column 2) | PAGE | 1:2"
 ],
 [
  "",
  "\nJSON.parse(\"{y\")\n//# sourceURL=http://ex.test/a.js",
  "Uncaught SyntaxError: Expected property name or '}' in JSON at position 1 (line 1 column 2) | PAGE | 1:2"
 ],
 [
  "",
  "\nJSON.parse(\"{y\")\n//# sourceURL=a b.js",
  "Uncaught SyntaxError: Expected property name or '}' in JSON at position 1 (line 1 column 2) | PAGE | 1:2"
 ],
 [
  "https://example.test/a.js",
  "\nJSON.parse(\"{y\")\n//# sourceURL=bl.js",
  "Uncaught SyntaxError: Expected property name or '}' in JSON at position 1 (line 1 column 2) | PAGE | 1:2"
 ],
 [
  "",
  "\neval(\"null.y\")\n//# sourceURL=ins.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'y') | PAGE | 1:6"
 ],
 [
  "",
  "\neval(\"null.y\")\n//# sourceURL=http://ex.test/a.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'y') | PAGE | 1:6"
 ],
 [
  "",
  "\neval(\"null.y\")\n//# sourceURL=a b.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'y') | PAGE | 1:6"
 ],
 [
  "https://example.test/a.js",
  "\neval(\"null.y\")\n//# sourceURL=bl.js",
  "Uncaught TypeError: Cannot read properties of null (reading 'y') | PAGE | 1:6"
 ],
 [
  "",
  "\neval(\"a b\")\n//# sourceURL=ins.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "\neval(\"a b\")\n//# sourceURL=http://ex.test/a.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "\neval(\"a b\")\n//# sourceURL=a b.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "https://example.test/a.js",
  "\neval(\"a b\")\n//# sourceURL=bl.js",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "a b//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "//# sourceURL=s1\na b",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 2:3"
 ],
 [
  "",
  "a b\n//# sourceURL=s1\n//# sourceURL=s2",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s2 | 1:3"
 ],
 [
  "",
  "//# sourceURL=s0\na b\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 2:3"
 ],
 [
  "",
  "a b\n//@ sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "a b\n//#  sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL= s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL=s1 ",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL=s1 x",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL='s1'",
  "Uncaught SyntaxError: Unexpected identifier 'b' | 's1' | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL=\"s1\"",
  "Uncaught SyntaxError: Unexpected identifier 'b' | \"s1\" | 1:3"
 ],
 [
  "",
  "a b\n/*# sourceURL=s1 */",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n/*\n//# sourceURL=s1\n*/",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n'//# sourceURL=s1'",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n`\n//# sourceURL=s1\n`",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n/x\\//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n'abc\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n/*\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n`\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b;function f(){\n//# sourceURL=s1\n}",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "function f(){\n//# sourceURL=s0\n}\na b",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s0 | 4:3"
 ],
 [
  "",
  "function f(){\n//# sourceURL=s0\n a b}",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s0 | 3:4"
 ],
 [
  "",
  "a b\n//# sourceURL=s1\nc d;",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL=",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "//# sourceURL=s0\na b\n//# sourceURL=",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 2:3"
 ],
 [
  "",
  "a b\n//# sourceMappingURL=m1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL=http://x.test/y z",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n//# sourceURL=é一",
  "Uncaught SyntaxError: Unexpected identifier 'b' | é一 | 1:3"
 ],
 [
  "",
  "a b\nx;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;x;\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "'abc\n//# sourceURL=s1",
  "Uncaught SyntaxError: Invalid or unexpected token | s1 | 1:1"
 ],
 [
  "",
  "//# sourceURL=s0\n'abc",
  "Uncaught SyntaxError: Invalid or unexpected token | s0 | 2:1"
 ],
 [
  "",
  "let x;\n//# sourceURL=s1\nlet x;",
  "Uncaught SyntaxError: Identifier 'x' has already been declared | s1 | 3:5"
 ],
 [
  "",
  "let x;\nlet x;\n//# sourceURL=s1",
  "Uncaught SyntaxError: Identifier 'x' has already been declared | PAGE | 2:5"
 ],
 [
  "",
  "function f(){ a b }\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:17"
 ],
 [
  "",
  "a b\n#!# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n<!--# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n//#\tsourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "a b\n//#sourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "a b\n//# SourceURL=s1",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3"
 ],
 [
  "",
  "function f(){\n//# sourceURL=s1",
  "Uncaught SyntaxError: Unexpected end of input | s1 | 2:17"
 ],
 [
  "",
  "await 1\n//# sourceURL=s1",
  "Uncaught SyntaxError: await is only valid in async functions and the top level bodies of modules | PAGE | 1:1"
 ],
 [
  "",
  "return\n//# sourceURL=s1",
  "Uncaught SyntaxError: Illegal return statement | s1 | 1:1"
 ],
 [
  "",
  "break zz\n//# sourceURL=s1",
  "Uncaught SyntaxError: Undefined label 'zz' | s1 | 1:7"
 ],
 [
  "",
  "'use strict';function f(a,a){}\n//# sourceURL=s1",
  "Uncaught SyntaxError: Duplicate parameter name not allowed in this context | s1 | 1:27"
 ],
 [
  "",
  "1=2\n//# sourceURL=s1",
  "Uncaught SyntaxError: Invalid left-hand side in assignment | PAGE | 1:1"
 ],
 [
  "",
  "o.#x\n//# sourceURL=s1",
  "Uncaught SyntaxError: Private field '#x' must be declared in an enclosing class | s1 | 1:2"
 ],
 [
  "",
  "a b\r//# sourceURL=s1\r",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "a b //# sourceURL=s1 x",
  "Uncaught SyntaxError: Unexpected identifier 'b' | s1 | 1:3"
 ],
 [
  "",
  "\nnew Array(-1)()",
  "Uncaught RangeError: Invalid array length | PAGE | 2:1"
 ],
 [
  "",
  "\nfoo(bar())",
  "Uncaught ReferenceError: foo is not defined | PAGE | 2:1"
 ],
 [
  "",
  "1\nnew Function('a b')()",
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 3:3"
 ],
 [
  "",
  "\nnull.x.y(z)",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:6"
 ],
 [
  "",
  "\nnull[foo()]",
  "Uncaught ReferenceError: foo is not defined | PAGE | 2:1"
 ],
 [
  "",
  "\n(void 0)(1)\nfoo()",
  "Uncaught TypeError: (void 0) is not a function | PAGE | 2:9"
 ],
 [
  "",
  "1;\n[1].map(null)",
  "Uncaught TypeError: object null is not a function | PAGE | 2:5"
 ],
 [
  "",
  "\nx1.y1=foo()",
  "Uncaught ReferenceError: x1 is not defined | PAGE | 2:1"
 ],
 [
  "",
  "\nthrow new Error(1)",
  "Uncaught Error: 1 | PAGE | 2:1"
 ],
 [
  "",
  "\nif(1)\nnull.x\nelse\nfoo()",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 3:6"
 ],
 [
  "",
  "var q1;\nq1.a(\nfoo())",
  "Uncaught TypeError: Cannot read properties of undefined (reading 'a') | PAGE | 2:4"
 ],
 [
  "",
  "\n\n\n'x'.repeat(-1).y",
  "Uncaught RangeError: Invalid count value: -1 | PAGE | 4:5"
 ],
 [
  "",
  "\ntypeof q2.b\nq2",
  "Uncaught ReferenceError: q2 is not defined | PAGE | 2:1"
 ],
 [
  "",
  "\r\nq3+q4",
  "Uncaught ReferenceError: q3 is not defined | PAGE | 2:1"
 ],
 [
  "",
  " q5(q6)",
  "Uncaught ReferenceError: q5 is not defined | PAGE | 2:1"
 ],
 [
  "",
  "function f7(){\nnull.x(foo())}\nf7()",
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 2:6"
 ],
 [
  "",
  "(()=>{\n(void 0)(foo2)\n})()",
  "Uncaught ReferenceError: foo2 is not defined | PAGE | 2:10"
 ],
 [
  "",
  "(()=>{\nthrow [1,2]\n})()",
  "Uncaught 1,2 | PAGE | 2:1"
 ],
 [
  "",
  "\n`${q8}${q9}`",
  "Uncaught ReferenceError: q8 is not defined | PAGE | 2:1"
 ]
];
  const different = [];
  for (const [name, source, expected] of programs) {
    const found = uncaught(name, source);
    if (found !== expected) different.push(`${JSON.stringify(source)}: ${found}, not ${expected}`);
  }
  return different.length === 0 || different.join("\n");
})()
