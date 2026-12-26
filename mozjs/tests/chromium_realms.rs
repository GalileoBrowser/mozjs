/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

//! Realms that present themselves as Chromium behave like V8 where a page can
//! tell: in the messages, positions and stack frames of errors, in the names of
//! functions, in how much of the stack is available, and in WebAssembly.
//!
//! The fixtures hold programs and what Chrome 158 makes of them.

use std::cell::RefCell;
use std::ffi::{CStr, CString, c_void};
use std::ptr;

use mozjs::context::JSContext;
use mozjs::conversions::ToJSValConvertible;
use mozjs::glue::{Servo_SetErrorContextCallback, Servo_TakeChromiumException};
use mozjs::jsapi::JS::MutableHandle as RawMutableHandle;
use mozjs::jsapi::{
    CallArgs, JS_GetFunctionObject, JSContext as RawJSContext, JSString, OnNewGlobalHookOption,
};
use mozjs::jsval::{JSVal, ObjectValue, UndefinedValue};
use mozjs::realm::{AutoRealm, CurrentRealm};
use mozjs::{rooted, rooted_vec};
use mozjs::rust::wrappers2::{
    Call, CompileFunction, EncodeStringToUTF8, JS_DefineFunction, JS_DefineProperty,
    JS_GetProperty, JS_NewGlobalObject, JS_WrapValue,
};
use mozjs::rust::{
    CompileOptionsWrapper, EnvironmentChain, JSEngine, RealmOptions, Runtime,
    SIMPLE_GLOBAL_CLASS, ToString, evaluate_script, transform_str_to_source_text,
    transform_u16_to_source_text,
};

thread_local! {
    static RESULT: RefCell<String> = const { RefCell::new(String::new()) };

    /// The DOM operations that run: an address in their frames and what they add
    /// to the messages of errors.
    static OPERATIONS: RefCell<Vec<(usize, String)>> = const { RefCell::new(Vec::new()) };
}

unsafe extern "C" fn store_result(text: *const core::ffi::c_char) {
    let text = unsafe { CStr::from_ptr(text) }
        .to_string_lossy()
        .into_owned();
    RESULT.with(|result| *result.borrow_mut() = text);
}

fn text(cx: &mut JSContext, string: *mut JSString) -> String {
    rooted!(&in(cx) let string = string);
    unsafe { EncodeStringToUTF8(cx, string.handle(), store_result) };
    RESULT.with(|result| result.borrow().clone())
}

/// `uncaught(name, source)`: run a script, and tell what the error handlers of
/// the page get if it throws.
unsafe extern "C" fn uncaught(cx: *mut RawJSContext, argc: u32, vp: *mut JSVal) -> bool {
    let mut cx = unsafe { JSContext::from_ptr(ptr::NonNull::new(cx).unwrap()) };
    let cx = &mut cx;
    let args = unsafe { CallArgs::from_vp(vp, argc) };
    let name = CString::new(text(cx, args.get(0).to_string())).unwrap();
    let source = text(cx, args.get(1).to_string());
    let result = if run(cx, &name, &source) {
        "ok".to_owned()
    } else {
        take_exception(cx).0
    };
    rooted!(&in(cx) let mut value = UndefinedValue());
    result.to_jsval(cx, value.handle_mut());
    args.rval().set(value.get());
    true
}

/// What the error handlers of the page get for the pending exception, and the
/// stack frames that it has.
fn take_exception(cx: &mut JSContext) -> (String, String) {
    rooted!(&in(cx) let mut exception = UndefinedValue());
    rooted!(&in(cx) let mut message = ptr::null_mut::<JSString>());
    rooted!(&in(cx) let mut url = ptr::null_mut::<JSString>());
    let (mut line, mut column) = (0, 0);
    assert!(unsafe {
        Servo_TakeChromiumException(
            cx.raw_cx(),
            exception.handle_mut().into(),
            message.handle_mut().into(),
            url.handle_mut().into(),
            &mut line,
            &mut column,
        )
    });
    let message = text(cx, message.get());
    let url = if url.get().is_null() {
        "PAGE".to_owned()
    } else {
        text(cx, url.get())
    };
    let mut frames = String::new();
    if exception.is_object() {
        rooted!(&in(cx) let error = exception.to_object());
        rooted!(&in(cx) let mut stack = UndefinedValue());
        assert!(unsafe {
            JS_GetProperty(cx, error.handle(), c"stack".as_ptr(), stack.handle_mut())
        });
        if stack.is_string() {
            let stack = text(cx, stack.to_string());
            frames = stack
                .lines()
                .filter_map(|line| line.strip_prefix("    at "))
                .collect::<Vec<_>>()
                .join(" < ");
        }
    }
    (format!("{message} | {url} | {line}:{column}"), frames)
}

