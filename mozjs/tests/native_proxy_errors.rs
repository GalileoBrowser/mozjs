/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::ptr;

use mozjs::jsapi::{GCReason, OnNewGlobalHookOption};
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{JS_GC, JS_NewGlobalObject};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

#[test]
fn revoked_proxy_diagnostics_follow_native_realm_policy() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let cx = runtime.cx();
    // Alternation must not leak the previous realm's immutable browser policy.
    // Tier options advance monotonically within a Runtime: compiled code from
    // an earlier tier must not invalidate a later interpreter-only witness.
    for tier in 0..=2 {
        for (realm_index, common) in [true, false, true, false].into_iter().enumerate() {
            let mut options = RealmOptions::default();
            options.creationOptions_.v8ErrorStackLimits_ = common;
            options.creationOptions_.compactNativeFunctionSource_ = common;
            unsafe {
                rooted!(&in(cx) let global = JS_NewGlobalObject(
                    cx, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                    OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
                ));
                assert!(!global.is_null());
                let mut realm = AutoRealm::new_from_handle(cx, global.handle());
                let cx = &mut realm;
                assert!(mozjs::glue::InstallNativeInvocationTestFunctions(
                    cx.raw_cx(),
                    global.get()
                ));
                rooted!(&in(cx) let mut result = UndefinedValue());
                mozjs::glue::ConfigureNativeInvocationTestTier(cx.raw_cx(), tier);
                let family = if common { "chrome" } else { "firefox" };
                let script = format!(
                    r#"(() => {{
                    {contracts}
                    const family = '{family}', tier = {tier};
                    const common = {common};
                    const check = (ok, label) => {{if (!ok) throw new Error('proxy tier witness: ' + label);}};
                    const fn = nativeResultBeforeCallbackForTest;
                    const receiver = {{}}, states = [];
                    function callback() {{states.push(readNativeInvocationForTest(fn, receiver, false));}}
                    function invoke() {{return fn.call(receiver, callback);}}
                    invoke();
                    if (common && tier === 0) check((states[0] & 1) !== 0, 'actual interpreter frame');
                    for (let i = 0; i < 3000; i++) invoke();
                    if (tier === 1) check(states.some(s => (s & 2) !== 0 && (s & 32) !== 0), 'actual Baseline exit');
                    if (tier === 2) check(states.some(s => (s & 2) !== 0 && (s & 64) !== 0), 'actual Ion exit');
                    if (common) {{
                        check(states.every(s => (s >>> 8 & 255) === 1), 'actual native invocation');
                    }} else {{
                        // Firefox omits linked C++ scopes (bit1); the independent
                        // physical JIT exit snapshots remain available to this
                        // explicit test probe after warmup, even in Firefox.
                        check(states.every(s => (s & 1) === 0), 'Firefox linked C++ invocation scopes stay disabled');
                        check(states.every(s => s === 0 || (s >>> 8 & 255) === 1), 'Firefox actual physical invocation count');
                        if (tier === 0) check(states.every(s => s === 0), 'Firefox interpreter has no linked or JIT invocation record');
                    }}
                    return verifyProxyErrorContracts(family);
                    }})()"#,
                    contracts = include_str!("native_proxy_errors.js"),
                );
                let compile =
                    CompileOptionsWrapper::new(cx, c"native-proxy-errors.js".to_owned(), 0);
                if evaluate_script(cx, global.handle(), &script, result.handle_mut(), compile)
                    .is_err()
                {
                    let info =
                        mozjs::rust::error_info_from_exception_stack_safe(cx, result.handle_mut());
                    panic!(
                        "native proxy realm {realm_index}, policy {family}, tier {tier}: {}",
                        info.map(|error| error.message).unwrap_or_default()
                    );
                }
                assert!(result.is_int32() && result.to_int32() == 169);
                eprintln!(
                    "native proxy realm {realm_index} policy {family} tier {tier}: 169 contract checks"
                );
                JS_GC(cx, GCReason::API);
            }
        }
    }
}
