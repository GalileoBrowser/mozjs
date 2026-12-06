/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::ptr::{self, NonNull};

use mozjs::context::{JSContext, RawJSContext};
use mozjs::jsapi::{CallArgs, GCReason, OnNewGlobalHookOption, Value};
use mozjs::jsval::{DoubleValue, UndefinedValue};
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{
    JS_DefineFunction, JS_DefineProperty, JS_GC, JS_NewGlobalObject, JS_WrapValue,
};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

// These callbacks deliberately collect while native sorting has suspended
// around a comparator or while its comparison result is being coerced.
unsafe extern "C" fn force_gc(raw: *mut RawJSContext, argc: u32, vp: *mut Value) -> bool {
    let mut context = JSContext::from_ptr(NonNull::new(raw).unwrap());
    let args = CallArgs::from_vp(vp, argc);
    JS_GC(&mut context, GCReason::API);
    args.rval().set(UndefinedValue());
    true
}

unsafe extern "C" fn native_compare(raw: *mut RawJSContext, argc: u32, vp: *mut Value) -> bool {
    let mut context = JSContext::from_ptr(NonNull::new(raw).unwrap());
    let args = CallArgs::from_vp(vp, argc);
    if argc != 2 || !args.get(0).is_number() || !args.get(1).is_number() {
        mozjs::jsapi::JS_ReportErrorASCII(raw, c"numeric comparator expects two numbers".as_ptr());
        return false;
    }
    JS_GC(&mut context, GCReason::API);
    args.rval().set(DoubleValue(
        args.get(0).to_number() - args.get(1).to_number(),
    ));
    true
}