/// `handler(line, column, body, receiver)`: call an event handler whose text is
/// at that position of a document.
unsafe extern "C" fn handler(cx: *mut RawJSContext, argc: u32, vp: *mut JSVal) -> bool {
    let mut cx = unsafe { JSContext::from_ptr(ptr::NonNull::new(cx).unwrap()) };
    let cx = &mut cx;
    let args = unsafe { CallArgs::from_vp(vp, argc) };
    let line = args.get(0).to_int32() as u32;
    let column = args.get(1).to_int32() as u32;
    let body: Vec<u16> = text(cx, args.get(2).to_string()).encode_utf16().collect();
    let mut options = CompileOptionsWrapper::new(cx, c"https://example.test/page".into(), line);
    options.set_column(column);
    let parameters = [c"event".as_ptr()];
    rooted!(&in(cx) let mut result = UndefinedValue());
    let ok = unsafe {
        let scopes = EnvironmentChain::new(cx, mozjs::jsapi::JS::SupportUnscopables::Yes);
        // The attributes of the element are in scope.
        scopes.append(args.get(3).to_object());
        rooted!(&in(cx) let function = CompileFunction(
            cx,
            scopes.get(),
            options.ptr,
            c"onclick".as_ptr(),
            1,
            parameters.as_ptr(),
            &mut transform_u16_to_source_text(&body),
        ));
        !function.get().is_null() && {
            rooted!(&in(cx) let callee = ObjectValue(JS_GetFunctionObject(function.get())));
            rooted!(&in(cx) let receiver = args.get(3).get());
            rooted_vec!(let mut event);
            event.push(args.get(3).get());
            Call(
                cx,
                receiver.handle(),
                callee.handle(),
                &mozjs::jsapi::HandleValueArray::from(&event),
                result.handle_mut(),
            )
        }
    };
    let result = if ok {
        "ok".to_owned()
    } else {
        let (report, frames) = take_exception(cx);
        format!("{report} | {frames}")
    };
    rooted!(&in(cx) let mut value = UndefinedValue());
    result.to_jsval(cx, value.handle_mut());
    args.rval().set(value.get());
    true
}

/// `compileModule(source)`: compile a module and return "ok" or the V8-style
/// syntax error produced by the parser.
unsafe extern "C" fn compile_module(cx: *mut RawJSContext, argc: u32, vp: *mut JSVal) -> bool {
    let mut cx = unsafe { JSContext::from_ptr(ptr::NonNull::new(cx).unwrap()) };
    let cx = &mut cx;
    let args = unsafe { CallArgs::from_vp(vp, argc) };
    let source = text(cx, args.get(0).to_string());
    let compile = CompileOptionsWrapper::new(cx, c"module.mjs".to_owned(), 1);
    let mut source = transform_str_to_source_text(&source);
    let module = unsafe { mozjs::rust::wrappers2::CompileModule1(cx, compile.ptr, &mut source) };
    let result = if module.is_null() {
        let (report, _) = take_exception(cx);
        format!("error: {report}")
    } else {
        "ok".to_owned()
    };
    rooted!(&in(cx) let mut value = UndefinedValue());
    result.to_jsval(cx, value.handle_mut());
    args.rval().set(value.get());
    true
}

