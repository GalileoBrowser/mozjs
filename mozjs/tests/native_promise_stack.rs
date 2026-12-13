/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
use std::ptr;
use mozjs::jsapi::OnNewGlobalHookOption;
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::JS_NewGlobalObject;
use mozjs::rust::{CompileOptionsWrapper, JSEngine, RealmOptions, Runtime,
                  SIMPLE_GLOBAL_CLASS, evaluate_script};

#[test]
fn real_promise_reactions_indexes_and_saved_frames() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new_with_internal_job_queue(engine.handle());
    let cx = runtime.cx();
    let mut options = RealmOptions::default();
    options.creationOptions_.v8ErrorStackLimits_ = true;
    unsafe {
        rooted!(&in(cx) let global = JS_NewGlobalObject(cx, &SIMPLE_GLOBAL_CLASS,
            ptr::null_mut(), OnNewGlobalHookOption::FireOnNewGlobalHook, &*options));
        assert!(!global.is_null());
        let mut realm = AutoRealm::new_from_handle(cx, global.handle());
        let cx = &mut realm;
        assert!(mozjs::glue::InstallNativeInvocationTestFunctions(cx.raw_cx(), global.get()));
        rooted!(&in(cx) let mut result = UndefinedValue());
        for tier in 0..=2 {
            mozjs::glue::ConfigureNativeInvocationTestTier(cx.raw_cx(), tier);
            let script = r#"globalThis.promiseSuiteDone=false;globalThis.promiseSuiteFailure='';
              (async()=>{
                const check=(v,s)=>{if(!v)throw new Error('promise stack '+s)};
                Error.prepareStackTrace=(e,s)=>s;Error.stackTraceLimit=40;
                const ordinary=new Error().stack[0];
                check(typeof ordinary.isPromiseAll==='function'&&typeof ordinary.getPromiseIndex==='function','methods');
                check(!ordinary.isPromiseAll()&&ordinary.getPromiseIndex()===null,'ordinary real frame classification');
                const proto=Object.getPrototypeOf(ordinary);
                for(const name of ['isPromiseAll','getPromiseIndex']){
                  const d=Object.getOwnPropertyDescriptor(proto,name);
                  check(d&&!d.writable&&!d.configurable&&!d.enumerable,'prototype descriptors');
                  let threw=false;try{ordinary[name].call({})}catch(e){threw=e instanceof TypeError}
                  check(threw,'receiver brand');
                }
                async function branch(){await Promise.resolve();throw new Error('branch')}
                let rejected;
                try{await Promise.all([Promise.resolve(0),branch(),Promise.resolve(2)])}catch(e){rejected=e}
                const allSite=rejected.stack.find(s=>s.isPromiseAll());
                check(allSite&&allSite.isAsync()&&allSite.getPromiseIndex()===1,'actual all index');
                check(allSite.getFunction()===Promise.all&&allSite.getThis()===Promise,'actual combinator identities');
                check(allSite.getFileName()===null&&allSite.getLineNumber()===null&&allSite.getColumnNumber()===null,'logical source');
                check(allSite.toString()==='async Promise.all (index 1)','real index rendering');
                const settled=await Promise.allSettled([Promise.resolve(0),Promise.resolve(1),branch()]);
                const settledFrame=settled[2].reason.stack.find(s=>s.getFunction()===Promise.allSettled);
                check(settledFrame&&!settledFrame.isPromiseAll()&&settledFrame.getPromiseIndex()===2,'actual allSettled index');
                let aggregate;try{await Promise.any([branch(),branch(),branch()])}catch(e){aggregate=e}
                const anyFrame=aggregate.errors[2].stack.find(s=>s.getFunction()===Promise.any);
                check(anyFrame&&!anyFrame.isPromiseAll()&&anyFrame.getPromiseIndex()===2,'actual any index');
                // Names cannot manufacture a combinator frame.
                async function all(){await 0;return new Error()}
                const authored=await all();
                check(!authored.stack.some(s=>s.isPromiseAll()),'authored name is not factory provenance');
                // A real major GC after the Promise has registered its actual
                // input reaction must retain the frame and its private index.
                async function collectedBranch(){await 0;readNativeInvocationForTest(Promise.all,Promise,true);throw new Error()}
                let collected;try{await Promise.all([Promise.resolve(0),collectedBranch()])}catch(e){collected=e}
                check(collected.stack.some(s=>s.isPromiseAll()&&s.getPromiseIndex()===1),'major GC index');
                delete Error.prepareStackTrace;
                globalThis.promiseSuiteDone=true;
              })().catch(e=>{globalThis.promiseSuiteFailure=String(e);globalThis.promiseSuiteDone=false});"#;
            let compile = CompileOptionsWrapper::new(cx, c"native-promise-stack.js".to_owned(), 0);
            if evaluate_script(cx, global.handle(), script, result.handle_mut(), compile).is_err() {
                let info = mozjs::rust::error_info_from_exception_stack_safe(cx, result.handle_mut());
                panic!("native promise suite evaluation tier {tier}: {}", info.map(|e| e.message).unwrap_or_default());
            }
            mozjs::jsapi::js::RunJobs(cx.raw_cx());
            let compile = CompileOptionsWrapper::new(cx, c"native-promise-stack-result.js".to_owned(), 0);
            assert!(evaluate_script(cx, global.handle(), "promiseSuiteDone", result.handle_mut(), compile).is_ok());
            if !result.is_boolean() || !result.to_boolean() {
                let compile = CompileOptionsWrapper::new(cx, c"native-promise-stack-failure.js".to_owned(), 0);
                assert!(evaluate_script(cx, global.handle(), "promiseSuiteFailure", result.handle_mut(), compile).is_ok());
                if result.is_string() {
                    let value = mozjs::conversions::jsstr_to_string(cx, std::ptr::NonNull::new(result.to_string()).unwrap());
                    panic!("native promise stack tier {tier}: {value}");
                }
                panic!("native promise stack tier {tier}: no completion");
            }
        }
    }
}
