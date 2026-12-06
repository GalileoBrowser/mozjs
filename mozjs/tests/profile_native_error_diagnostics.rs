/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::ffi::CStr;
use std::ptr;

use mozjs::jsapi::OnNewGlobalHookOption;
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{EncodeStringToUTF8, JS_NewGlobalObject};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

#[test]
fn native_diagnostics_use_actual_arguments_and_remain_realm_local() {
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
            let source = include_str!("fixtures/native_error_diagnostics.js")
                .replace("__COMPACT__", if compact { "true" } else { "false" });
            let source = format!(
                "(() => {{ try {{ return ({source}); }} catch(e) {{ return String(e) + '\\n' + String(e.stack); }} }})()"
            );
            let compile =
                CompileOptionsWrapper::new(context, c"native-error-diagnostics.js".to_owned(), 0);
            rooted!(&in(context) let mut result = UndefinedValue());
            assert!(
                evaluate_script(
                    context,
                    global.handle(),
                    &source,
                    result.handle_mut(),
                    compile
                )
                .is_ok()
            );
            if result.is_string() {
                rooted!(&in(context) let message = result.to_string());
                unsafe extern "C" fn print_failure(text: *const core::ffi::c_char) {
                    eprintln!(
                        "native diagnostic fixture: {}",
                        CStr::from_ptr(text).to_string_lossy()
                    );
                }
                EncodeStringToUTF8(context, message.handle().into(), print_failure);
            }
            assert!(result.is_boolean() && result.to_boolean());
        }
    }
}
