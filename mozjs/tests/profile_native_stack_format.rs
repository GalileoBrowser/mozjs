/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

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
fn default_stack_matches_retained_call_sites() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let cx = runtime.cx();
    let mut options = RealmOptions::default();
    options.creationOptions_.v8ErrorStackLimits_ = true;

    // The filename and the optional sourceURL have different getters.
    for display_url in [false, true] {
        unsafe {
            rooted!(&in(cx) let global = JS_NewGlobalObject(
                cx, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
            ));
            assert!(!global.is_null());
            let mut realm = AutoRealm::new_from_handle(cx, global.handle());
            let cx = &mut realm;
            let mut script = include_str!("fixtures/native_stack_format.js").replace(
                "__DISPLAY_URL__",
                if display_url {
                    "display-λ.js"
                } else {
                    "original-λ.js"
                },
            );
            if display_url {
                script.push_str("\n//# sourceURL=display-λ.js");
            }
            let compile = CompileOptionsWrapper::new(cx, c"original-λ.js".to_owned(), 1);
            rooted!(&in(cx) let mut result = UndefinedValue());
            assert!(
                evaluate_script(cx, global.handle(), &script, result.handle_mut(), compile).is_ok()
            );
            assert!(result.is_boolean() && result.to_boolean());
        }
    }
}
