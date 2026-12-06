/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::ptr;

use mozjs::jsapi::{JSGCParamKey, OnNewGlobalHookOption};
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{JS_GetGCParameter, JS_NewGlobalObject, JS_SetGCParameter};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

#[test]
fn profile_sort_and_lazy_function_metadata_survive_moving_nursery_collections() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    unsafe {
        // Allocation pressure must exercise moving minor collections. Explicit
        // full collections alone do not cover the nursery roots held by a
        // suspended native sorter and an optimized comparator's call frames.
        JS_SetGCParameter(context, JSGCParamKey::JSGC_MIN_NURSERY_BYTES, 64 * 1024);
        JS_SetGCParameter(context, JSGCParamKey::JSGC_MAX_NURSERY_BYTES, 64 * 1024);
        for compact in [false, true] {
            let mut options = RealmOptions::default();
            options.creationOptions_.compactNativeFunctionSource_ = compact;
            rooted!(&in(context) let global = JS_NewGlobalObject(
                context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global.is_null());
            let mut realm = AutoRealm::new_from_handle(context, global.handle());
            let context = &mut realm;
            let minor_collections = JS_GetGCParameter(context, JSGCParamKey::JSGC_MINOR_GC_NUMBER);
            let script = r#"
(() => {
    'use strict';
    const check = (condition, message) => { if (!condition) throw Error(message); };
    const survivors = new Array(32);
    let allocationSerial = 0;
    function allocateClosures(seed) {
        for (let index = 0; index < 24; index++) {
            const captured = { seed, index, serial: ++allocationSerial };
            function Named(first, second) {
                return captured.seed + captured.index + (first || 0) + (second || 0);
            }
            // Resolve metadata in several orders while nursery cells move.
            if (index % 3 === 0) void Named.prototype;
            else if (index % 3 === 1) void Named.name;
            else void Named.missing;
            const names = Object.getOwnPropertyNames(Named);
            const descriptors = Object.getOwnPropertyDescriptors(Named);
            check(names.includes('length') && names.includes('name') && names.includes('prototype'),
                  'lazy intrinsic properties survive nursery collection');
            check(descriptors.length.value === 2 && descriptors.name.value === 'Named',
                  'function metadata descriptors retain their values');
            Named.prototype.captured = captured;
            survivors[allocationSerial & 31] = Named;
            check(Named(1, 2) === seed + index + 3, 'captured call environment remains live');
        }
    }
    const propertyOwners = [];
    function makePropertyOwner(seed) {
        const captured = {seed, payload: 'capture:' + seed};
        captured.self = captured;
        function Constructor(arg1) {
            this.argument = arg1;
            this.captured = captured;
        }
        // Attach authored own properties before explicitly resolving intrinsic
        // metadata. These values occupy the function's dynamic slot groups;
        // compact realms may reify metadata during the native definitions.
        Constructor.first = captured;
        Constructor.second = 'owner:' + seed;
        Constructor.third = {owner: Constructor, captured};
        Constructor.fourth = 'fourth:' + seed;
        Constructor.fifth = function() { return captured; };
        Constructor.sixth = 'sixth:' + seed;
        return Constructor;
    }
    for (let seed = 0; seed < 128; seed++) {
        propertyOwners.push(makePropertyOwner(seed));
        if ((seed & 7) === 7) allocateClosures(seed);
    }
    // Keep these functions alive through collections before growing their
    // slots again and finally requesting name/prototype/descriptor metadata.
    allocateClosures(10000);
    for (let seed = 0; seed < propertyOwners.length; seed++) {
        const owner = propertyOwners[seed];
        for (let index = 0; index < 64; index++) {
            const key = 'dynamic_' + index;
            const payload = 'payload:' + seed + ':' + index;
            owner[key] = index & 1 ? payload : {owner, index, payload};
            if ((index & 7) === 7) allocateClosures(seed + index);
        }
        allocateClosures(seed + 20000);
        check(owner.first.self === owner.first && owner.first.seed === seed &&
              owner.first.payload === 'capture:' + seed, 'function object-valued own slot survives');
        check(owner.third.owner === owner && owner.third.captured === owner.first &&
              owner.fifth() === owner.first, 'function own slots and closure retain identity');
        check(owner.second === 'owner:' + seed && owner.fourth === 'fourth:' + seed &&
              owner.sixth === 'sixth:' + seed, 'function string-valued own slots survive');
        check(owner.name === 'Constructor' && owner.length === 1 &&
              owner.prototype.constructor === owner, 'late intrinsic function metadata remains valid');
        const descriptors = Object.getOwnPropertyDescriptors(owner);
        check(descriptors.first.value === owner.first && descriptors.third.value === owner.third &&
              descriptors.fifth.value === owner.fifth && descriptors.prototype.value === owner.prototype,
              'function descriptors preserve dynamic object slots');
        for (let index = 0; index < 64; index++) {
            const value = owner['dynamic_' + index];
            const payload = 'payload:' + seed + ':' + index;
            check(index & 1 ? value === payload :
                  value.owner === owner && value.index === index && value.payload === payload,
                  'function dynamic slot growth preserves object and string values');
            check(descriptors['dynamic_' + index].value === value,
                  'function descriptors preserve every grown slot');
        }
        const instance = new owner(seed);
        check(instance.argument === seed && instance.captured === owner.first &&
              Object.getPrototypeOf(instance) === owner.prototype,
              'interpreted constructor closure and prototype survive slot growth');
    }
    let currentInput, clearInput, comparatorCalls = 0;
    function compare(left, right) {
        comparatorCalls++;
        if (clearInput) {
            clearInput = false;
            // The native sort vector now owns the input records. In
            // particular, callers must trace and update its held pivot.
            currentInput.fill(null);
        }
        allocateClosures(comparatorCalls);
        check(left.self === left && right.self === right, 'comparator arguments retain identity');
        check(left.marker === 'item:' + left.index && right.marker === 'item:' + right.index,
              'comparator argument properties survive promotion');
        if (comparatorCalls & 1) return left.key - right.key;
        return {
            valueOf() {
                allocateClosures(comparatorCalls + 1000);
                check(left.self === left && right.self === right, 'coercion closure retains arguments');
                return left.key - right.key;
            }
        };
    }
    function compareWithRectifier(left, right, absent) {
        check(absent === undefined && arguments.length === 2, 'rectified comparator arguments');
        return compare(left, right);
    }
    for (let repetition = 0; repetition < 24; repetition++) {
        for (const size of [2, 8, 15, 16, 17, 31, 63]) {
            for (const comparator of [compare, compareWithRectifier]) {
                currentInput = Array.from({length: size}, (_, index) => {
                    const item = {key: (index * 37 + repetition) % 11, index, marker: 'item:' + index};
                    item.self = item;
                    return item;
                });
                clearInput = true;
                currentInput.sort(comparator);
                check(currentInput.length === size, 'sort preserves input length');
                let previousKey = -1, previousIndex = -1;
                const indices = new Set();
                for (const item of currentInput) {
                    check(item && item.self === item && item.marker === 'item:' + item.index,
                          'sorted vector retains every promoted input record');
                    check(item.key >= previousKey, 'object sort order after collection');
                    if (item.key === previousKey) check(item.index > previousIndex, 'stable object sort');
                    previousKey = item.key;
                    previousIndex = item.index;
                    indices.add(item.index);
                }
                check(indices.size === size, 'sort neither duplicates nor loses input records');
            }
        }
    }
    for (const closure of survivors) {
        const captured = closure.prototype.captured;
        check(closure(1, 2) === captured.seed + captured.index + 3,
              'escaped closure environments survive repeated minor collections');
    }
    for (let seed = 0; seed < propertyOwners.length; seed++) {
        const owner = propertyOwners[seed];
        const descriptors = Object.getOwnPropertyDescriptors(owner);
        check(owner.first.seed === seed && owner.fifth() === owner.first &&
              descriptors.third.value.owner === owner &&
              descriptors.dynamic_62.value.payload === 'payload:' + seed + ':62' &&
              descriptors.dynamic_63.value === 'payload:' + seed + ':63' &&
              new owner(seed).captured === owner.first,
              'function dynamic slots remain valid after sustained sorter allocation pressure');
    }
    check(comparatorCalls > 1000, 'comparator becomes hot before stress completes');
    return true;
})()
"#;
            rooted!(&in(context) let mut result = UndefinedValue());
            let compile_options =
                CompileOptionsWrapper::new(context, c"profile-gc-stress.js".to_owned(), 0);
            assert!(
                evaluate_script(
                    context,
                    global.handle(),
                    script,
                    result.handle_mut(),
                    compile_options,
                )
                .is_ok(),
                "moving nursery stress failed with compact profile {compact}",
            );
            assert!(result.is_boolean() && result.to_boolean());
            assert!(
                JS_GetGCParameter(context, JSGCParamKey::JSGC_MINOR_GC_NUMBER) > minor_collections,
                "stress must trigger moving nursery collections",
            );
        }
    }
}