#[test]
fn compact_realm_small_array_sort_is_stable_and_preserves_native_exception_semantics() {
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
            // Use a separate compartment so the callable wrapper takes the
            // native slow path and enters the comparator's owning realm.
            let foreign_options = RealmOptions::default();
            rooted!(&in(context) let foreign_global = JS_NewGlobalObject(
                context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*foreign_options,
            ));
            assert!(!foreign_global.is_null());
            rooted!(&in(context) let mut foreign_tools = UndefinedValue());
            {
                let mut foreign_realm =
                    AutoRealm::new_from_handle(context, foreign_global.handle());
                let context = &mut foreign_realm;
                assert!(
                    !JS_DefineFunction(
                        context,
                        foreign_global.handle(),
                        c"forceGC".as_ptr(),
                        Some(force_gc),
                        0,
                        0
                    )
                    .is_null()
                );
                let options = CompileOptionsWrapper::new(
                    context,
                    c"foreign-sort-comparator.js".to_owned(),
                    0,
                );
                assert!(evaluate_script(context, foreign_global.handle(), r#"({
                    compare: function(a,b) {
                        'use strict';
                        if (this !== undefined || arguments.length !== 2) throw Error('foreign comparator call');
                        forceGC();
                        return a.key-b.key;
                    },
                    names: Object.getOwnPropertyNames
                })"#, foreign_tools.handle_mut(), options).is_ok());
            }
            let mut realm = AutoRealm::new_from_handle(context, global.handle());
            let context = &mut realm;
            assert!(JS_WrapValue(context, foreign_tools.handle_mut()));
            assert!(JS_DefineProperty(
                context,
                global.handle(),
                c"foreignTools".as_ptr(),
                foreign_tools.handle(),
                0
            ));
            assert!(
                !JS_DefineFunction(
                    context,
                    global.handle(),
                    c"forceGC".as_ptr(),
                    Some(force_gc),
                    0,
                    0
                )
                .is_null()
            );
            assert!(
                !JS_DefineFunction(
                    context,
                    global.handle(),
                    c"nativeCompare".as_ptr(),
                    Some(native_compare),
                    2,
                    0
                )
                .is_null()
            );
            let script = format!("const compact = {compact};\nconst nativeReference = {};\n", include_str!("fixtures/chromium_small_sort_traces.json"))
                + r#"
(() => {
    const check = (value, label) => { if (!value) throw new Error(label); };
    for (let size = 0; size <= 130; size++) {
        const items = Array.from({length:size}, (_, index) => ({key:(index * 37) % 13, index}));
        items.sort((a,b) => a.key - b.key);
        for (let i = 1; i < items.length; i++) {
            check(items[i-1].key <= items[i].key, 'numeric order across run boundary');
            if (items[i-1].key === items[i].key)
                check(items[i-1].index < items[i].index, 'stable equal values');
        }
        const unchanged = Array.from({length:size}, (_, i) => i);
        const expected = unchanged.join(',');
        unchanged.sort(() => NaN);
        check(unchanged.join(',') === expected, 'NaN is equal');
    }
    if (compact) {
        for (const size of [3,17,63]) {
            const values = Array.from({length:size}, (_, i) => i);
            values.sort(() => -1);
            check(values.every((value,index) => value === size - index - 1),
                'strict descending natural run');
            const ascending = Array.from({length:size}, (_, i) => i);
            ascending.sort(() => 1);
            check(ascending.every((value,index) => value === index), 'nondecreasing natural run');
        }
        // Recorded native Chromium results exercise both sides of the tiny
        // insertion threshold, including comparator side-effect ordering.
        for (const size of Object.keys(nativeReference).map(Number).filter(size => size < 64)) {
            const values = Array.from({length:size}, (_,i) => (i*7+3)%11);
            const trace=[];
            values.sort((a,b) => { trace.push([a,b]); return ((a*31+b*17)%3)-1; });
            check(values.join('') === nativeReference[size].result, 'native inconsistent order at size '+size);
            check(JSON.stringify(trace) === JSON.stringify(nativeReference[size].trace), 'native comparator trace at size '+size);
        }
        const calls = [];
        const values = [4,1,3,2];
        values.sort((a,b) => { calls.push(a + ':' + b); return a-b; });
        check(calls.join(',') === '1:4,3:4,3:1,2:3,2:1',
            'native tiny-array binary-insertion comparison order');
        check(values.join(',') === '1,2,3,4', 'binary insertion result');
    }
    function strictlyNamed(a,b) { 'use strict'; }
    check(foreignTools.names(strictlyNamed).join(',') ===
          (compact ? 'length,name,prototype' : 'prototype,length,name'),
          'borrowed foreign ownKeys preserves function owning-realm policy');
    const foreignValues = [{key:4},{key:1},{key:3},{key:2}];
    foreignValues.sort(foreignTools.compare);
    check(foreignValues.map(value => value.key).join(',') === '1,2,3,4',
          'cross-compartment comparator roots arguments through forced collection');
    check([9,3,7,1,5].sort(nativeCompare).join(',') === '1,3,5,7,9',
          'native comparator slow path survives collection');

    // Side effects and object property reads prevent numeric-comparator
    // pattern matching, so hot calls exercise the resumable native sorter.
    let hotCalls = 0;
    function hotCompare(a,b) {
        hotCalls++;
        if ((hotCalls & 1023) === 0) forceGC();
        return a.key-b.key;
    }
    let rectifierCollect = false, rectifierCalls = 0;
    function rectifierCompare(a,b,missing) {
        check(arguments.length === 2 && missing === undefined, 'rectifier supplies missing argument');
        rectifierCalls++;
        if (rectifierCollect) forceGC();
        return a.key-b.key;
    }
    for (let iteration = 0; iteration < 1500; iteration++) {
        for (const compare of [hotCompare,rectifierCompare]) {
            const values = [{key:4},{key:1},{key:3},{key:2}];
            values.sort(compare);
            check(values.map(value => value.key).join(',') === '1,2,3,4', 'hot native comparator resume');
        }
    }
    rectifierCollect = true;
    const rectified = [{key:5},{key:2},{key:4},{key:1},{key:3}];
    rectified.sort(rectifierCompare);
    check(rectified.map(value => value.key).join(',') === '1,2,3,4,5' && rectifierCalls > 1500 && hotCalls > 1500,
          'hot nargs>2 comparator survives collection while native sort yields');
    const collected = [{key:6},{key:2},{key:5},{key:1},{key:4},{key:3}];
    collected.sort((a,b) => {
        forceGC();
        return {valueOf() { forceGC(); return a.key-b.key; }};
    });
    check(collected.map(value => value.key).join(',') === '1,2,3,4,5,6',
          'held pivot, comparison values and result survive comparator/coercion collection');

    const sparse = [3,,undefined,2,,1];
    sparse.sort((a,b) => {
        check(a !== undefined && b !== undefined, 'undefined never passed to comparator');
        return a-b;
    });
    check(sparse.length === 6 && sparse.slice(0,3).join(',') === '1,2,3', 'sparse values sorted');
    check(Object.hasOwn(sparse,3) && sparse[3] === undefined &&
          !Object.hasOwn(sparse,4) && !Object.hasOwn(sparse,5), 'undefined before trailing holes');
    let calls = 0, conversions = 0;
    const converted = [7,2,8,1,3];
    converted.sort((a,b) => {
        calls++;
        return {valueOf() { conversions++; return a-b; }};
    });
    check(converted.join(',') === '1,2,3,7,8' && calls === conversions,
        'each comparison result converted once');
    const original = [9,3,7,1], error = {};
    let propagated = false;
    try { original.sort(() => ({valueOf() { throw error; }})); }
    catch (caught) { propagated = caught === error; }
    check(propagated && original.join(',') === '9,3,7,1', 'exception before writeback');
    let symbolTypeError = false;
    try { [4,2].sort(() => Symbol()); }
    catch (error) { symbolTypeError = error instanceof TypeError; }
    check(symbolTypeError, 'Symbol comparator result throws TypeError');
    const nested = [5,2,4,1,3];
    nested.sort((a,b) => {
        check([8,6,7].sort((x,y) => x-y).join(',') === '6,7,8', 'reentrant native sort');
        return a-b;
    });
    check(nested.join(',') === '1,2,3,4,5', 'outer coroutine state survives nested sort');
    return true;
})()
"#;
            rooted!(&in(context) let mut result = UndefinedValue());
            let compile_options =
                CompileOptionsWrapper::new(context, c"profile-array-sort.js".to_owned(), 0);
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
