/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

//! `RealmCreationOptions::chromiumProfile`: a realm that presents itself as
//! Chromium words its syntax errors as V8 does. A realm that only shares
//! Chromium's API style (`compactNativeFunctionSource`) keeps this engine's.

use std::cell::RefCell;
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

thread_local! {
    static RESULT: RefCell<String> = const { RefCell::new(String::new()) };
}

unsafe extern "C" fn store_result(text: *const core::ffi::c_char) {
    let text = unsafe { CStr::from_ptr(text) }.to_string_lossy().into_owned();
    RESULT.with(|result| *result.borrow_mut() = text);
}

/// Evaluate `source` in a new realm: "true" or the string it returns.
fn evaluate(runtime: &mut Runtime, compact: bool, chromium: bool, source: &str) -> String {
    let context = runtime.cx();
    let mut options = RealmOptions::default();
    options.creationOptions_.compactNativeFunctionSource_ = compact;
    options.creationOptions_.chromiumProfile_ = chromium;
    unsafe {
        rooted!(&in(context) let global = JS_NewGlobalObject(
            context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
            OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
        ));
        assert!(!global.is_null());
        let mut realm = AutoRealm::new_from_handle(context, global.handle());
        let context = &mut realm;
        let compile = CompileOptionsWrapper::new(context, c"diagnostics.js".to_owned(), 1);
        rooted!(&in(context) let mut result = UndefinedValue());
        assert!(
            evaluate_script(context, global.handle(), source, result.handle_mut(), compile).is_ok()
        );
        if result.is_boolean() {
            return result.to_boolean().to_string();
        }
        assert!(result.is_string());
        rooted!(&in(context) let message = result.to_string());
        EncodeStringToUTF8(context, message.handle().into(), store_result);
        RESULT.with(|result| result.borrow().clone())
    }
}

#[test]
fn chromium_realms_word_syntax_errors_like_v8() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let fixture = include_str!("fixtures/chromium_syntax_messages.js");
    let result = evaluate(&mut runtime, true, true, fixture);
    assert_eq!(result, "true", "{result}");

    // The engine's own wording, in both kinds of realm that are not Chromium.
    let message = r#"(() => {
        const messages = [];
        for (const source of ["/* a", "a: { break b }", "(a, a) => 1", "`a", "if (1"]) {
            try { (0, eval)(source); } catch (error) { messages.push(error.message); }
        }
        return messages.join(" | ");
    })()"#;
    for compact in [true, false] {
        assert_eq!(
            evaluate(&mut runtime, compact, false, message),
            "unterminated comment | label not found | duplicate argument names not allowed in \
             this context | `` literal not terminated before end of script | missing ) after \
             condition"
        );
    }
}