fn run(cx: &mut JSContext, name: &CStr, source: &str) -> bool {
    let compile = CompileOptionsWrapper::new(cx, name.to_owned(), 1);
    let mut realm = CurrentRealm::assert(cx);
    let global = realm.global();
    rooted!(&in(realm) let global = global.get());
    rooted!(&in(realm) let mut result = UndefinedValue());
    evaluate_script(
        &mut realm,
        global.handle(),
        source,
        result.handle_mut(),
        compile,
    )
    .is_ok()
}

/// `operation(context, value)`: what a DOM operation does that inserts a script.
unsafe extern "C" fn operation(cx: *mut RawJSContext, argc: u32, vp: *mut JSVal) -> bool {
    let mut cx = unsafe { JSContext::from_ptr(ptr::NonNull::new(cx).unwrap()) };
    let cx = &mut cx;
    let args = unsafe { CallArgs::from_vp(vp, argc) };
    let context = text(cx, args.get(0).to_string());
    let marker = 0u8;
    let address = &marker as *const u8 as usize;
    OPERATIONS.with(|operations| operations.borrow_mut().push((address, context)));
    rooted!(&in(cx) let value = args.get(1).get());
    let source = unsafe { ToString(cx, value.handle()) };
    let ok = !source.is_null() && {
        let source = text(cx, source);
        run(cx, c"", &source)
    };
    OPERATIONS.with(|operations| operations.borrow_mut().pop());
    args.rval().set(UndefinedValue());
    ok
}

/// The context of the youngest operation, if no script has started since.
unsafe extern "C" fn error_context(
    cx: *mut RawJSContext,
    activation: *const c_void,
    context: RawMutableHandle<*mut JSString>,
) -> bool {
    let text = OPERATIONS.with(|operations| match operations.borrow().last() {
        Some((address, text)) if *address < activation as usize => text.clone(),
        _ => String::new(),
    });
    if text.is_empty() {
        return true;
    }
    let mut cx = unsafe { JSContext::from_ptr(ptr::NonNull::new(cx).unwrap()) };
    rooted!(&in(cx) let mut value = UndefinedValue());
    text.to_jsval(&mut cx, value.handle_mut());
    unsafe { *context.ptr = value.to_string() };
    true
}

/// Evaluate `source` in a new realm: "true" or the string it returns.
fn evaluate(runtime: &mut Runtime, name: &str, source: &str) -> String {
    let context = runtime.cx();
    let mut options = RealmOptions::default();
    options.creationOptions_.compactNativeFunctionSource_ = true;
    options.creationOptions_.chromiumProfile_ = true;
    options.creationOptions_.v8ErrorStackLimits_ = true;
    options.creationOptions_.sharedMemoryAndAtomics_ = true;
    options.creationOptions_.defineSharedArrayBufferConstructor_ = false;
    unsafe {
        rooted!(&in(context) let global = JS_NewGlobalObject(
            context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
            OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
        ));
        assert!(!global.is_null());
        let mut realm = AutoRealm::new_from_handle(context, global.handle());
        let context = &mut realm;
        Servo_SetErrorContextCallback(context.raw_cx(), Some(error_context));
        for (name, native) in [
            (c"uncaught", uncaught as unsafe extern "C" fn(_, _, _) -> _),
            (c"operation", operation),
            (c"handler", handler),
            (c"compileModule", compile_module),
        ] {
            assert!(
                !JS_DefineFunction(context, global.handle(), name.as_ptr(), Some(native), 2, 0)
                    .is_null()
            );
        }
        let compile = CompileOptionsWrapper::new(context, c"diagnostics.js".to_owned(), 1);
        rooted!(&in(context) let mut result = UndefinedValue());
        if name == "helpers" {
            // Helper threads compile the functions of this script. Give them time.
            let program = CompileOptionsWrapper::new(context, c"program.js".to_owned(), 1);
            (*program.ptr)._base.eagerDelazificationStrategy_ =
                mozjs::jsapi::JS::DelazificationOption::ConcurrentLargeFirst;
            assert!(
                evaluate_script(
                    context,
                    global.handle(),
                    "\nconst outer = values => {\nvalues.map(value => { null.x })\n};",
                    result.handle_mut(),
                    program
                )
                .is_ok()
            );
            std::thread::sleep(std::time::Duration::from_millis(300));
        }
        assert!(
            evaluate_script(
                context,
                global.handle(),
                source,
                result.handle_mut(),
                compile
            )
            .is_ok(),
            "{name}"
        );
        if result.is_boolean() {
            return result.to_boolean().to_string();
        }
        text(context, result.to_string())
    }
}

