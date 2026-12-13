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
fn iterator_sequencing_and_async_wait_use_native_algorithms_in_release_realms() {
    let engine = JSEngine::init().unwrap();
    // Atomics.waitAsync requires a promise dispatcher, including for immediate
    // results. The standalone test has no browser event loop.
    let mut runtime = Runtime::new_with_internal_job_queue(engine.handle());
    let context = runtime.cx();
    for compact in [false, true] {
        let mut options = RealmOptions::default();
        options.creationOptions_.compactNativeFunctionSource_ = compact;
        options.creationOptions_.sharedMemoryAndAtomics_ = true;
        unsafe {
            rooted!(&in(context) let global = JS_NewGlobalObject(
                context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global.is_null());
            let mut realm = AutoRealm::new_from_handle(context, global.handle());
            let context = &mut realm;
            let source = r#"(() => {
                'use strict';
                const check = (ok, label) => { if (!ok) throw Error(label); };
                const fails = fn => { try { fn(); } catch(e) { return e instanceof TypeError; } return false; };
                check(Iterator.concat.length === 0 && Iterator.concat.name === 'concat', 'native metadata');
                check(fails(() => new Iterator.concat()), 'not a constructor');
                check([...Iterator.concat([1,2], new Set([3,4]))].join() === '1,2,3,4', 'sequencing');
                check([...Iterator.concat()].length === 0, 'empty sequence');
                check(fails(() => Iterator.concat('text')) && fails(() => Iterator.concat(1)), 'reject primitives');
                const events = [];
                const iterable = label => ({
                    get [Symbol.iterator]() {
                        events.push('get ' + label);
                        return function() {
                            events.push('open ' + label);
                            return {next() { return {value:label,done:false}; },
                                    return() { events.push('close ' + label); return {done:true}; }};
                        };
                    }
                });
                const sequence = Iterator.concat(iterable('a'), iterable('b'));
                check(events.join() === 'get a,get b', 'capture methods eagerly, open lazily');
                check(sequence.next().value === 'a', 'first native yield');
                sequence.return();
                check(events.join() === 'get a,get b,open a,close a', 'close only active iterator');
                events.length = 0;
                const unopened = Iterator.concat(iterable('c'));
                unopened.return();
                check(events.join() === 'get c', 'return before first next');
                const token = {};
                let closed = 0;
                const broken = {[Symbol.iterator]() { return {next() {throw token;}, return() {closed++; return {};}}; }};
                try { Iterator.concat(broken).next(); throw Error('must throw'); }
                catch(e) { check(e === token, 'preserve iterator exception identity'); }
                check(closed === 0, 'next exception does not close iterator');
                const cells = new Int32Array(new SharedArrayBuffer(4));
                const unequal = Atomics.waitAsync(cells,0,1);
                check(unequal.async === false && unequal.value === 'not-equal', 'native waitAsync mismatch');
                const timeout = Atomics.waitAsync(cells,0,0,0);
                check(timeout.async === false && timeout.value === 'timed-out', 'native waitAsync zero timeout');
                check(fails(() => Atomics.waitAsync(new Int32Array(1),0,0)), 'must require shared storage');
                check(fails(() => Atomics.waitAsync(new Uint8Array(new SharedArrayBuffer(4)),0,0)), 'validate element type');
                return true;
            })()"#;
            let compile =
                CompileOptionsWrapper::new(context, c"native-language-features.js".to_owned(), 0);
            rooted!(&in(context) let mut result = UndefinedValue());
            assert!(evaluate_script(
                context,
                global.handle(),
                source,
                result.handle_mut(),
                compile
            )
            .is_ok());
            assert!(result.get().is_boolean() && result.get().to_boolean());
        }
    }
}
