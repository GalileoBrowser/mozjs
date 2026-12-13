/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::ptr;

use mozjs::jsapi::{GCReason, OnNewGlobalHookOption};
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{ClearKeptObjects, JS_GC, JS_NewGlobalObject};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

#[test]
fn weak_refs_keep_symbols_for_one_job_and_release_unreachable_targets() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    for compact in [false, true] {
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
            let steps = [
                (
                    false,
                    r#"
                    function rejects(value) {
                        try { new WeakRef(value); } catch (e) { return e instanceof TypeError; }
                        return false;
                    }
                    class Ref extends WeakRef {}
                    const permanent = new Ref(Symbol.iterator);
                    const transient = new Ref(Symbol("temporary"));
                    let live = Symbol("live"), boxed = Object(live);
                    const first = new WeakRef(live), second = new Ref(live);
                    const object = new WeakRef(boxed);
                    const plain = new WeakRef({});
                    const other = new WeakRef(Symbol("live"));
                    const map = new WeakMap([[live, 1]]);
                    const set = new WeakSet([live]);
                    [Symbol.for("registered"), 7, null, undefined, false, "primitive"].every(rejects)
                        && first.deref() === live && other.deref() !== live
                        && object.deref() === boxed && second instanceof Ref
                        && Reflect.ownKeys(first).length === 0
                "#,
                ),
                // Even targets without another owner must survive a collection in this job.
                (
                    false,
                    r#"
                    transient.deref().description === "temporary" && !!plain.deref()
                        && first.deref() === second.deref() && object.deref() === boxed
                "#,
                ),
                (
                    true,
                    r#"
                    transient.deref() === undefined && other.deref() === undefined
                        && plain.deref() === undefined && permanent.deref() === Symbol.iterator
                        && object.deref() === boxed && map.get(first.deref()) === 1
                        && set.has(second.deref()) && first.deref() === live
                "#,
                ),
                // After a job boundary, deref only the first reference. That should keep
                // the same symbol observable through every other reference in this job.
                (
                    true,
                    r#"
                    const observed = first.deref() === live;
                    live = boxed = null;
                    observed
                "#,
                ),
                (
                    false,
                    r#"
                    typeof first.deref() === "symbol" && first.deref() === second.deref()
                        && map.get(second.deref()) === 1
                "#,
                ),
                (
                    true,
                    r#"
                    first.deref() === undefined && second.deref() === undefined
                        && object.deref() === undefined && permanent.deref() === Symbol.iterator
                "#,
                ),
            ];
            for (step, (end_job, script)) in steps.into_iter().enumerate() {
                if end_job {
                    ClearKeptObjects(context);
                }
                JS_GC(context, GCReason::API);
                JS_GC(context, GCReason::API);
                rooted!(&in(context) let mut result = UndefinedValue());
                let opts =
                    CompileOptionsWrapper::new(context, c"weak-ref-symbols.js".to_owned(), 1);
                assert!(
                    evaluate_script(context, global.handle(), script, result.handle_mut(), opts)
                        .is_ok(),
                    "failed to run step {step} with compact={compact}"
                );
                assert!(
                    result.is_boolean() && result.to_boolean(),
                    "failed step {step} with compact={compact}"
                );
            }
            ClearKeptObjects(context);
        }
    }
}