/// The programs need more stack than a test's thread has.
fn with_runtime(test: impl FnOnce(&mut Runtime) + Send + 'static) {
    std::thread::Builder::new()
        .stack_size(64 * 1024 * 1024)
        .spawn(|| {
            let engine = JSEngine::init().unwrap();
            let mut runtime = Runtime::new_with_internal_job_queue(engine.handle());
            test(&mut runtime);
        })
        .unwrap()
        .join()
        .unwrap();
}

macro_rules! fixtures {
    ($($name:literal),* $(,)?) => {
        [$(($name, include_str!(concat!("fixtures/chromium/", $name, ".js")))),*]
    };
}

#[test]
fn chromium_realms_behave_like_v8() {
    with_runtime(|runtime| {
        for (name, source) in fixtures![
            "buffers",
            "builtins",
            "characters",
            "classes",
            "conversions",
            "functions",
            "handlers",
            "intl",
            "iteration",
            "keys",
            "literals",
            "names",
            "numbers",
            "operations",
            "positions",
            "uncaught",
            "webassembly_api",
            "webassembly_traps",
        ] {
            let result = evaluate(runtime, name, source);
            assert_eq!(result, "true", "{name}: {result}");
        }

        // Functions that are compiled on another thread are like any others.
        let helpers = r#"(() => {
            try {
                outer([1]);
            } catch (error) {
                return error.stack.split("\n").slice(0, 4).join("\n");
            }
        })()"#;
        assert_eq!(
            evaluate(runtime, "helpers", helpers),
            "TypeError: Cannot read properties of null (reading 'x')\n    \
             at program.js:3:28\n    at Array.map (<anonymous>)\n    at outer (program.js:3:8)"
        );

        // An error of a DOM operation names it, but not in its stack.
        let contexts = r#"(() => {
            const append = "Failed to execute 'append' on 'Element': ";
            const click = "Failed to execute 'click' on 'HTMLElement': ";
            const results = [];
            const run = value => {
                try {
                    operation(append, value);
                } catch (error) {
                    results.push(`${error.message} / ${error.stack.split("\n")[0]}`);
                }
            };
            run(Symbol());
            run("a b");
            // These are errors of scripts, whoever has started them.
            run("null.x");
            run({ toString() { return null.y } });
            // The innermost operation counts.
            globalThis.run = () => operation(click, "c d");
            run("run()");
            // What a script has done before doesn't matter.
            run({ toString() { try { operation(click, Symbol()) } catch {} return "e f" } });
            return results.join("\n");
        })()"#;
        assert_eq!(
            evaluate(runtime, "contexts", contexts),
            "Failed to execute 'append' on 'Element': Cannot convert a Symbol value to a string / \
             TypeError: Cannot convert a Symbol value to a string\n\
             Failed to execute 'append' on 'Element': Unexpected identifier 'b' / \
             SyntaxError: Unexpected identifier 'b'\n\
             Cannot read properties of null (reading 'x') / \
             TypeError: Cannot read properties of null (reading 'x')\n\
             Cannot read properties of null (reading 'y') / \
             TypeError: Cannot read properties of null (reading 'y')\n\
             Failed to execute 'click' on 'HTMLElement': Unexpected identifier 'd' / \
             SyntaxError: Unexpected identifier 'd'\n\
             Failed to execute 'append' on 'Element': Unexpected identifier 'f' / \
             SyntaxError: Unexpected identifier 'f'"
        );

        // V8's stack has 984 KiB, however large the frames of this engine are.
        // How deep a function gets depends on whether it has been optimized.
        let depth = r#"(() => {
            const near = (value, expected) => value > expected / 1.6 && value < expected * 1.6;
            let depth;
            const measure = body => {
                depth = 0;
                try {
                    (0, eval)(body)();
                } catch (error) {
                    if (!(error instanceof RangeError)) throw error;
                }
                return depth;
            };
            globalThis.count = () => { depth++ };
            const results = [
                near(measure("(function f(a, b) { let c = a, d = b; count(); f(c, d) })"), 8301),
                (() => {
                    // The number of arguments has a limit as well.
                    let low = 1000, high = 1000000;
                    while (high - low > 100) {
                        const middle = (low + high) >> 1;
                        try {
                            (() => {}).apply(null, { length: middle });
                            low = middle;
                        } catch {
                            high = middle;
                        }
                    }
                    return near(low, 124470);
                })(),
            ];
            return results.join() + " " + depth;
        })()"#;
        let result = evaluate(runtime, "depth", depth);
        assert!(result.starts_with("true,true"), "{result}");

        // Syntax, built-in receiver errors, and V8 PowerSort/TypedArray sort order.
        let batch4 = r#"(() => {
            const cap = fn => { try { fn(); return "OK"; } catch (e) { return e.name + ": " + e.message; } };
            const fnv = text => {
                let h = 2166136261;
                for (let i = 0; i < text.length; i++) {
                    h ^= text.charCodeAt(i);
                    h = (h + (h << 1) + (h << 4) + (h << 7) + (h << 8) + (h << 24)) >>> 0;
                }
                return ("00000000" + h.toString(16)).slice(-8);
            };
            const input = (n, seed, shape) => {
                const a = []; let s = seed;
                for (let i = 0; i < n; i++) {
                    s = (s * 1103515245 + 12345) & 0x7fffffff;
                    a.push(shape === "few" ? s % 4 : shape === "runs" ? (i % 9) + (i > n / 2 ? 100 : 0) : shape === "down" ? n - i : s % 1000);
                }
                return a;
            };
            const trace = (list, run) => {
                const calls = [];
                const r = run(list, (a, b) => { calls.push(a + "<" + b); return a - b; });
                return calls.length + " " + fnv(calls.join(",")) + " " + fnv(Array.prototype.join.call(r || list, ","));
            };
            const near = n => {
                const seed = (n * 2654435761 ^ "almost".length * 97 ^ 12345) >>> 0;
                let s = seed;
                const r = () => { s = (Math.imul(s, 1664525) + 1013904223) >>> 0; return s; };
                const a = Array.from({length: n}, (_, i) => i);
                for (let i = 0; i < n; i++) {
                    a[i] = i + ((r() % 17) === 0 ? ((r() % 5) - 2) : 0);
                }
                return a;
            };
            const holes = input(12, 4); delete holes[3]; delete holes[8]; holes[5] = undefined;
            return JSON.stringify({
                importSource: cap(() => new Function('import.source("a")')),
                moduleStaticSource: compileModule('import source x from "m"'),
                moduleStaticSourceFrom: compileModule('import source from "m"'),
                regexpAtomic: cap(() => new Function('/(?>a)/')),
                fnArgs: cap(() => Object.getOwnPropertyDescriptor(Function.prototype, "arguments").get.call({})),
                fnCaller: cap(() => Object.getOwnPropertyDescriptor(Function.prototype, "caller").set.call({})),
                promiseCatch: cap(() => Promise.prototype.catch.call(null)),
                wasmMemFixed: cap(() => WebAssembly.Memory.prototype.toFixedLengthBuffer.call({})),
                wasmMemResiz: cap(() => WebAssembly.Memory.prototype.toResizableBuffer.call({})),
                wasmMemResizeNoMax: cap(() => new WebAssembly.Memory({initial: 1}).toResizableBuffer()),
                wasmExnStack: cap(() => Object.getOwnPropertyDescriptor(WebAssembly.Exception.prototype, "stack").get.call({})),
                r64: trace(input(64, 64*7+1), (a, c) => a.sort(c)),
                r65: trace(input(65, 65*7+1), (a, c) => a.sort(c)),
                r257: trace(input(257, 257*7+1), (a, c) => a.sort(c)),
                r600: trace(input(600, 600*7+1), (a, c) => a.sort(c)),
                r498: trace(near(498), (a, c) => a.sort(c)),
                r511: trace(near(511), (a, c) => a.sort(c)),
                r516: trace(near(516), (a, c) => a.sort(c)),
                r537: trace(near(537), (a, c) => a.sort(c)),
                few130: trace(input(130, 5, "few"), (a, c) => a.sort(c)),
                runs130: trace(input(130, 5, "runs"), (a, c) => a.sort(c)),
                typed40: trace(new Float64Array(input(40, 3)), (a, c) => a.sort(c)),
                typed300: trace(new Int32Array(input(300, 9)), (a, c) => a.sort(c)),
                holes12: trace(holes, (a, c) => a.sort(c)),
            });
        })()"#;
        let got = evaluate(runtime, "batch4", batch4);
        assert!(
            got.contains(r#""importSource":"SyntaxError: Unexpected identifier 'source'""#)
                && got.contains(r#""moduleStaticSource":"error: Uncaught SyntaxError: Unexpected identifier 'x' | "#)
                && got.contains(r#""moduleStaticSourceFrom":"ok""#)
                && got.contains(r#""regexpAtomic":"SyntaxError: Invalid regular expression: /(?>a)/: Invalid group""#)
                && got.contains(r#""fnArgs":"TypeError: 'caller', 'callee', and 'arguments' properties may not be accessed on strict mode functions or the arguments objects for calls to them""#)
                && got.contains(r#""fnCaller":"TypeError: 'caller', 'callee', and 'arguments' properties may not be accessed on strict mode functions or the arguments objects for calls to them""#)
                && got.contains(r#""promiseCatch":"TypeError: Cannot read properties of null (reading 'then')""#)
                && got.contains(r#""wasmMemFixed":"TypeError: WebAssembly.Memory.toFixedLengthBuffer(): Receiver is not a WebAssembly.Memory""#)
                && got.contains(r#""wasmMemResiz":"TypeError: WebAssembly.Memory.toResizableBuffer(): Receiver is not a WebAssembly.Memory""#)
                && got.contains(r#""wasmMemResizeNoMax":"TypeError: WebAssembly.Memory.toResizableBuffer(): Memory must have a maximum""#)
                && got.contains(r#""wasmExnStack":"TypeError: WebAssembly.Exception.stack(): Receiver is not a WebAssembly.Exception""#)
                && got.contains(r#""r64":"304 473caa67 814d8e94""#)
                && got.contains(r#""r65":"308 c5eaf3a1 2282654f""#)
                && got.contains(r#""r257":"1728 59187517 0bae90f3""#)
                && got.contains(r#""r600":"4737 d87d7e4b f9e21dc6""#)
                && got.contains(r#""r498":"1353 a691ee77 2e2fcda8""#)
                && got.contains(r#""r511":"1405 caef1bdc 15f72d2e""#)
                && got.contains(r#""r516":"1027 13413fd9 66323e6c""#)
                && got.contains(r#""r537":"978 46f82596 ff695b7e""#)
                && got.contains(r#""few130":"227 3b0678c1 fd2a3351""#)
                && got.contains(r#""runs130":"614 ad796b78 e4da6533""#)
                && got.contains(r#""typed40":"165 8edcb16b 2b294d2b""#)
                && got.contains(r#""typed300":"2092 f46ed280 97dc5cdb""#)
                && got.contains(r#""holes12":"18 def72d44 0153994c""#),
            "batch4 mismatch: {got}"
        );

        // Cross-compartment receivers must not turn into the generic
        // "function is not a function" error, while valid wrapped Wasm
        // values must still be accepted.
        {
        let context = runtime.cx();
        let mut options = RealmOptions::default();
        options.creationOptions_.compactNativeFunctionSource_ = true;
        options.creationOptions_.chromiumProfile_ = true;
        options.creationOptions_.v8ErrorStackLimits_ = true;
        options.creationOptions_.sharedMemoryAndAtomics_ = true;
        options.creationOptions_.defineSharedArrayBufferConstructor_ = false;
        unsafe {
            rooted!(&in(context) let global_a = JS_NewGlobalObject(
                context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global_a.is_null());
            rooted!(&in(context) let mut child_obj = UndefinedValue());
            rooted!(&in(context) let mut child_mem = UndefinedValue());
            {
                let mut realm = AutoRealm::new_from_handle(context, global_a.handle());
                let compile = CompileOptionsWrapper::new(&mut realm, c"a.js".to_owned(), 1);
                rooted!(&in(realm) let mut result = UndefinedValue());
                assert!(evaluate_script(
                    &mut realm,
                    global_a.handle(),
                    "globalThis.obj = {}; globalThis.mem = new WebAssembly.Memory({initial: 1, maximum: 2});",
                    result.handle_mut(),
                    compile,
                ).is_ok());
                assert!(JS_GetProperty(&mut realm, global_a.handle(), c"obj".as_ptr(), child_obj.handle_mut()));
                assert!(JS_GetProperty(&mut realm, global_a.handle(), c"mem".as_ptr(), child_mem.handle_mut()));
            }

            rooted!(&in(context) let global_b = JS_NewGlobalObject(
                context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global_b.is_null());
            let mut realm = AutoRealm::new_from_handle(context, global_b.handle());
            assert!(JS_WrapValue(&mut realm, child_obj.handle_mut()));
            assert!(JS_WrapValue(&mut realm, child_mem.handle_mut()));
            assert!(JS_DefineProperty(
                &mut realm, global_b.handle(), c"childObj".as_ptr(), child_obj.handle(), 0
            ));
            assert!(JS_DefineProperty(
                &mut realm, global_b.handle(), c"childMem".as_ptr(), child_mem.handle(), 0
            ));
            let compile = CompileOptionsWrapper::new(&mut realm, c"b.js".to_owned(), 1);
            rooted!(&in(realm) let mut result = UndefinedValue());
            let script = r#"(() => {
                const out = {};
                const methods = [
                    ["fixed", WebAssembly.Memory.prototype.toFixedLengthBuffer],
                    ["resizable", WebAssembly.Memory.prototype.toResizableBuffer],
                    ["grow", WebAssembly.Memory.prototype.grow],
                    ["exceptionStack", Object.getOwnPropertyDescriptor(WebAssembly.Exception.prototype, "stack").get],
                ];
                for (const [name, fn] of methods) {
                    try { Reflect.apply(fn, childObj, []); out[name] = "ok"; }
                    catch (error) { out[name] = error.name + ": " + error.message; }
                }
                out.validGrow = WebAssembly.Memory.prototype.grow.call(childMem, 1);
                out.validFixed = Object.prototype.toString.call(
                    WebAssembly.Memory.prototype.toFixedLengthBuffer.call(childMem)
                );
                out.validResizable = Object.prototype.toString.call(
                    WebAssembly.Memory.prototype.toResizableBuffer.call(childMem)
                );
                return JSON.stringify(out);
            })()"#;
            assert!(evaluate_script(
                &mut realm,
                global_b.handle(),
                script,
                result.handle_mut(),
                compile,
            ).is_ok());
            let got = text(&mut realm, result.to_string());
            assert_eq!(
                got,
                concat!(
                    r#"{"fixed":"TypeError: WebAssembly.Memory.toFixedLengthBuffer(): Receiver is not a WebAssembly.Memory","#,
                    r#""resizable":"TypeError: WebAssembly.Memory.toResizableBuffer(): Receiver is not a WebAssembly.Memory","#,
                    r#""grow":"TypeError: WebAssembly.Memory.grow(): Receiver is not a WebAssembly.Memory","#,
                    r#""exceptionStack":"TypeError: WebAssembly.Exception.stack(): Receiver is not a WebAssembly.Exception","#,
                    r#""validGrow":1,"validFixed":"[object ArrayBuffer]","validResizable":"[object ArrayBuffer]"}"#,
                )
            );
        }
        }
    });
}
