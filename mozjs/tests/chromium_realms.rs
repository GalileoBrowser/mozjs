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
use mozjs::jsapi::{CallArgs, JSContext as RawJSContext, JSString, OnNewGlobalHookOption};
use mozjs::jsval::{JSVal, UndefinedValue};
use mozjs::realm::{AutoRealm, CurrentRealm};
use mozjs::rooted;
use mozjs::rust::wrappers2::{EncodeStringToUTF8, JS_DefineFunction, JS_NewGlobalObject};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, ToString,
    evaluate_script,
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
        format!("{message} | {url} | {line}:{column}")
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
        ] {
            assert!(
                !JS_DefineFunction(context, global.handle(), name.as_ptr(), Some(native), 2, 0)
                    .is_null()
            );
        }
        let compile = CompileOptionsWrapper::new(context, c"diagnostics.js".to_owned(), 1);
        rooted!(&in(context) let mut result = UndefinedValue());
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
    });
}
