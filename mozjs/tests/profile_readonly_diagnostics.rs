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
    evaluate_script, CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS,
};

#[test]
fn readonly_diagnostics_use_actual_native_keys_and_safe_receiver_metadata() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    for compact in [true, false, true] {
        let mut options = RealmOptions::default();
        options.creationOptions_.compactNativeFunctionSource_ = compact;
        unsafe {
            rooted!(&in(context) let global = JS_NewGlobalObject(
                context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global.is_null());
            let mut realm = AutoRealm::new_from_handle(context, global.handle());
            let context = &mut realm;
            let script = format!("const compact = {compact};\n")
                + r#"(() => {
                'use strict';
                const check = (ok, label) => { if (!ok) throw Error(label); };
                const assign = (object, key) => {
                    try { object[key] = 2; }
                    catch(error) { check(error instanceof TypeError, 'native error class'); return error.message; }
                    throw Error('assignment must fail');
                };
                const plain = Object.freeze({a:1});
                check(assign(plain,'a') === (compact
                    ? "Cannot assign to read only property 'a' of object '#<Object>'"
                    : '"a" is read-only'), 'owning-realm diagnostic');
                if (compact) {
                    class Named { x=1; }
                    check(assign(Object.freeze(new Named()),'x') ===
                        "Cannot assign to read only property 'x' of object '#<Named>'", 'native class constructor');
                    check(assign(Object.freeze([1]),0) ===
                        "Cannot assign to read only property '0' of object '[object Array]'", 'actual index and array');
                    const symbol = Symbol('label');
                    check(assign(Object.freeze({[symbol]:1}),symbol) ===
                        "Cannot assign to read only property 'Symbol(label)' of object '#<Object>'", 'symbol key');
                    const nulProto = Object.freeze(Object.assign(Object.create(null),{x:1}));
                    check(assign(nulProto,'x') ===
                        "Cannot assign to read only property 'x' of object '[object Object]'", 'null prototype');
                    let accesses=0;
                    const noHooks = {x:1};
                    Object.defineProperty(noHooks,'constructor',{get(){accesses++;throw Error('must not run');}});
                    Object.freeze(noHooks);
                    check(assign(noHooks,'x') ===
                        "Cannot assign to read only property 'x' of object '[object Object]'" && accesses===0,
                        'constructor accessor not invoked');
                    function Replacement() {}
                    Object.defineProperty(Replacement,'name',{get(){accesses++;throw Error('must not run');}});
                    check(assign(Object.freeze({x:1,constructor:Replacement}),'x') ===
                        "Cannot assign to read only property 'x' of object '#<Replacement>'" && accesses===0,
                        'intrinsic function name, no public getter');
                    const key = "space ' quote\n雪";
                    check(assign(Object.freeze({[key]:1}),key) ===
                        "Cannot assign to read only property '"+key+"' of object '#<Object>'", 'actual UTF-8 property');
                }
                return true;
            })()"#;
            let compile = CompileOptionsWrapper::new(context, c"profile-readonly.js".to_owned(), 0);
            rooted!(&in(context) let mut result = UndefinedValue());
            assert!(evaluate_script(
                context,
                global.handle(),
                &script,
                result.handle_mut(),
                compile
            )
            .is_ok());
            assert!(result.is_boolean() && result.to_boolean());
        }
    }
}
