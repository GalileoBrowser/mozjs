/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::ptr;

use mozjs::jsapi::{GCReason, OnNewGlobalHookOption};
use mozjs::jsval::{ObjectValue, UndefinedValue};
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{JS_DefineProperty, JS_GC, JS_NewGlobalObject, JS_WrapValue};
use mozjs::rust::{
    CompileOptionsWrapper, JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS, evaluate_script,
};

#[test]
fn proxy_forwarding_retains_operation_realm_across_compartments() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    // Never lower tiers in a live runtime that still owns compiled scripts.
    for tier in 0..=2 {
        for (policy_index, (common, mixed)) in
            [(true, false), (false, false), (true, true), (false, true)]
                .into_iter()
                .enumerate()
        {
            let mut options = RealmOptions::default();
            // RealmOptions defaults to a NEW compartment and zone. This must
            // exercise CCWs, not merely separate globals in one compartment.
            options.creationOptions_.v8ErrorStackLimits_ = common;
            options.creationOptions_.compactNativeFunctionSource_ = common;
            unsafe {
                rooted!(&in(context) let outer = JS_NewGlobalObject(
                    context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                    OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
                ));
                options.creationOptions_.v8ErrorStackLimits_ = common != mixed;
                options.creationOptions_.compactNativeFunctionSource_ = common != mixed;
                rooted!(&in(context) let inner = JS_NewGlobalObject(
                    context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                    OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
                ));
                rooted!(&in(context) let bridge = JS_NewGlobalObject(
                    context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
                    OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
                ));
                assert!(!outer.is_null() && !inner.is_null() && !bridge.is_null());
                {
                    let mut inner_realm = AutoRealm::new_from_handle(context, inner.handle());
                    assert!(mozjs::glue::InstallNativeInvocationTestFunctions(
                        inner_realm.raw_cx(),
                        inner.get()
                    ));
                }
                {
                    let mut bridge_realm = AutoRealm::new_from_handle(context, bridge.handle());
                    assert!(mozjs::glue::InstallNativeInvocationTestFunctions(
                        bridge_realm.raw_cx(),
                        bridge.get()
                    ));
                }
                let mut realm = AutoRealm::new_from_handle(context, outer.handle());
                let cx = &mut realm;
                assert!(mozjs::glue::InstallNativeInvocationTestFunctions(
                    cx.raw_cx(),
                    outer.get()
                ));
                for (name, global) in [
                    (c"outer", outer.get()),
                    (c"inner", inner.get()),
                    (c"bridge", bridge.get()),
                ] {
                    rooted!(&in(cx) let mut value = ObjectValue(global));
                    assert!(JS_WrapValue(cx, value.handle_mut().into()));
                    assert!(JS_DefineProperty(
                        cx,
                        outer.handle().into(),
                        name.as_ptr(),
                        value.handle().into(),
                        0
                    ));
                }
                mozjs::glue::ConfigureNativeInvocationTestTier(cx.raw_cx(), tier);
                let family = if common { "chrome" } else { "firefox" };
                let foreign_family = if common != mixed { "chrome" } else { "firefox" };
                let script = format!(
                    r#"(() => {{
                    {contracts}
                    {function_entry}
                    const tier = {tier};
                    const check = (ok, label) => {{if (!ok) throw new Error('operation realm: ' + label);}};
                    const fn = nativeResultBeforeCallbackForTest, receiver = {{}}, states = [];
                    function callback() {{states.push(readNativeInvocationForTest(fn, receiver, false));}}
                    function invoke() {{return fn.call(receiver, callback);}}
                    for (let i = 0; i < 3000; i++) invoke();
                    if ({tier} === 1) check(states.some(s => (s & 2) && (s & 32)), 'real Baseline exit');
                    if ({tier} === 2) check(states.some(s => (s & 2) && (s & 64)), 'real Ion exit');
                    if (!{common}) check(states.every(s => !(s & 1)), 'Firefox linked C++ stack capture stays disabled');
                    const policies = {{outer: '{family}', inner: '{foreign_family}', bridge: '{foreign_family}'}};
                    {cross_realm}
                    check(verifyCrossCompartmentProxyErrors(outer, inner, policies, check) === 78, 'original cross-realm case count');
                    const paths = verifyForwardingOperationRealms(outer, inner, bridge, policies, check);
                    check(verifyFunctionEntryRealms(outer, inner, policies, check) === 32, 'constructor/function-entry realm case count');
                    check(verifyDerivedConstructorJit(outer, inner, tier, check) === 6, 'direct, Reflect.construct, and nested constructor JIT controls');
                    {invariants}
                    check(verifyProxyInvariantRealms(outer, inner, check) === 16, 'invariant realm case count');
                    // The previous operation scope must survive GC and the
                    // temporary native callback boundary, then resume its
                    // original realm after that callback returns.
                    const revoked = bridge.Proxy.revocable(new bridge.Object(), {{}});
                    revoked.revoke();
                    const handler = {{get get() {{
                      readNativeInvocationForTest(fn, receiver, true);
                      return undefined;
                    }}}};
                    const proxy = new inner.Proxy(revoked.proxy, handler);
                    let exception;
                    try {{ Reflect.get(proxy, 'field'); }} catch (error) {{ exception = error; }}
                    check(Object.getPrototypeOf(exception) === TypeError.prototype, 'GC retains original operation intrinsic');
                    // Warm actual foreign property access before the throwing
                    // case; do not substitute a page-shimmed getter.
                    function hotRead(value) {{ return value.field; }}
                    const live = inner.Object.assign(new inner.Object(), {{field: 9}});
                    for (let i = 0; i < 3000; i++) check(hotRead(live) === 9, 'hot success control');
                    exception = undefined;
                    try {{ hotRead(revoked.proxy); }} catch (error) {{ exception = error; }}
                    check(exception !== undefined, 'hot foreign get throws');
                    check(Object.getPrototypeOf(exception) === TypeError.prototype, 'hot foreign get operation intrinsic');
                    invoke();
                    if ({common}) check(states.every(s => (s >>> 8 & 255) === 1), 'Chrome invocation scopes stay balanced');
                    else check(states.every(s => !(s & 1)), 'Firefox linked C++ scopes stay disabled after mixed-policy reentry');
                    return paths;
                    }})()"#,
                    contracts = include_str!("native_proxy_operation_realm.js"),
                    invariants = include_str!("native_proxy_invariant_realms.js"),
                    cross_realm = include_str!("native_proxy_cross_realm.js"),
                    function_entry = include_str!("native_proxy_function_entry.js"),
                );
                rooted!(&in(cx) let mut result = UndefinedValue());
                let compile = CompileOptionsWrapper::new(
                    cx,
                    c"native-proxy-operation-realm.js".to_owned(),
                    0,
                );
                if evaluate_script(cx, outer.handle(), &script, result.handle_mut(), compile)
                    .is_err()
                {
                    let info =
                        mozjs::rust::error_info_from_exception_stack_safe(cx, result.handle_mut());
                    panic!(
                        "operation realm policy {policy_index} {family} tier {tier}: {}",
                        info.map(|error| error.message).unwrap_or_default()
                    );
                }
                assert!(result.is_int32() && result.to_int32() == 38);
                eprintln!(
                    "native operation realm policy {policy_index} family {family} mixed {mixed} tier {tier}: 164 realm paths plus constructor JIT, GC/hot controls"
                );
                JS_GC(cx, GCReason::API);
            }
        }
    }
}
