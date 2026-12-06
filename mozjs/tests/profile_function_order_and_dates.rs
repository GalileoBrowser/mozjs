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
fn native_function_order_and_legacy_dates_follow_the_owning_realm() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    for compact in [true, false, true, false] {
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
                + r#"
(() => {
    'use strict';
    const check = (value, label) => { if (!value) throw new Error(label); };
    const keys = value => Object.getOwnPropertyNames(value).join(',');
    const make = [() => function Named(a,b) {}, () => class Named {},
                  () => function* Named(a,b) {}, () => function Named(a,b) { 'use strict'; }];
    for (const create of make) {
        for (const access of [f => {}, f => { void f.prototype; }, f => { void f.name; },
                              f => { void f.missing; }, f => { f.extra = 1; }]) {
            const f = create();
            access(f);
            const actual = keys(f);
            if (compact) {
                check(actual === 'length,name,prototype' || actual === 'length,name,prototype,extra',
                    'metadata must precede prototype and authored additions: ' + actual);
            }
            check(f.name === 'Named' && f.prototype && typeof f.prototype === 'object',
                'native metadata and prototype values preserved');
            const prototype = Object.getOwnPropertyDescriptor(f,'prototype');
            check(!prototype.configurable && !prototype.enumerable, 'prototype descriptor preserved');
        }
    }
    const ordinary = function Named(a,b) {};
    check(keys(ordinary) === (compact ? 'length,name,prototype' : 'prototype,length,name'),
        'realm-selected enumeration order');
    // Sloppy functions in V8 also own legacy `arguments` and `caller` data
    // properties. SpiderMonkey's shared Function.prototype poison accessors
    // remain a separate compatibility gap; do not encode their absence as a
    // Chromium invariant while checking the common intrinsic property order.
    const sloppy = Function('return function Sloppy(value) { return value; }')();
    const sloppyKeys = Object.getOwnPropertyNames(sloppy);
    check(sloppy(7) === 7 && sloppy.name === 'Sloppy' && sloppy.length === 1,
        'sloppy function metadata and invocation preserved');
    if (compact) check(sloppyKeys.indexOf('length') < sloppyKeys.indexOf('name') &&
        sloppyKeys.indexOf('name') < sloppyKeys.indexOf('prototype'), 'sloppy intrinsic relative order');
    const arrow = x => x;
    check(keys(arrow) === 'length,name' && !Object.hasOwn(arrow,'prototype'), 'arrow has no prototype');
    const deleted = function Original(a) {};
    delete deleted.length;
    delete deleted.name;
    void deleted.prototype;
    check(!Object.hasOwn(deleted,'length') && !Object.hasOwn(deleted,'name'),
        'lazy resolution must not recreate deleted metadata');
    Object.defineProperty(deleted,'name',{value:'Readded', configurable:true});
    check(deleted.name === 'Readded' && keys(deleted) === 'prototype,name',
        'authored redefinition retains ordinary insertion semantics');
    function replacePrototype(target, value) { target.prototype = value; }
    for (let iteration = 0; iteration < 256; iteration++) {
        const target = function Target(argument) {};
        const removedMetadata = (iteration & 1) === 0;
        if (removedMetadata) {
            delete target.length;
            delete target.name;
        }
        const prototype = {iteration};
        // Exercise one warm property-store site with functions whose shapes
        // can match even though deleted lazy metadata has different history.
        replacePrototype(target, prototype);
        check(target.prototype === prototype, 'prototype assignment keeps its value');
        check(keys(target) === (removedMetadata ? 'prototype' : compact
              ? 'length,name,prototype' : 'prototype,length,name'),
              'hot prototype stores retain metadata order and deletion history');
        check(removedMetadata ? !Object.hasOwn(target,'length') &&
              !Object.hasOwn(target,'name') : target.length === 1 && target.name === 'Target',
              'hot prototype stores retain native metadata values');
    }
    const inferred = { method: function() {}, nested: { another: () => 1 } };
    check(inferred.method.name === 'method' && inferred.nested.another.name === 'another',
        'inferred function names are retained');
    const genProto = Object.getPrototypeOf(function*(){});
    check(Reflect.ownKeys(genProto).map(String).join(',') ===
        (compact ? 'prototype,constructor,Symbol(Symbol.toStringTag)' :
                   'constructor,prototype,Symbol(Symbol.toStringTag)'), 'generator native prototype order');
    const constructor = Object.getOwnPropertyDescriptor(genProto,'constructor');
    check(!constructor.writable && !constructor.enumerable && constructor.configurable,
        'generator constructor link attributes');

    for (const [text,year,month,day] of [['February 2004',2004,1,1],['2004 February',2004,1,1],
        ['Mar 12',2001,2,12],['Apr 32',2032,3,1],['May 0',2000,4,1],['Jun 75',1975,5,1]]) {
        const date = new Date(text);
        if (compact) check(date.getFullYear() === year && date.getMonth() === month && date.getDate() === day,
            'named-month partial date: ' + text);
        else check(Number.isNaN(date.getTime()), 'Gecko partial-date rejection: ' + text);
    }
    if (compact) {
        for (const number of ['4294967296','4294967297','2147483648','18446744073709551617']) {
            for (const text of ['Jan ' + number, number + ' January',
                                'Jan ' + number + ' 12:34 UTC', number + ' January 12:34 UTC']) {
                check(Number.isNaN(Date.parse(text)), 'overflowed numeric component rejected: ' + text);
            }
        }
        for (const text of ['February 0000000000000000000000000001',
                            '0000000000000000000000000001 February']) {
            const date = new Date(text);
            check(date.getFullYear() === 2001 && date.getMonth() === 1 && date.getDate() === 1,
                'leading zeroes do not imply numeric overflow');
        }
    }
    const leapSecond = Date.parse('07/15/2020 23:59:60 UTC');
    check(compact ? Number.isNaN(leapSecond) : leapSecond === Date.UTC(2020,6,16),
        'legacy leap-second policy');
    if (compact) {
        for (const text of ['July 1 2020 25:00:00 UTC','July 1 2020 23:60:00 UTC',
                            'July 1 2020 24:00:01 UTC','July 1 2020 24:00:00.001 UTC']) {
            check(Number.isNaN(Date.parse(text)), 'legacy time overflow rejection: ' + text);
        }
    }
    for (const [text,expected] of [['2020-07-01T00:00:00Z',Date.UTC(2020,6,1)],
        ['July 1 2020 24:00:00 UTC',Date.UTC(2020,6,2)],
        ['July 1 2020 23:59:59 UTC',Date.UTC(2020,6,1,23,59,59)]]) {
        check(Date.parse(text) === expected, 'ordinary date semantics: ' + text);
    }
    return true;
})()
"#;
            rooted!(&in(context) let mut result = UndefinedValue());
            let compile_options =
                CompileOptionsWrapper::new(context, c"profile-order-dates.js".to_owned(), 0);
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
