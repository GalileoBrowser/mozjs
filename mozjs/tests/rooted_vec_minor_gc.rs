/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

use std::ptr;

use mozjs::context::JSContext;
use mozjs::gc::{RootableVec, RootedVec};
use mozjs::jsapi::{
    GCReason, HandleValueArray, Heap, JS_GetGCParameter, JSGCParamKey, OnNewGlobalHookOption,
};
use mozjs::jsval::{ObjectValue, StringValue};
use mozjs::realm::AutoRealm;
use mozjs::rust::wrappers2::{
    GetArrayLength, JS_GC, JS_NewGlobalObject, JS_NewPlainObject, JS_NewStringCopyN, NewArrayObject,
};
use mozjs::rust::{JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS};
use mozjs::{rooted, rooted_vec};

#[test]
fn vector_values_follow_minor_collection() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    unsafe {
        rooted!(&in(context) let global = JS_NewGlobalObject(
            context,
            &SIMPLE_GLOBAL_CLASS,
            ptr::null_mut(),
            OnNewGlobalHookOption::FireOnNewGlobalHook,
            &*RealmOptions::default(),
        ));
        assert!(!global.get().is_null());
        let mut realm = AutoRealm::new_from_handle(context, global.handle());
        let context = &mut realm;

        // This independent native stack root keeps the canary alive even in
        // the defective implementation. Never dereference the vector's copy
        // after a collection; compare it with the updated native root instead.
        rooted!(&in(context) let canary = JS_NewPlainObject(context));
        assert!(!canary.get().is_null());
        let original = canary.get();
        rooted_vec!(let mut values);
        values.push(ObjectValue(canary.get()));
        let before = JS_GetGCParameter(context.raw_cx(), JSGCParamKey::JSGC_MINOR_GC_NUMBER);
        let mut collected = false;
        for index in 0..1_000_000 {
            assert!(!JS_NewPlainObject(context).is_null());
            if index % 256 == 0
                && JS_GetGCParameter(context.raw_cx(), JSGCParamKey::JSGC_MINOR_GC_NUMBER) != before
            {
                collected = true;
                break;
            }
        }
        let updated = values[0] == ObjectValue(canary.get());
        // Clear before assertion unwinding so even the negative control never
        // presents an obsolete value to a later full collection.
        values.clear();
        assert!(collected, "test must exercise a minor collection");
        assert_ne!(canary.get(), original, "test must move its live canary");
        assert!(
            updated,
            "vector must follow its element through minor collection"
        );

        string_values_follow_minor_collection(context);
        nested_vectors_and_allocating_iterator(context);
        reusable_storage_and_major_collection(context);
    }
}

fn collect_nursery(context: &mut JSContext) {
    unsafe {
        let before = JS_GetGCParameter(context.raw_cx(), JSGCParamKey::JSGC_MINOR_GC_NUMBER);
        for index in 0..1_000_000 {
            assert!(!JS_NewPlainObject(context).is_null());
            if index % 256 == 0
                && JS_GetGCParameter(context.raw_cx(), JSGCParamKey::JSGC_MINOR_GC_NUMBER) != before
            {
                return;
            }
        }
    }
    panic!("allocation loop must exercise a minor collection");
}

fn string_values_follow_minor_collection(context: &mut JSContext) {
    unsafe {
        let text = b"a non-interned extension callback result with a nursery lifetime";
        rooted!(&in(context) let canary = JS_NewStringCopyN(context, text.as_ptr().cast(), text.len()));
        assert!(!canary.get().is_null());
        let original = canary.get();
        rooted_vec!(let mut values);
        values.push(StringValue(&*canary.get()));
        collect_nursery(context);
        let updated = values[0] == StringValue(&*canary.get());
        values.clear();
        assert!(canary.get() != original, "test must move its live string");
        assert!(
            updated,
            "string-valued results must survive minor collection"
        );
    }
}

fn nested_vectors_and_allocating_iterator(context: &mut JSContext) {
    unsafe {
        // Native scalar roots are independent oracles. Every yielded element
        // must be registered before advancing an iterator that can collect.
        rooted!(&in(context) let object = JS_NewPlainObject(context));
        rooted_vec!(let mut outer);
        outer.push(ObjectValue(object.get()));
        let initial_capacity = outer.capacity();
        for _ in 0..32 {
            rooted_vec!(let inner <- (0..3).map(|_| {
                collect_nursery(context);
                ObjectValue(object.get())
            }));
            assert!(
                inner
                    .iter()
                    .all(|value| *value == ObjectValue(object.get()))
            );
            outer.extend(inner.iter().copied());
        }
        assert!(
            outer.capacity() > initial_capacity,
            "exercise vector reallocation"
        );
        collect_nursery(context);
        assert!(
            outer
                .iter()
                .all(|value| *value == ObjectValue(object.get()))
        );
        rooted!(&in(context) let array = NewArrayObject(context, &HandleValueArray::from(&outer)));
        assert!(!array.get().is_null());
        let mut length = 0;
        assert!(GetArrayLength(context, array.handle(), &mut length));
        assert_eq!(length as usize, outer.len());
    }
}

fn reusable_storage_and_major_collection(context: &mut JSContext) {
    let mut storage = RootableVec::new_unrooted();
    unsafe {
        for _ in 0..4 {
            rooted!(&in(context) let object = JS_NewPlainObject(context));
            {
                let mut values = RootedVec::new(&mut storage);
                assert!(values.is_empty());
                let slot = Box::new(Heap::default());
                slot.set(object.get());
                values.push(slot);
                collect_nursery(context);
                assert!(
                    values[0].get() == object.get(),
                    "Heap values must be updated"
                );
                JS_GC(context, GCReason::API);
                assert!(
                    values[0].get() == object.get(),
                    "major collection must retain roots"
                );
            }
            // Exercise collection after unregistering each guard, before the
            // same backing storage is reused for the next guard.
            JS_GC(context, GCReason::API);
        }
    }
}
