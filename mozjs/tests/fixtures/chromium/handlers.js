// What Chrome 158 tells the error handlers of a page about event handlers in its
// markup: the text of a handler, the position after its tag, and the message, URL,
// position and stack frames. Evaluates to true, or to a list of what this realm
// does differently.
(() => {
  const programs = [
 [
  "a b",
  3,
  33,
  "Uncaught SyntaxError: Unexpected identifier 'b' | https://example.test/page | 3:35 | "
 ],
 [
  "\n a b",
  5,
  7,
  "Uncaught SyntaxError: Unexpected identifier 'b' | https://example.test/page | 6:4 | "
 ],
 [
  "function f(){",
  6,
  43,
  "Uncaught SyntaxError: Unexpected end of input | https://example.test/page | 6:56 | "
 ],
 [
  "}",
  7,
  31,
  "Uncaught SyntaxError: Unexpected token '}' | https://example.test/page | 7:31 | "
 ],
 [
  "} foo {",
  8,
  37,
  "Uncaught SyntaxError: Unexpected token '}' | https://example.test/page | 8:37 | "
 ],
 [
  "let event",
  9,
  39,
  "Uncaught SyntaxError: Identifier 'event' has already been declared | https://example.test/page | 9:43 | "
 ],
 [
  "let onclick;null.x",
  10,
  48,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 10:65 | HTMLElement.onclick (https://example.test/page:10:65)"
 ],
 [
  "return",
  11,
  36,
  "ok"
 ],
 [
  "return 5 5",
  12,
  40,
  "Uncaught SyntaxError: Unexpected number | https://example.test/page | 12:49 | "
 ],
 [
  "a b//",
  13,
  35,
  "Uncaught SyntaxError: Unexpected identifier 'b' | https://example.test/page | 13:37 | "
 ],
 [
  "/*",
  14,
  33,
  "Uncaught SyntaxError: Invalid or unexpected token | https://example.test/page | 14:33 | "
 ],
 [
  "'abc",
  15,
  35,
  "Uncaught SyntaxError: Invalid or unexpected token | https://example.test/page | 15:35 | "
 ],
 [
  "`a",
  16,
  33,
  "Uncaught SyntaxError: Unexpected end of input | https://example.test/page | 16:35 | "
 ],
 [
  "<!-- x\n a b",
  18,
  7,
  "Uncaught SyntaxError: Unexpected identifier 'b' | https://example.test/page | 19:4 | "
 ],
 [
  "a b\n//# sourceURL=zz.js",
  20,
  22,
  "Uncaught SyntaxError: Unexpected identifier 'b' | zz.js | 20:24 | "
 ],
 [
  "'use strict';with(1){}",
  21,
  53,
  "Uncaught SyntaxError: Strict mode code may not include a with statement | https://example.test/page | 21:66 | "
 ],
 [
  "'use strict';let event",
  22,
  53,
  "Uncaught SyntaxError: Identifier 'event' has already been declared | https://example.test/page | 22:70 | "
 ],
 [
  "x=>{",
  23,
  35,
  "Uncaught SyntaxError: Unexpected end of input | https://example.test/page | 23:39 | "
 ],
 [
  "(",
  24,
  32,
  "Uncaught SyntaxError: Unexpected end of input | https://example.test/page | 24:33 | "
 ],
 [
  "await 1",
  25,
  38,
  "Uncaught SyntaxError: await is only valid in async functions and the top level bodies of modules | https://example.test/page | 25:38 | "
 ],
 [
  "yield 1",
  26,
  38,
  "Uncaught SyntaxError: Unexpected number | https://example.test/page | 26:44 | "
 ],
 [
  "super()",
  27,
  38,
  "Uncaught SyntaxError: 'super' keyword unexpected here | https://example.test/page | 27:38 | "
 ],
 [
  "super.x",
  28,
  38,
  "Uncaught SyntaxError: 'super' keyword unexpected here | https://example.test/page | 28:38 | "
 ],
 [
  "new.target.x",
  29,
  43,
  "Uncaught TypeError: Cannot read properties of undefined (reading 'x') | https://example.test/page | 29:54 | HTMLElement.onclick (https://example.test/page:29:54)"
 ],
 [
  "new.target;null.x",
  30,
  48,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 30:64 | HTMLElement.onclick (https://example.test/page:30:64)"
 ],
 [
  "arguments[9].x",
  31,
  45,
  "Uncaught TypeError: Cannot read properties of undefined (reading 'x') | https://example.test/page | 31:58 | HTMLElement.onclick (https://example.test/page:31:58)"
 ],
 [
  "import 'x'",
  32,
  41,
  "Uncaught SyntaxError: Cannot use import statement outside a module | https://example.test/page | 32:41 | "
 ],
 [
  "import.meta",
  33,
  42,
  "Uncaught SyntaxError: Cannot use 'import.meta' outside a module | https://example.test/page | 33:49 | "
 ],
 [
  "export {}",
  34,
  40,
  "Uncaught SyntaxError: Unexpected token 'export' | https://example.test/page | 34:40 | "
 ],
 [
  "null.x",
  35,
  37,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 35:42 | HTMLElement.onclick (https://example.test/page:35:42)"
 ],
 [
  "\n  null.x",
  37,
  11,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 38:8 | HTMLElement.onclick (https://example.test/page:38:8)"
 ],
 [
  "function r(){ null.y }\nr()",
  39,
  6,
  "Uncaught TypeError: Cannot read properties of null (reading 'y') | https://example.test/page | 39:25 | r (https://example.test/page:39:25) < HTMLElement.onclick (https://example.test/page:40:1)"
 ],
 [
  "\n(()=>{\nnull.x})()",
  42,
  13,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 44:6 | https://example.test/page:44:6 < HTMLElement.onclick (https://example.test/page:44:9)"
 ],
 [
  "eval('null.x')",
  43,
  45,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 1:6 | eval (eval at onclick (https://example.test/page:1:1), <anonymous>:1:6) < HTMLElement.onclick (https://example.test/page:43:45)"
 ],
 [
  "\n eval('a b')",
  45,
  15,
  "Uncaught SyntaxError: Unexpected identifier 'b' | PAGE | 1:3 | HTMLElement.onclick (https://example.test/page:46:2)"
 ],
 [
  "new Function('null.x')()",
  46,
  55,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 3:6 | eval (eval at onclick (https://example.test/page:1:1), <anonymous>:3:6) < HTMLElement.onclick (https://example.test/page:46:77)"
 ],
 [
  "\n(0,eval)('null.x')",
  48,
  21,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | PAGE | 1:6 | eval (eval at onclick (https://example.test/page:2:9), <anonymous>:1:6) < eval (<anonymous>) < HTMLElement.onclick (https://example.test/page:49:9)"
 ],
 [
  "[1].map(()=>{null.x})",
  49,
  52,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 49:70 | https://example.test/page:49:70 < Array.map (<anonymous>) < HTMLElement.onclick (https://example.test/page:49:56)"
 ],
 [
  "this.foo.bar",
  50,
  43,
  "Uncaught TypeError: Cannot read properties of undefined (reading 'bar') | https://example.test/page | 50:52 | HTMLElement.onclick (https://example.test/page:50:52)"
 ],
 [
  "undefinedthing",
  51,
  45,
  "Uncaught ReferenceError: undefinedthing is not defined | https://example.test/page | 51:45 | HTMLElement.onclick (https://example.test/page:51:45)"
 ],
 [
  "event.foo.bar",
  52,
  44,
  "Uncaught TypeError: Cannot read properties of undefined (reading 'bar') | https://example.test/page | 52:54 | HTMLElement.onclick (https://example.test/page:52:54)"
 ],
 [
  "throw 5",
  53,
  38,
  "Uncaught 5 | https://example.test/page | 53:38 | "
 ],
 [
  "throw new Error('e')",
  54,
  51,
  "Uncaught Error: e | https://example.test/page | 54:51 | HTMLElement.onclick (https://example.test/page:54:57)"
 ],
 [
  "null.x\n//# sourceURL=zz.js",
  56,
  22,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | zz.js | 1:6 | HTMLElement.onclick (zz.js:1:6)"
 ],
 [
  "class A{static x=null.y}",
  57,
  55,
  "Uncaught TypeError: Cannot read properties of null (reading 'y') | https://example.test/page | 57:77 | <static_initializer> (https://example.test/page:57:77) < HTMLElement.onclick (https://example.test/page:57:55)"
 ],
 [
  "if(1){let q;null.x}",
  58,
  50,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 58:67 | HTMLElement.onclick (https://example.test/page:58:67)"
 ],
 [
  "(function(){return function(){null.x}})()()",
  59,
  74,
  "Uncaught TypeError: Cannot read properties of null (reading 'x') | https://example.test/page | 59:109 | https://example.test/page:59:109 < HTMLElement.onclick (https://example.test/page:59:115)"
 ]
];
  class HTMLElement {}
  const element = new HTMLElement();
  const different = [];
  for (const [body, line, column, expected] of programs) {
    const found = handler(line, column, body, element);
    // This script is below.
    const own = found.split(/ < (?:[^ ]* \()?diagnostics\.js/)[0].replace(/ \| (?:[^ ]* \()?diagnostics\.js.*/, " | ");
    if (own !== expected) {
      different.push(`${JSON.stringify(body)}: ${own}, not ${expected}`);
    }
  }
  return different.length === 0 || different.join("\n");
})()
