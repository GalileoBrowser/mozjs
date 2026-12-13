/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::ptr;

use mozjs::jsapi::OnNewGlobalHookOption;
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::JS_NewGlobalObject;
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

#[test]
fn collection_limits_are_real_and_realm_owned() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();

    // Revisit both policies in one runtime: the prior realm's mutated limit
    // must not become the next realm's default.
    for chrome in [true, false, true, false] {
        let mut options = RealmOptions::default();
        options.creationOptions_.v8ErrorStackLimits_ = chrome;
        unsafe {
            rooted!(&in(context) let global = JS_NewGlobalObject(
                context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global.is_null());
            let mut realm = AutoRealm::new_from_handle(context, global.handle());
            let context = &mut realm;
            let script = format!(
                r#"(() => {{
                const chrome = {chrome};
                const check = (condition, label) => {{
                    if (!condition) throw new Error('native collection assertion ' + label);
                }};
                const descriptor = Object.getOwnPropertyDescriptor(Error, 'stackTraceLimit');
                check(Error.stackTraceLimit === (chrome ? 10 : 128), 'realm default');
                check(descriptor.writable && descriptor.enumerable && descriptor.configurable,
                    'constructor descriptor');
                function collect(depth, custom) {{
                    if (depth) return collect(depth - 1, custom);
                    if (!custom) return new Error('anonymous local test');
                    const object = {{}};
                    Error.captureStackTrace(object);
                    return object;
                }}
                const frames = object => typeof object.stack === 'string'
                    ? object.stack.split('\n').filter(line => chrome
                        ? /^\s+at /.test(line) : Boolean(line)).length : 0;
                for (const [limit, expected] of [[0,0], [-0,0], [1,1], [3,3],
                    [25.9,25], [128,128], [129,chrome ? 129 : 128],
                    [NaN,0], [-Infinity,0], [-1,0]]) {{
                    Error.stackTraceLimit = limit;
                    for (const custom of [false, true])
                        check(frames(collect(160, custom)) === expected, 'numeric budget');
                }}
                Error.stackTraceLimit = Infinity;
                for (const custom of [false, true]) {{
                    const actual = frames(collect(160, custom));
                    check(chrome ? actual > 128 : actual === 128, 'unbounded/capped budget');
                }}
                for (const value of [null, 'not numeric',
                    {{valueOf() {{ throw new Error('must not coerce'); }}}}]) {{
                    Error.stackTraceLimit = value;
                    for (const custom of [false, true])
                        check(collect(160, custom).stack === (chrome ? undefined : ''),
                            'non-numeric policy');
                }}
                Error.stackTraceLimit = undefined;
                check(collect(20, false).stack === undefined &&
                    collect(20, true).stack === undefined, 'undefined disables');
                delete Error.stackTraceLimit;
                check(collect(20, false).stack === undefined &&
                    collect(20, true).stack === undefined, 'deleted disables');
                let getterCalls = 0;
                Object.defineProperty(Error, 'stackTraceLimit', {{
                    get() {{ getterCalls++; throw new Error('must not call getter'); }},
                    configurable: true,
                }});
                for (const custom of [false, true]) {{
                    const object = collect(160, custom);
                    check(chrome ? object.stack === undefined : frames(object) === 128,
                        'pure accessor policy');
                }}
                check(getterCalls === 0, 'no getter side effects');
                Object.defineProperty(Error, 'stackTraceLimit', {{
                    value: 2, writable: true, enumerable: true, configurable: true,
                }});
                function implicit(depth) {{
                    if (depth) return implicit(depth - 1);
                    return null.missing;
                }}
                let caughtImplicit = false;
                try {{ implicit(20); }}
                catch (error) {{
                    caughtImplicit = true;
                    check(error instanceof TypeError, 'implicit error kind');
                    check(frames(error) === 2, 'implicit error budget');
                }}
                check(caughtImplicit, 'implicit operation must throw');
                Error.stackTraceLimit = 1;
                const target = {{}};
                function inside(depth) {{
                    if (depth) return inside(depth - 1);
                    Error.captureStackTrace(target, cut);
                }}
                function cut() {{ inside(20); }}
                function outside(depth) {{
                    if (depth) return outside(depth - 1);
                    cut();
                }}
                outside(20);
                check(frames(target) === 1 && !target.stack.includes('inside') &&
                    !target.stack.includes('cut'), 'filtered frames do not spend budget');
                const absent = {{}};
                Error.captureStackTrace(absent, function notOnStack() {{}});
                check(frames(absent) === 0, 'absent constructor filter');
                Error.stackTraceLimit = 7;
                return true;
            }})()"#
            );
            rooted!(&in(context) let mut result = UndefinedValue());
            let compile_options =
                CompileOptionsWrapper::new(context, c"native-error-stack-limits.js".to_owned(), 0);
            assert!(
                evaluate_script(
                    context,
                    global.handle(),
                    &script,
                    result.handle_mut(),
                    compile_options
                )
                .is_ok()
            );
            assert!(result.is_boolean() && result.to_boolean());
        }
    }
}
