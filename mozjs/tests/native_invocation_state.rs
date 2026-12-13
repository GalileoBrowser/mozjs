/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
use std::ptr;
use mozjs::jsapi::OnNewGlobalHookOption;
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::JS_NewGlobalObject;
use mozjs::rust::{CompileOptionsWrapper, JSEngine, RealmOptions, Runtime,
                  SIMPLE_GLOBAL_CLASS, evaluate_script};

#[test]
fn live_native_identity_reentry_gc_and_real_compiler_tiers() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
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
            let script = format!(r#"(() => {{
                const tier={tier};
                const check=(value,label)=>{{if(!value)throw new Error('native invocation '+label)}};
                const fn=nativeResultBeforeCallbackForTest;
                const receiver={{}}, states=[];
                let forceGc=false;
                function callback(){{states.push(readNativeInvocationForTest(fn,receiver,forceGc))}}
                function invoke(){{return fn.call(receiver,callback)}}
                invoke();
                if(tier===0)check((states[0]&1)!==0,'real interpreter scope');
                for(let i=0;i<3000;i++)invoke();
                check(states.every(s=>(s>>>8&255)===1&&(s&8)!==0&&(s&16)!==0),
                    'original callee and receiver despite result overwrite');
                if(tier===1)check(states.some(s=>(s&2)!==0&&(s&32)!==0),'real Baseline native exit');
                if(tier===2)check(states.some(s=>(s&2)!==0&&(s&64)!==0),'real Ion native exit');
                forceGc=true;invoke();forceGc=false;
                check((states.at(-1)>>>8&255)===1&&(states.at(-1)&16)!==0,'major GC live roots');
                check(readNativeInvocationForTest(fn,receiver,false)===0,'return removes live invocation');
                let nested=0;
                fn.call(receiver,()=>fn.call(receiver,()=>{{
                    nested=readNativeInvocationForTest(fn,receiver,true)}}));
                check((nested>>>8&255)===2,'actual nested invocation count through GC');
                try{{fn.call(receiver,()=>{{throw new Error()}})}}catch{{}}
                check(readNativeInvocationForTest(fn,receiver,false)===0,'exception unwinds live scopes');
                let constructorState=0;
                new Number({{valueOf(){{constructorState=readNativeInvocationForTest(Number,undefined,true);return 1}}}});
                check((constructorState>>>8&255)===1&&(constructorState&128)!==0,'actual constructor call');
                const accessor={{callback(){{accessor.state=readNativeInvocationForTest(fn,accessor,false)}}}};
                Object.defineProperty(accessor,'value',{{get:fn,set:fn}});
                function get(){{return accessor.value}}
                function set(){{accessor.value=0}}
                for(let i=0;i<1000;i++){{get();set()}}
                check((accessor.state>>>8&255)===1&&(accessor.state&16)!==0,'native accessor receiver');
                accessor.callback=()=>{{accessor.state=readNativeInvocationForTest(fn,accessor,true)}};
                get();set();
                check((accessor.state>>>8&255)===1&&(accessor.state&16)!==0,'accessor live GC roots');
                return true;
            }})()"#);
            let compile = CompileOptionsWrapper::new(cx, c"native-invocation-state.js".to_owned(), 0);
            assert!(evaluate_script(cx, global.handle(), &script, result.handle_mut(), compile).is_ok(),
                    "native invocation tier {tier}");
            assert!(result.is_boolean() && result.to_boolean());
        }
    }
}
