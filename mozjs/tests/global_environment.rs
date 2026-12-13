/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

use std::ptr;

use mozjs::jsapi::{JSPROP_PERMANENT, JSPROP_READONLY, OnNewGlobalHookOption, SupportUnscopables};
use mozjs::jsval::{Int32Value, UndefinedValue};
use mozjs::realm::AutoRealm;
use mozjs::rooted;
use mozjs::rust::wrappers2::{
    Evaluate1, JS_DefineProperty, JS_GetProperty, JS_NewGlobalObject, JS_NewPlainObject,
};
use mozjs::rust::{CompileOptionsWrapper, EnvironmentChain};
use mozjs::rust::{JSEngine, RealmOptions, Runtime, SIMPLE_GLOBAL_CLASS};

#[test]
fn native_global_bindings_preserve_this_and_lexicals() {
    let engine = JSEngine::init().unwrap();
    let mut runtime = Runtime::new(engine.handle());
    let context = runtime.cx();
    let options = RealmOptions::default();
    unsafe {
        rooted!(&in(context) let global = JS_NewGlobalObject(
            context, &SIMPLE_GLOBAL_CLASS, ptr::null_mut(),
            OnNewGlobalHookOption::FireOnNewGlobalHook, &*options,
        ));
        assert!(!global.is_null());
        let mut realm = AutoRealm::new_from_handle(context, global.handle());
        let context = &mut realm.current_realm();
        rooted!(&in(context) let target = JS_NewPlainObject(context));
        assert!(!target.is_null());
        // The host exposes reviewed real intrinsics on the public target.
        // The private embedding global must not be a fallback name source.
        rooted!(&in(context) let mut intrinsic = UndefinedValue());
        for name in [
            c"Object",
            c"Reflect",
            c"Symbol",
            c"DisposableStack",
            c"AsyncDisposableStack",
            c"SuppressedError",
            c"Error",
            c"TypeError",
            c"Promise",
            c"ReferenceError",
            c"undefined",
        ] {
            assert!(JS_GetProperty(
                context,
                global.handle().into(),
                name.as_ptr(),
                intrinsic.handle_mut().into()
            ));
            assert!(name == c"undefined" || !intrinsic.is_undefined());
            assert!(JS_DefineProperty(
                context,
                target.handle().into(),
                name.as_ptr(),
                intrinsic.handle().into(),
                if name == c"undefined" {
                    (JSPROP_PERMANENT | JSPROP_READONLY) as u32
                } else {
                    0
                }
            ));
        }
        rooted!(&in(context) let private_value = Int32Value(103));
        assert!(JS_DefineProperty(
            context,
            global.handle().into(),
            c"scopePrivate".as_ptr(),
            private_value.handle().into(),
            0
        ));
        let chain = EnvironmentChain::new(context.raw_cx(), SupportUnscopables::Yes);
        chain.append(target.get());
        assert!(chain.set_global_object_environment());

        let programs = [
            "var scopeSelf=this; (function(){return this===scopeSelf;})();",
            "var scopeStrict=function(){'use strict';return this===undefined;}; scopeStrict();",
            "var scopeSloppy=function(){return this===scopeSelf;}; scopeSloppy();",
            "scopeSloppy.call(undefined)&&scopeSloppy.call(null);",
            "scopeSloppy.bind(undefined)();",
            "(function*(){yield this===scopeSelf;})().next().value;",
            "var scopeExplicit={n:7};(function(){return this===scopeExplicit;}).call(scopeExplicit);",
            "(function(){'use strict';return this;}).call(7)===7;",
            "let scopeLexical=41; var scopeVariable=43; scopeLexical+scopeVariable===84;",
            "scopeLexical===41&&scopeVariable===43;",
            "for(var i=0;i<25000;i++){scopeStrict();scopeSloppy();}scopeStrict()&&scopeSloppy();",
            "(function(){with({scopeStrict:scopeStrict}){return scopeStrict()===false;}})();",
            "this[Symbol.unscopables]={scopeVariable:true};scopeVariable===43;",
            "typeof scopePrivate==='undefined'&&typeof scopeMissing==='undefined';",
            "(function(){try{scopePrivate;return false;}catch(e){return e.name==='ReferenceError';}})();",
            "(function(){try{scopeMissing;return false;}catch(e){return e.name==='ReferenceError';}})();",
            "(function(){'use strict';try{scopeUndeclared=53;return false;}catch(e){return e.name==='ReferenceError'&&!Object.hasOwn(scopeSelf,'scopeUndeclared');}})();",
            "scopeSloppyWrite=57;scopeSelf.scopeSloppyWrite===57&&Object.hasOwn(scopeSelf,'scopeSloppyWrite');",
            "(function(){'use strict';scopeSloppyWrite=59;return scopeSelf.scopeSloppyWrite===59;})();",
            "var scopeDeclared=17;var scopeDescriptor=Object.getOwnPropertyDescriptor(scopeSelf,'scopeDeclared');scopeDescriptor.enumerable&&scopeDescriptor.writable&&!scopeDescriptor.configurable;",
            "!delete scopeSelf.scopeDeclared&&scopeDeclared===17;",
            "Object.defineProperty(scopeSelf,'scopeExisting',{value:19,writable:true,configurable:true});true;",
            "var scopeExisting;scopeExisting===19&&Object.getOwnPropertyDescriptor(scopeSelf,'scopeExisting').configurable;",
            "var toString;Object.hasOwn(scopeSelf,'toString')&&toString===undefined&&!Object.getOwnPropertyDescriptor(scopeSelf,'toString').configurable;",
            "let scopeHiddenLexical=61;scopeHiddenLexical===61&&!('scopeHiddenLexical' in scopeSelf);",
            "Object.defineProperty(scopeSelf,'scopeReadonly',{value:29,writable:false,configurable:true});(function(){'use strict';try{scopeReadonly=31;return false;}catch(e){return e.name==='TypeError'&&scopeReadonly===29;}})();",
            "var scopeWarmMissing=function(){try{scopePrivate;return false;}catch(e){return e.name==='ReferenceError';}};for(var j=0;j<25000;j++){scopeWarmMissing();}scopeWarmMissing();",
            "typeof Symbol.dispose==='symbol'&&typeof Symbol.asyncDispose==='symbol'&&Symbol.prototype.constructor===Symbol;",
            "var nativeDisposeDescriptor=Object.getOwnPropertyDescriptor(Symbol,'dispose');!nativeDisposeDescriptor.writable&&!nativeDisposeDescriptor.enumerable&&!nativeDisposeDescriptor.configurable;",
            "var nativeStack=new DisposableStack();Object.getPrototypeOf(nativeStack)===DisposableStack.prototype&&nativeStack.constructor===DisposableStack&&!nativeStack.disposed&&nativeStack[Symbol.dispose]===nativeStack.dispose;",
            "var nativeDisposeOrder=[];nativeStack.defer(()=>nativeDisposeOrder.push(1));nativeStack.defer(()=>nativeDisposeOrder.push(2));nativeStack.dispose();nativeStack.dispose();nativeStack.disposed&&nativeDisposeOrder.join(',')==='2,1';",
            "(function(){var s=new DisposableStack();s.defer(()=>{throw undefined;});try{s.dispose();return false;}catch(e){return e===undefined&&s.disposed;}})();",
            "(function(){try{DisposableStack.prototype.dispose.call({});return false;}catch(e){return e instanceof TypeError;}})();",
            "(function(){var s=new DisposableStack();s.defer(()=>{throw 'first';});s.defer(()=>{throw undefined;});try{s.dispose();return false;}catch(e){return e instanceof SuppressedError&&e instanceof Error&&e.error==='first'&&e.suppressed===undefined;}})();",
            "(function(){var s=new DisposableStack();var count=0;s.defer(()=>count++);var moved=s.move();s.dispose();moved.dispose();return s.disposed&&moved.disposed&&count===1;})();",
            "var nativeUsingOrder=[];{using nativeResource={[Symbol.dispose](){nativeUsingOrder.push(1);}};}nativeUsingOrder.join(',')==='1';",
            "var nativeAsyncStack=new AsyncDisposableStack();var nativeAsyncPromise=nativeAsyncStack.disposeAsync();nativeAsyncStack.disposed&&nativeAsyncPromise instanceof Promise&&nativeAsyncStack.constructor===AsyncDisposableStack&&nativeAsyncStack[Symbol.asyncDispose]===nativeAsyncStack.disposeAsync;",
        ];
        for program in programs {
            let options =
                CompileOptionsWrapper::new(context, c"global-scope-control".to_owned(), 1);
            let units: Vec<u16> = program.encode_utf16().collect();
            let mut source = mozjs::rust::transform_u16_to_source_text(&units);
            rooted!(&in(context) let mut result = UndefinedValue());
            assert!(
                Evaluate1(
                    context,
                    chain.get(),
                    options.ptr,
                    &mut source,
                    result.handle_mut()
                ),
                "{program}"
            );
            assert!(result.is_boolean() && result.to_boolean(), "{program}");
        }

        // A separate ordinary with-like embedding chain retains its original
        // implicit receiver. This policy must not change unrelated embedders.
        rooted!(&in(context) let ordinary = JS_NewPlainObject(context));
        let ordinary_chain = EnvironmentChain::new(context.raw_cx(), SupportUnscopables::No);
        ordinary_chain.append(ordinary.get());
        let options = CompileOptionsWrapper::new(context, c"ordinary-scope-control".to_owned(), 1);
        let units: Vec<u16> = "var ordinarySelf=this;var ordinaryStrict=function(){'use strict';return this===ordinarySelf;};ordinaryStrict()&&scopePrivate===103;"
            .encode_utf16().collect();
        let mut source = mozjs::rust::transform_u16_to_source_text(&units);
        rooted!(&in(context) let mut result = UndefinedValue());
        assert!(Evaluate1(
            context,
            ordinary_chain.get(),
            options.ptr,
            &mut source,
            result.handle_mut()
        ));
        assert!(result.is_boolean() && result.to_boolean());

        // Rooted chain/lexical edges must remain correct across moving GC.
        mozjs::jsapi::JS_GC(context.raw_cx(), mozjs::jsapi::GCReason::API);
        let options = CompileOptionsWrapper::new(context, c"post-gc-scope-control".to_owned(), 1);
        let units: Vec<u16> = "scopeSelf===this&&scopeLexical===41&&scopeStrict()&&scopeSloppy()&&Symbol.prototype.constructor===Symbol&&nativeStack.disposed&&nativeUsingOrder.join(',')==='1';"
            .encode_utf16()
            .collect();
        let mut source = mozjs::rust::transform_u16_to_source_text(&units);
        assert!(Evaluate1(
            context,
            chain.get(),
            options.ptr,
            &mut source,
            result.handle_mut()
        ));
        assert!(result.is_boolean() && result.to_boolean());
    }
}
