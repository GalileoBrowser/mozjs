/* MPL-2.0: Independent Chrome/Firefox function-entry realm contracts. */
function verifyFunctionEntryRealms(outer, inner, families, check) {
  const rows = [];
  function revoked(r, callable = false) {
    const result = r.Proxy.revocable(callable ? r.Function('') : new r.Object(), {});
    result.revoke();
    return result.proxy;
  }
  function observe(label, action) {
    try { action(); rows.push({label, success: true}); }
    catch (error) {
      const proto = Object.getPrototypeOf(error);
      rows.push({label, success: false, name: error.name, message: error.message,
        errorRealm: proto === outer[error.name].prototype ? 'outer' : proto === inner[error.name].prototype ? 'inner' : 'other'});
    }
  }
  for (const [direction, caller, owner] of [
    ['outer-on-inner', outer, inner], ['inner-on-outer', inner, outer],
    ['outer-on-outer', outer, outer], ['inner-on-inner', inner, inner],
  ]) {
    const ClassCtor = owner.Function('return class ClassCtor {}')();
    const PlainCtor = owner.Function('return function PlainCtor() {}')();
    const boundClass = caller.Function.prototype.bind.call(ClassCtor, null);
    const boundPlain = caller.Function.prototype.bind.call(PlainCtor, null);
    observe('class-call:' + direction, () => caller.Reflect.apply(ClassCtor, null, []));
    observe('bound-class-call:' + direction, () => caller.Reflect.apply(boundClass, null, []));
    observe('constructor-revoked-newtarget:' + direction, () => caller.Reflect.construct(PlainCtor, [], revoked(caller, true)));
    observe('bound-constructor-revoked-newtarget:' + direction, () => caller.Reflect.construct(boundPlain, [], revoked(caller, true)));
    const Derived = owner.Function('return class Derived extends Object { constructor() { super(); return 7; } }')();
    observe('derived-primitive-return:' + direction, () => caller.Reflect.construct(Derived, []));
    const NoSuper = owner.Function('return class NoSuper extends Object { constructor() {} }')();
    observe('derived-return-before-super:' + direction, () => caller.Reflect.construct(NoSuper, []));
    const EarlyThis = owner.Function('return class EarlyThis extends Object { constructor() { this.field = 1; } }')();
    observe('derived-this-before-super:' + direction, () => caller.Reflect.construct(EarlyThis, []));
    const bad = revoked(owner);
    const get = caller.Function('bad', 'get',
      'return function(target, key, receiver) { if (key === "prototype") return get(bad, "field"); return get(target, key, receiver); }'
    )(bad, caller.Reflect.get);
    const newTarget = new caller.Proxy(caller.Function(''), {get});
    observe('constructor-native-reentry:' + direction, () => caller.Reflect.construct(PlainCtor, [], newTarget));
  }

const references = {"chrome":[{"label":"class-call:outer-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-class-call:outer-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"constructor-revoked-newtarget:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-constructor-revoked-newtarget:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-primitive-return:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-return-before-super:outer-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"derived-this-before-super:outer-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"constructor-native-reentry:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"class-call:inner-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-class-call:inner-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"constructor-revoked-newtarget:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-constructor-revoked-newtarget:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-primitive-return:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-return-before-super:inner-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"derived-this-before-super:inner-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"constructor-native-reentry:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"class-call:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-class-call:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"constructor-revoked-newtarget:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-constructor-revoked-newtarget:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-primitive-return:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-return-before-super:outer-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"derived-this-before-super:outer-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"constructor-native-reentry:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"class-call:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-class-call:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"constructor-revoked-newtarget:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-constructor-revoked-newtarget:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-primitive-return:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-return-before-super:inner-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"derived-this-before-super:inner-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"constructor-native-reentry:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"}],"firefox":[{"label":"class-call:outer-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-class-call:outer-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"constructor-revoked-newtarget:outer-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-constructor-revoked-newtarget:outer-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-primitive-return:outer-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-return-before-super:outer-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"derived-this-before-super:outer-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"constructor-native-reentry:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"class-call:inner-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-class-call:inner-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"constructor-revoked-newtarget:inner-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-constructor-revoked-newtarget:inner-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-primitive-return:inner-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-return-before-super:inner-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"derived-this-before-super:inner-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"constructor-native-reentry:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"class-call:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-class-call:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"constructor-revoked-newtarget:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"bound-constructor-revoked-newtarget:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-primitive-return:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"derived-return-before-super:outer-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"derived-this-before-super:outer-on-outer","success":false,"name":"ReferenceError","errorRealm":"outer"},{"label":"constructor-native-reentry:outer-on-outer","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"class-call:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-class-call:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"constructor-revoked-newtarget:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"bound-constructor-revoked-newtarget:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-primitive-return:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"derived-return-before-super:inner-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"derived-this-before-super:inner-on-inner","success":false,"name":"ReferenceError","errorRealm":"inner"},{"label":"constructor-native-reentry:inner-on-inner","success":false,"name":"TypeError","errorRealm":"inner"}]};
check(rows.length === 32, 'function-entry path count');
for (let i = 0; i < rows.length; i++) {
 const actual = rows[i];
 const direction = actual.label.split(':')[1];
 const owner = direction.endsWith('-on-inner') ? 'inner' : 'outer';
 const expected = references[families[owner]][i];
 for (const key of Object.keys(expected)) check(actual[key] === expected[key], actual.label + ' ' + key + ': ' + actual[key] + ' !== ' + expected[key]);
}
return rows.length;
}

// Exercise the actual constructor body in every selected realm and tier. The
// callback records the native call while its script caller is still a live
// constructor frame, so Baseline and Ion paths are separately observable.
function verifyDerivedConstructorJit(outer, inner, tier, check) {
  let cases = 0;
  for (const [owner, label] of [['outer', outer], ['inner', inner]]) {
    const makeDerived = label.Function('states', `return class DerivedWitness extends Object {
      constructor() {
        super();
        nativeResultBeforeCallbackForTest.call(this, () => {
          states.push(readNativeInvocationForTest(nativeResultBeforeCallbackForTest, this, false));
        });
        return 7;
      }
    }`);
    const makeNested = label.Function('Inner', `return class NestedWitness extends Object {
      constructor() { super(); return new Inner(); }
    }`);
    const directNew = label.Function('Ctor', 'return new Ctor();');
    const reflectConstruct = label.Function('Ctor', 'return Reflect.construct(Ctor, []);');
    const run = label.Function('invoke', 'Ctor', `
      try {
        invoke(Ctor);
      } catch (error) {
        if (Object.getPrototypeOf(error) !== TypeError.prototype) throw error;
        return;
      }
      throw new Error('derived constructor returning a primitive did not throw');
    `);
    for (const [kind, invoke] of [
      ['new', directNew],
      ['Reflect.construct', reflectConstruct],
      ['nested', directNew],
    ]) {
      const states = label.Array();
      const derived = makeDerived(states);
      const ctor = kind === 'nested' ? makeNested(derived) : derived;
      const recorded = states;
      for (let i = 0; i < 300; i++) run(invoke, ctor);
      check(recorded.length === 300, owner + ' ' + kind + ' callback count');
      if (tier === 1) {
        check(recorded.some(s => (s & 2) && (s & 32)), owner + ' ' + kind + ' real Baseline constructor caller');
      }
      if (tier === 2) {
        check(recorded.some(s => (s & 2) && (s & 64)), owner + ' ' + kind + ' real Ion constructor caller');
      }
      cases++;
    }
  }
  return cases;
}
