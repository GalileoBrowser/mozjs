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
fn actual_builtin_frames_cutoff_limits_privacy_and_tiers() {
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
                const check=(v,s)=>{{if(!v)throw new Error('native builtin '+s)}};
                Error.prepareStackTrace=(e,s)=>s;
                Error.stackTraceLimit=30;
                let error;
                function reviver(){{error=new Error();return 1}}
                function invoke(){{JSON.parse('1',reviver)}}
                for(let i=0;i<1000;i++)invoke();
                const frames=error.stack;
                const parse=frames.find(s=>s.getFunctionName()==='parse');
                check(parse,'actual JSON native invocation');
                check(parse.getThis()===undefined&&parse.getFunction()===undefined,
                      'strict builtin identity privacy');
                check(parse.getTypeName()==='JSON'&&parse.getMethodName()==='parse',
                      'actual namespace receiver and method');
                check(parse.getFileName()===null&&parse.getLineNumber()===null&&
                      parse.getColumnNumber()===null&&!parse.isNative(),'no native-script source');
                check(!frames.some(s=>s.getFunctionName()==='Error'),'skip only capture invocation');
                check(frames.findIndex(s=>s.getFunctionName()==='reviver')<frames.indexOf(parse),
                      'native parent follows real callback');
                function outerReviver(){{JSON.parse('2',reviver);return 1}}
                JSON.parse('1',outerReviver);
                check(error.stack.filter(s=>s.getFunctionName()==='parse').length===2,'distinct nested calls');
                Error.stackTraceLimit=2;invoke();
                check(error.stack.length===2&&error.stack[1].getFunctionName()==='parse','visible limit counts native');
                Error.stackTraceLimit=30;
                function cutoff(){{const e={{}};Error.captureStackTrace(e,JSON.parse);error=e;return 1}}
                function cutoffCaller(){{JSON.parse('1',cutoff)}}
                cutoffCaller();
                check(error.stack[0].getFunctionName()==='cutoffCaller','actual native caller cutoff');
                Reflect.apply(JSON.parse,JSON,['1',reviver]);
                check(error.stack.filter(s=>s.getFunctionName()==='parse').length===1&&
                      !error.stack.some(s=>s.getFunctionName()==='apply'),'transparent forwarding');
                try{{JSON.parse('{{')}}catch(e){{error=e}}
                check(error.stack[0].getFunctionName()==='parse','report-created native syntax error');
                const older=new Error({{toString(){{error=new Error();return 'message'}}}});
                check(error.stack.some(s=>s.getFunctionName()==='Error'),'older Error constructor remains');
                [2,1].sort(()=>{{error=new Error();return 0}});
                check(error.stack.filter(s=>s.getFunctionName()==='sort').length===1,'trampoline not duplicated');
                const receiver={{}};
                nativeResultBeforeCallbackForTest.call(receiver,()=>{{error=new Error()}});
                check(!error.stack.some(s=>s.getFunctionName()==='nativeResultBeforeCallbackForTest'),
                      'host native does not become engine builtin');
                JSON.parse('1',function gcReviver(){{readNativeInvocationForTest(JSON.parse,JSON,true);error=new Error();return 1}});
                check(error.stack.some(s=>s.getFunctionName()==='parse'),'real major GC native frame');
                delete Error.prepareStackTrace;
                return true;
            }})()"#);
            let compile = CompileOptionsWrapper::new(cx, c"native-builtin-capture.js".to_owned(), 0);
            assert!(evaluate_script(cx, global.handle(), &script, result.handle_mut(), compile).is_ok(),
                    "native builtin capture tier {tier}");
            assert!(result.is_boolean() && result.to_boolean());
        }
    }
}
