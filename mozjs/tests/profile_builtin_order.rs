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
fn native_builtin_initialization_order_preserves_methods_descriptors_and_realm_policy() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    for compact in [false, true, false, true] {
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
                + include_str!("fixtures/builtin_order_reference.js")
                + r#"
'use strict';
(() => {
    'use strict';
    const check = (condition, label) => { if (!condition) throw Error(label); };
    const targets = {
        Object, 'Object.prototype':Object.prototype, 'Function.prototype':Function.prototype,
        Array, 'Array.prototype':Array.prototype, 'String.prototype':String.prototype,
        Number, 'Number.prototype':Number.prototype, Math, JSON, Date,
        'Date.prototype':Date.prototype, Promise, Reflect, 'RegExp.prototype':RegExp.prototype,
        Symbol, 'Map.prototype':Map.prototype, 'Set.prototype':Set.prototype, Intl,
        'Intl.DateTimeFormat.prototype':Intl.DateTimeFormat.prototype, Error,
        'ArrayBuffer.prototype':ArrayBuffer.prototype,
        'TypedArray.prototype':Object.getPrototypeOf(Uint8Array.prototype), BigInt,
    };
    const observed = [];
    for (const label of Object.keys(targets)) {
        for (const name of Object.getOwnPropertyNames(targets[label])) observed.push(label+'.'+name);
    }
    // This test covers initialization order independently of runtime feature
    // prefs. Omitted experimental APIs are not synthesized by the order policy.
    const present = new Set(observed);
    const expected = capturedBuiltinOrder[compact ? 'chrome' : 'firefox'].filter(x => present.has(x));
    const included = new Set(expected), actual = observed.filter(x => included.has(x));
    const row = new Uint16Array(expected.length+1);
    for (const name of actual) {
        let diagonal = 0;
        for (let i=1; i<=expected.length; i++) {
            const previous = row[i];
            row[i] = name === expected[i-1] ? diagonal+1 : Math.max(row[i],row[i-1]);
            diagonal = previous;
        }
    }
    const agreement = 2*row[expected.length]/(expected.length+actual.length);
    check(agreement >= (compact ? .94 : .99), 'native order agreement: '+agreement);

    check(Object.getPrototypeOf([]) === Array.prototype, 'native array prototype');
    check(Array.prototype[Symbol.iterator] === Array.prototype.values, 'array iterator alias identity');
    check(Set.prototype.keys === Set.prototype.values, 'set iterator alias identity');
    check(Date.prototype.toGMTString === Date.prototype.toUTCString, 'date alias identity');
    check(String.prototype.trimLeft === String.prototype.trimStart, 'string alias identity');
    check(Number.parseInt === parseInt && Number.parseFloat === parseFloat, 'number global alias identity');
    const maximum = Object.getOwnPropertyDescriptor(Number,'MAX_VALUE');
    check(maximum.value === Number.MAX_VALUE && !maximum.writable && !maximum.enumerable && !maximum.configurable,
          'permanent constant descriptor');
    const size = Object.getOwnPropertyDescriptor(Map.prototype,'size');
    const map = new Map([[1,2]]);
    check(size.get.call(map) === 1 && map.get(1) === 2 && typeof size.get === 'function' && !size.set,
          'genuine native accessor and methods');
    let brandError = false;
    try { size.get.call({}); } catch (e) { brandError = e instanceof TypeError; }
    check(brandError, 'native getter brand enforcement');
    const descriptor = Object.getOwnPropertyDescriptor(Object,'assign');
    check(descriptor.writable && descriptor.configurable && !descriptor.enumerable,
          'native method descriptor');
    check(Object.assign({a:1},{b:2}).b === 2 && /x/.test('x') && Math.abs(-3) === 3,
          'native method behavior');
    const symbols = Object.getOwnPropertySymbols(Array.prototype);
    check(symbols.includes(Symbol.iterator) && symbols.includes(Symbol.unscopables), 'native symbols retained');
    const before = Object.getOwnPropertyNames(Object).join(',');
    Object.extra = 1;
    check(Object.getOwnPropertyNames(Object).join(',') === before+',extra', 'authored additions retain insertion order');
    delete Object.extra;
    return true;
})()
"#;
            rooted!(&in(context) let mut result = UndefinedValue());
            let compile_options =
                CompileOptionsWrapper::new(context, c"profile-builtin-order.js".to_owned(), 0);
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
