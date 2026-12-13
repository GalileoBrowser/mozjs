/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::{ffi::CStr, ptr};

use mozjs::jsapi::{GCReason, OnNewGlobalHookOption};
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{JS_ErrorFromException, JS_GC, JS_NewGlobalObject};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

#[test]
fn native_error_layout_preserves_real_diagnostics_and_realm_policy() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let cx = runtime.cx();
    // Repeated policies also exercise initial-shape reuse in one runtime.
    for common in [true, false, true, false] {
        let mut options = RealmOptions::default();
        options.creationOptions_.v8ErrorStackLimits_ = common;
        unsafe {
            rooted!(&in(cx) let global = JS_NewGlobalObject(
                cx, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global.is_null());
            let mut realm = AutoRealm::new_from_handle(cx, global.handle());
            let cx = &mut realm;
            let script = format!(
                r#"(() => {{
                const common = {common};
                const check = (ok, label) => {{
                    if (!ok) throw new Error('native Error layout: ' + label);
                }};
                const keys = value => Object.getOwnPropertyNames(value).join(',');
                const families = [Error, TypeError, RangeError, ReferenceError,
                    SyntaxError, URIError, EvalError, AggregateError,
                    WebAssembly.CompileError, WebAssembly.LinkError, WebAssembly.RuntimeError];
                const legacy = common ? [] : ['fileName', 'lineNumber', 'columnNumber'];
                const retained = [];
                for (const C of families) {{
                    const aggregate = C === AggregateError;
                    const construct = (...args) => aggregate ? new C([], ...args) : new C(...args);
                    const cause = {{identity: C.name}};
                    const error = construct('authored', {{cause}});
                    const expected = [...legacy, ...(common ? ['stack'] : []), 'message', 'cause',
                        ...(aggregate ? ['errors'] : [])];
                    check(keys(error) === expected.join(','), C.name + ' own order');
                    check(error.cause === cause && error.message === 'authored' &&
                        Object.getPrototypeOf(error) === C.prototype, C.name + ' actual values');
                    const prototype = common ? ['constructor', 'name', 'message'] :
                        ['message', 'name', 'constructor'];
                    if (C === Error) {{
                        if (common) prototype.push('toString');
                        else prototype.splice(0, prototype.length,
                            'toString', 'message', 'name', 'stack', 'constructor');
                    }}
                    check(keys(C.prototype) === prototype.join(','), C.name + ' prototype order');
                    for (const property of ['message', 'cause']) {{
                        const d = Object.getOwnPropertyDescriptor(error, property);
                        check(d.writable && d.configurable && !d.enumerable, 'data attributes');
                    }}
                    check(typeof error.stack === 'string', 'real captured stack');
                    const absent = construct();
                    check(!Object.hasOwn(absent, 'message') && !Object.hasOwn(absent, 'cause'),
                        'optional data omitted');
                    const undefinedCause = construct(undefined, {{cause: undefined}});
                    check(!Object.hasOwn(undefinedCause, 'message') &&
                        Object.hasOwn(undefinedCause, 'cause') && undefinedCause.cause === undefined,
                        'present undefined cause is distinct');
                    class Custom extends C {{}}
                    const custom = aggregate ? new Custom([], 'custom') : new Custom('custom');
                    check(custom instanceof Custom && custom instanceof C &&
                        Object.getPrototypeOf(custom) === Custom.prototype, 'custom prototype');
                    retained.push(error, custom);
                    let locationConversions = 0;
                    const line = {{valueOf() {{locationConversions++;return 23;}}}};
                    construct('argument fixture', 'fixture-location.js', line);
                    construct('argument fixture', undefined, line);
                    check(locationConversions === (common ? 0 : 2),
                        C.name + ' ignored extra arguments must not execute conversions');
                    for (const extra of [[Symbol('option')],
                        ['fixture-location.js', Symbol('line')]]) {{
                        let rejected = false;
                        try {{construct('argument fixture', ...extra);}}
                        catch (e) {{check(e instanceof TypeError, 'actual Symbol rejection kind');rejected=true;}}
                        check(rejected === !common, C.name + ' extra Symbol policy');
                    }}
                    const events = [];
                    const options = new Proxy({{cause}}, {{
                        has(target, key) {{events.push('has:' + String(key));return Reflect.has(target,key);}},
                        get(target,key,receiver) {{events.push('get:' + String(key));return Reflect.get(target,key,receiver);}},
                    }});
                    const convertedMessage = {{toString() {{events.push('message');return 'converted';}}}};
                    const withOptions = construct(convertedMessage, options, line);
                    check(events.join(',') === 'message,has:cause,get:cause' &&
                        withOptions.cause === cause && withOptions.message === 'converted',
                        C.name + ' actual message/cause conversion order');
                    check(locationConversions === (common ? 0 : 2), 'options ignore location argument');
                }}
                if (typeof SuppressedError === 'function') {{
                    const cause = {{}}, suppressed = {{}}, e = new SuppressedError(cause, suppressed, 'x');
                    check(e.error === cause && e.suppressed === suppressed, 'suppressed identities');
                    check(keys(e) === [...legacy, ...(common ? ['stack'] : []), 'message',
                        'error', 'suppressed'].join(','), 'suppressed order');
                    retained.push(e);
                }}
                if (common) {{
                    for (const limit of [undefined, 'not numeric', null]) {{
                        Error.stackTraceLimit = limit;
                        const e = new Error('disabled', {{cause: retained}});
                        check(keys(e) === 'stack,message,cause' && e.stack === undefined &&
                            e.cause === retained, 'disabled capture still owns actual layout');
                    }}
                    Error.stackTraceLimit = 10;
                    const replacement = {{retained}};
                    const e = new Error('replaced');
                    e.stack = replacement;
                    retained.push(e, replacement);
                }}
                globalThis.retainedLayoutObjects = retained;
                const diagnostic = new TypeError('private diagnostic');
                if (common) {{
                    // These ordinary authored properties must not overwrite
                    // the reserved location used by native error reporting.
                    diagnostic.fileName = 'authored-not-the-source.js';
                    diagnostic.lineNumber = 999999;
                    diagnostic.columnNumber = 999999;
                }}
                return diagnostic;
            }})()"#
            );
            rooted!(&in(cx) let mut result = UndefinedValue());
            let compile_options =
                CompileOptionsWrapper::new(cx, c"native-error-object-layout.js".to_owned(), 1);
            assert!(
                evaluate_script(
                    cx,
                    global.handle(),
                    &script,
                    result.handle_mut(),
                    compile_options
                )
                .is_ok()
            );
            assert!(result.is_object());
            rooted!(&in(cx) let diagnostic = result.to_object());
            JS_GC(cx, GCReason::API);
            let (line, filename) = mozjs::rust::borrowed_error_report(cx, |cx, report| {
                if !JS_ErrorFromException(cx, diagnostic.handle().into(), report) {
                    return None;
                }
                let location = &(*report.report_)._base;
                let name = CStr::from_ptr(location.filename.data_).to_bytes().to_vec();
                Some((location.lineno, name))
            })
            .expect("native error report");
            assert!(line > 0 && line < 999999);
            assert_eq!(filename, b"native-error-object-layout.js");
            let followup = r#"(() => {
                const values = globalThis.retainedLayoutObjects;
                if (!values.length || !values.every(x => typeof x === 'object')) return false;
                const error = values.find(x => x.message === 'authored');
                if (!error || typeof error.stack !== 'string' || error.cause.identity !== 'Error') return false;
                const replacement = values.find(x => x.retained === values);
                return !replacement || values.some(x => x.stack === replacement);
            })()"#;
            let compile_options = CompileOptionsWrapper::new(
                cx,
                c"native-error-object-layout-after-gc.js".to_owned(),
                1,
            );
            assert!(
                evaluate_script(
                    cx,
                    global.handle(),
                    followup,
                    result.handle_mut(),
                    compile_options
                )
                .is_ok()
            );
            assert!(result.is_boolean() && result.to_boolean());
        }
    }
}
