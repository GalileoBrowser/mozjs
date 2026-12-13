/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
use std::ptr;
use mozjs::jsapi::{GCReason, OnNewGlobalHookOption};
use mozjs::jsval::UndefinedValue;
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{JS_GC, JS_NewGlobalObject};
use mozjs::rust::{CompileOptionsWrapper, JSEngine, RealmOptions, Runtime,
                  SIMPLE_GLOBAL_CLASS, evaluate_script};

#[test]
fn real_formatter_and_retained_frame_objects() {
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
        let script = r#"(() => {
            const check=(value,label)=>{if(!value)throw new Error('native CallSite '+label)};
            const setting=(hook,body)=>{
                const old=Object.getOwnPropertyDescriptor(Error,'prepareStackTrace');
                try{Object.defineProperty(Error,'prepareStackTrace',
                    {value:hook,writable:true,configurable:true});return body()}
                finally{if(old)Object.defineProperty(Error,'prepareStackTrace',old);
                    else delete Error.prepareStackTrace}
            };
            const capture=action=>setting((e,frames)=>frames,()=>action().stack);
            let calls=0;
            const marker={};
            setting(()=>{calls++;return marker},()=>{
                const error=new Error('authored');
                check(calls===0,'deferred');
                check(error.stack===marker&&error.stack===marker&&calls===1,'cached arbitrary value');
            });
            const owner={method:function liveMethod(){return new Error()}};
            const frame=capture(()=>owner.method())[0];
            check(frame.getThis()===owner&&frame.getFunction()===owner.method,'real identity');
            check(frame.getFunctionName()==='liveMethod'&&frame.getMethodName()==='method',
                'native names and ownership');
            check(frame.getTypeName()==='Object'&&!frame.isToplevel()&&!frame.isConstructor(),
                'receiver metadata');
            const proto=Object.getPrototypeOf(frame);
            const descriptor=Object.getOwnPropertyDescriptor(proto,'getThis');
            check(!Object.hasOwn(frame,'getThis')&&!descriptor.writable&&!descriptor.configurable&&
                !descriptor.enumerable&&Object.getPrototypeOf(proto)===Object.prototype,'brand shape');
            let proxyCalls=0;
            setting(new Proxy(function(){proxyCalls++;return marker},{}),()=>{
                check(typeof new Error().stack==='string'&&proxyCalls===0,
                    'callable Proxy is not the native formatter function kind');
            });
            let constructed;
            function ActualConstructor(){constructed=this;this.error=new Error()}
            const constructorFrame=capture(()=>new ActualConstructor().error)[0];
            check(constructorFrame.isConstructor()&&constructorFrame.getThis()===constructed&&
                constructorFrame.getFunction()===ActualConstructor&&constructorFrame.getTypeName()===null,
                'constructor is not a method call');
            let wrongReceiver=false;
            try{frame.getThis.call({})}catch(e){wrongReceiver=e instanceof TypeError}
            check(wrongReceiver,'brand rejection');
            function strictYounger(){'use strict';return new Error()}
            function sloppyOlder(){return strictYounger()}
            const strictFrames=capture(sloppyOlder);
            check(strictFrames[0].getThis()===undefined&&strictFrames[0].getFunction()===undefined&&
                strictFrames[1].getThis()===undefined&&strictFrames[1].getFunction()===undefined,
                'strict boundary');
            let reads=0;
            function actualName(){return new Error()}
            Object.defineProperty(actualName,'name',{get(){reads++;return 'fake'}});
            check(capture(actualName)[0].getFunctionName()==='actualName'&&reads===0,'no authored name getter');
            let probes=0;
            const proxy=new Proxy(owner,{ownKeys(){probes++;return []},
                getOwnPropertyDescriptor(){probes++;return undefined}});
            const proxyFrame=capture(()=>owner.method.call(proxy))[0];
            check(proxyFrame.getTypeName()==='Proxy'&&proxyFrame.getMethodName()===null&&
                proxyFrame.getThis()===proxy&&probes===0,'no proxy probing');
            let arrow;
            function arrowIntroducer(){arrow=()=>new Error();return arrow()}
            check(capture(arrowIntroducer)[0].getThis()===globalThis,
                'sloppy arrow actual invocation global');
            const lexicalOwner={},invocationOwner={};let lexical;
            function lexicalIntroducer(){arrow=()=>{lexical=this;return new Error()};
                return arrow.call(invocationOwner)}
            check(capture(()=>lexicalIntroducer.call(lexicalOwner))[0].getThis()===invocationOwner&&
                lexical===lexicalOwner,'arrow invocation does not replace lexical this');
            setting((error,sites)=>sites,()=>{
                const pair=(()=>[new Error(),new Error()]).call(7);
                const a=pair[0].stack[0].getThis(),b=pair[1].stack[0].getThis();
                check(a instanceof Number&&a.valueOf()===7&&a===b,
                    'arrow primitive receiver initialized once in actual frame');
            });
            class Base{};class BeforeSuper extends Base{
                constructor(){const error=new Error();super();this.error=error}}
            const beforeSuper=capture(()=>new BeforeSuper().error)[0];
            check(beforeSuper.isConstructor()&&beforeSuper.getThis()===undefined&&
                beforeSuper.isToplevel(),'uninitialized receiver classification');
            function evalIntroducer(){return eval('new Error()')}
            const evalSite=capture(evalIntroducer)[0];
            check(evalSite.isEval()&&evalSite.getFileName()===undefined&&
                evalSite.getScriptNameOrSourceURL()===undefined&&
                evalSite.getEvalOrigin().includes('evalIntroducer'),
                'introduced script names are distinct from derived debugger location');
            function urlIntroducer(){return eval('new Error()\n//# sourceURL=native-owned-eval.js')}
            const urlSite=capture(urlIntroducer)[0];
            check(urlSite.getFileName()===undefined&&urlSite.getScriptNameOrSourceURL()==='native-owned-eval.js'&&
                urlSite.getEvalOrigin()==='native-owned-eval.js','actual source annotation precedence');
            function nestedIntroducer(){return eval('eval("new Error()")')}
            const nestedSite=capture(nestedIntroducer)[0];
            check(nestedSite.getEvalOrigin().includes('nestedIntroducer')&&
                (nestedSite.getEvalOrigin().match(/eval at/g)||[]).length===2,
                'native recursive introduction chain');
            globalThis.retainedEvalNativeSite=nestedSite;
            let builtinError;
            function publicBuiltinCallback(){builtinError=new Error()}
            const builtinSites=capture(()=>{[1].forEach(publicBuiltinCallback);return builtinError});
            const builtinSite=builtinSites.find(s=>s.getFunctionName()==='forEach');
            check(builtinSites[0].getFunction()===publicBuiltinCallback&&builtinSite,
                'real public builtin invocation retained');
            check(builtinSite.getThis()===undefined&&builtinSite.getFunction()===undefined&&
                builtinSite.getTypeName()==='Array'&&builtinSite.getMethodName()==='forEach'&&
                !builtinSite.isToplevel()&&!builtinSite.isNative(),
                'public builtin receiver metadata with strict identity privacy');
            check(builtinSite.getFileName()===null&&builtinSite.getScriptNameOrSourceURL()===null&&
                builtinSite.getLineNumber()===null&&builtinSite.getColumnNumber()===null&&
                builtinSite.toString()==='Array.forEach (<anonymous>)',
                'public builtin does not expose implementation source');
            globalThis.retainedBuiltinNativeSite=builtinSite;
            let speciesError;
            class ActualSpecies extends Array{
                static get [Symbol.species](){speciesError=new Error();return Array}}
            const speciesSites=capture(()=>{new ActualSpecies(1).map(x=>x);return speciesError});
            check(speciesSites.some(s=>s.getFunctionName()==='map')&&
                speciesSites.every(s=>s.getFunctionName()!=='ArraySpeciesCreate'&&
                    s.getFileName()!=='self-hosted'&&s.getScriptNameOrSourceURL()!=='self-hosted'),
                'private self-hosted helper remains hidden');
            const appliedFunction=function visibleTarget(){return new Error()};
            const appliedFrames=capture(()=>Reflect.apply(appliedFunction,null,[]));
            check(appliedFrames[0].getFunction()===appliedFunction&&
                appliedFrames.every(site=>site.getFunction()!==Reflect.apply&&
                    site.getFunctionName()!=='apply'),
                'actual forwarding implementation is not an extra boundary');
            const authoredApply={apply:function apply(){return new Error()}};
            check(capture(()=>authoredApply.apply())[0].getFunction()===authoredApply.apply&&
                capture(()=>authoredApply.apply())[0].getFunctionName()==='apply',
                'same-named authored function remains a real frame');
            const oldLimit=Object.getOwnPropertyDescriptor(Error,'stackTraceLimit');
            const limitedForwarding=()=>Reflect.apply(appliedFunction,null,[]);
            try{
                Object.defineProperty(Error,'stackTraceLimit',{value:2,writable:true,configurable:true});
                const sites=capture(limitedForwarding);
                check(sites.length===2&&sites[0].getFunction()===appliedFunction&&
                    sites[1].getFunction()===limitedForwarding,
                    'transparent implementation does not spend visible depth');
            }finally{if(oldLimit)Object.defineProperty(Error,'stackTraceLimit',oldLimit);
                else delete Error.stackTraceLimit}
            const dynamicCases=[
                [fn=>{},'eval'],
                [fn=>{void fn.name},'eval'],
                [fn=>{Object.getOwnPropertyDescriptor(fn,'name')},'eval'],
                [fn=>Object.defineProperty(fn,'name',{value:'native-renamed'}),'native-renamed'],
                [fn=>Object.defineProperty(fn,'name',{value:'anonymous'}),'anonymous'],
                [fn=>Object.defineProperty(fn,'name',{value:''}),'eval'],
                [fn=>Object.defineProperty(fn,'name',{value:null}),'eval'],
                [fn=>Object.defineProperty(fn,'name',{value:17}),'eval'],
                [fn=>{delete fn.name},'eval'],
                [fn=>Object.freeze(fn),'eval'],
                [fn=>Object.seal(fn),'eval'],
                [fn=>Object.preventExtensions(fn),'eval'],
                [fn=>Object.defineProperty(fn,'name',{enumerable:true}),'anonymous'],
                [fn=>Object.defineProperty(fn,'name',{writable:true}),'anonymous'],
                [fn=>Object.defineProperty(fn,'name',{}),'eval'],
                [fn=>Object.defineProperty(fn,'name',{configurable:true}),'eval'],
                [fn=>Object.defineProperty(fn,'name',{enumerable:false}),'eval'],
                [fn=>Object.defineProperty(fn,'name',{writable:false}),'eval'],
                [fn=>{Object.freeze(fn);Object.defineProperty(fn,'name',{value:'anonymous'})},'eval'],
                [fn=>{Object.freeze(fn);Object.defineProperty(fn,'name',{})},'eval'],
                [fn=>Object.defineProperty(fn,'name',{configurable:false}),'anonymous'],
                [fn=>{Object.seal(fn);Object.defineProperty(fn,'name',{value:'anonymous'})},'eval'],
                [fn=>{Object.preventExtensions(fn);Object.defineProperty(fn,'name',{value:'anonymous'})},'anonymous'],
            ];
            for(const [mutate,expected] of dynamicCases){
                const fn=new Function('return new Error()');mutate(fn);
                const dynamicSite=capture(fn)[0];
                check(dynamicSite.getFunction()===fn&&dynamicSite.getFunctionName()===expected,
                    'actual dynamic function/property debug-name provenance '+expected);
            }
            let dynamicGetterReads=0;
            const dynamicGetter=new Function('return new Error()');
            Object.defineProperty(dynamicGetter,'name',{get(){dynamicGetterReads++;
                throw new RangeError('fixture getter')}});
            const dynamicGetterSite=capture(dynamicGetter)[0];
            check(dynamicGetterSite.getFunctionName()==='eval'&&
                dynamicGetterSite.toString().startsWith('eval ')&&dynamicGetterReads===0,
                'dynamic debug-name fallback never calls authored getter');
            const explicitAnonymous=new Function('return function anonymous(){return new Error()}')();
            check(capture(explicitAnonymous)[0].getFunctionName()==='anonymous',
                'explicit nested name is not factory synthetic name');
            const frozenDynamic=new Function('return new Error()');Object.freeze(frozenDynamic);
            let failedDefinition=false;
            try{Object.defineProperty(frozenDynamic,'name',{value:'native-renamed'})}
                catch(error){failedDefinition=error instanceof TypeError}
            check(failedDefinition&&capture(frozenDynamic)[0].getFunctionName()==='eval',
                'failed definition cannot author name metadata');
            globalThis.retainedDynamicFunction=new Function('return new Error()');
            globalThis.retainedDynamicSite=capture(globalThis.retainedDynamicFunction)[0];
            calls=0;
            setting(()=>{calls++;return undefined},()=>{
                const error=new Error();check(error.stack===undefined&&error.stack===undefined&&calls===1,
                    'cached undefined');
            });
            calls=0;
            setting(()=>{calls++;throw new RangeError('authored')},()=>{
                const error=new Error();let throws=0;
                for(let i=0;i<2;i++)try{void error.stack}catch(e){if(e instanceof RangeError)throws++}
                check(calls===2&&throws===2,'exception retries');
            });
            calls=0;
            setting(()=>{calls++;check(typeof new Error().stack==='string','reentrant native fallback');
                return marker},()=>check(new Error().stack===marker&&calls===1,'context recursion guard'));
            let hookThis,errorArg;
            setting(function(error,frames){hookThis=this;errorArg=error;return frames},()=>{
                const error=new Error();check(Array.isArray(error.stack)&&hookThis===Error&&errorArg===error,
                    'hook invocation');
            });
            let fn,receiver;
            const retained=capture(()=>{
                receiver={method:function retainedFunction(){return new Error()}};
                fn=receiver.method;return receiver.method();
            })[0];
            check(retained.getFunction()===fn&&retained.getThis()===receiver&&
                retained.getFunctionName()==='retainedFunction','after return');
            receiver.marker=713;
            globalThis.retainedNativeSite=retained;
            return true;
        })()"#;
        rooted!(&in(cx) let mut result = UndefinedValue());
        let options=CompileOptionsWrapper::new(cx,c"native-callsite-mechanism.js".to_owned(),0);
        assert!(evaluate_script(cx,global.handle(),script,result.handle_mut(),options).is_ok());
        assert!(result.is_boolean()&&result.to_boolean());
        // The only retained graph is now the actual CallSite. Locals in the
        // completed script cannot keep the owner/function alive for this test.
        JS_GC(cx, GCReason::API);
        let options=CompileOptionsWrapper::new(cx,c"native-callsite-after-gc.js".to_owned(),0);
        let after_gc=r#"(() => {
            const site=globalThis.retainedNativeSite;
            if(site.getThis().marker!==713||site.getFunction()!==site.getThis().method||
                site.getFunctionName()!=='retainedFunction')
                throw new Error('native retained CallSite after real major GC');
            const evalSite=globalThis.retainedEvalNativeSite;
            if(evalSite.getFileName()!==undefined||
                !evalSite.getEvalOrigin().includes('nestedIntroducer'))
                throw new Error('native retained source metadata after real major GC');
            const builtinSite=globalThis.retainedBuiltinNativeSite;
            if(builtinSite.getTypeName()!=='Array'||builtinSite.getMethodName()!=='forEach'||
                builtinSite.getFileName()!==null||builtinSite.getThis()!==undefined)
                throw new Error('native public builtin metadata after real major GC');
            const dynamicSite=globalThis.retainedDynamicSite;
            if(dynamicSite.getFunctionName()!=='eval'||
                dynamicSite.getFunction()!==globalThis.retainedDynamicFunction)
                throw new Error('native dynamic-name provenance after major GC');
            Object.defineProperty(globalThis.retainedDynamicFunction,'name',{value:'native-renamed'});
            if(dynamicSite.getFunctionName()!=='native-renamed')
                throw new Error('native successful name replacement after capture');
            return true;
        })()"#;
        assert!(evaluate_script(cx,global.handle(),after_gc,result.handle_mut(),options).is_ok());
        assert!(result.is_boolean()&&result.to_boolean());
        // Exercise actual native Promise jobs and captured asynchronous parents,
        // not manually fabricated SavedFrames or formatter response objects.
        let options=CompileOptionsWrapper::new(cx,c"native-callsite-async-privacy.js".to_owned(),0);
        let async_script=r#"(async()=>{
            globalThis.nativeAsyncDone=false;globalThis.nativeAsyncFailed=false;
            const old=Object.getOwnPropertyDescriptor(Error,'prepareStackTrace');
            const check=(v,label)=>{if(!v)throw new Error('native async '+label)};
            try{
                Error.prepareStackTrace=(e,sites)=>sites;
                async function sloppyLeaf(){await Promise.resolve();return new Error()}
                async function sloppyParent(){return await sloppyLeaf()}
                const error=await sloppyParent();
                const site=error.stack.find(s=>s.getFunctionName()==='sloppyParent');
                check(site&&site.isAsync()&&site.getFunction()===sloppyParent&&
                    site.getThis()===globalThis,'real sloppy identity');
                globalThis.retainedAsyncNativeSite=site;
                async function strictParent(){'use strict';return await sloppyLeaf()}
                const strict=await strictParent();
                const strictSite=strict.stack.find(s=>s.getFunctionName()==='strictParent');
                check(strictSite&&strictSite.isAsync()&&strictSite.getThis()===undefined&&
                    strictSite.getFunction()===undefined,'strict parent privacy');
                async function strictLeaf(){'use strict';await Promise.resolve();return new Error()}
                async function olderSloppyParent(){return await strictLeaf()}
                const boundary=await olderSloppyParent();
                const boundarySite=boundary.stack.find(s=>s.getFunctionName()==='olderSloppyParent');
                check(boundarySite&&boundarySite.getThis()===undefined&&
                    boundarySite.getFunction()===undefined,'younger strict boundary');
                globalThis.nativeAsyncDone=true;
            }finally{
                if(old)Object.defineProperty(Error,'prepareStackTrace',old);
                else delete Error.prepareStackTrace;
            }
        })().catch(error=>{globalThis.nativeAsyncFailed=true;globalThis.nativeAsyncFailure=String(error)})"#;
        assert!(evaluate_script(cx,global.handle(),async_script,result.handle_mut(),options).is_ok());
        mozjs::jsapi::js::RunJobs(cx.raw_cx());
        JS_GC(cx, GCReason::API);
        let options=CompileOptionsWrapper::new(cx,c"native-callsite-async-after-gc.js".to_owned(),0);
        let after_jobs=r#"(() => {
            const site=globalThis.retainedAsyncNativeSite;
            return globalThis.nativeAsyncDone&&!globalThis.nativeAsyncFailed&&site.isAsync()&&
                site.getThis()===globalThis&&typeof site.getFunction()==='function'&&
                site.getFunctionName()==='sloppyParent';
        })()"#;
        assert!(evaluate_script(cx,global.handle(),after_jobs,result.handle_mut(),options).is_ok());
        if !result.is_boolean() || !result.to_boolean() {
            let options=CompileOptionsWrapper::new(cx,c"native-callsite-async-failure.js".to_owned(),0);
            assert!(evaluate_script(cx,global.handle(),"nativeAsyncFailure",result.handle_mut(),options).is_ok());
            if result.is_string() {
                let value=mozjs::conversions::jsstr_to_string(cx,std::ptr::NonNull::new(result.to_string()).unwrap());
                panic!("native async regression: {value}");
            }
            panic!("native async regression: no failure label");
        }
    }
}
