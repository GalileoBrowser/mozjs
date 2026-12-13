// Expected results are pinned real Chrome/Firefox observations, never candidate output.
function revoked(target = {}) {
  const value = Proxy.revocable(target, {});
  value.revoke();
  return value.proxy;
}

  const cases = [
    ['get', () => revoked().field],
    ['get-through-prototype', () => Object.create(revoked()).field],
    ['set', () => Reflect.set(revoked(), 'field', 1)],
    ['has', () => 'field' in revoked()],
    ['getOwnPropertyDescriptor', () => Object.getOwnPropertyDescriptor(revoked(), 'field')],
    ['defineProperty', () => Object.defineProperty(revoked(), 'field', {value: 1})],
    ['ownKeys', () => Reflect.ownKeys(revoked())],
    ['deleteProperty', () => Reflect.deleteProperty(revoked(), 'field')],
    ['getPrototypeOf', () => Object.getPrototypeOf(revoked())],
    ['setPrototypeOf', () => Object.setPrototypeOf(revoked(), {})],
    ['isExtensible', () => Object.isExtensible(revoked())],
    ['preventExtensions', () => Object.preventExtensions(revoked())],
    ['apply', () => Reflect.apply(revoked(function() {}), null, [])],
    ['construct', () => Reflect.construct(revoked(function() {}), [])],
    ['IsArray', () => Array.isArray(revoked([]))],
    ['object-toString', () => Object.prototype.toString.call(revoked([]))],
    ['object-spread', () => ({...revoked({field: 1})})],
    ['array-spread', () => [...revoked([])]],
    ['json-stringify', () => JSON.stringify(revoked())],
    ['object-keys', () => Object.keys(revoked())],
    ['object-assign', () => Object.assign({}, revoked())],
    ['typeof-callable-control', () => typeof revoked(function() {})],
    ['function-source-control', () => Function.prototype.toString.call(revoked(function() {}))],
  ];

const expectedByFamily={"chrome":[{"label":"get","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked"},{"label":"get-through-prototype","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked"},{"label":"set","success":false,"name":"TypeError","message":"Cannot perform 'set' on a proxy that has been revoked"},{"label":"has","success":false,"name":"TypeError","message":"Cannot perform 'has' on a proxy that has been revoked"},{"label":"getOwnPropertyDescriptor","success":false,"name":"TypeError","message":"Cannot perform 'getOwnPropertyDescriptor' on a proxy that has been revoked"},{"label":"defineProperty","success":false,"name":"TypeError","message":"Cannot perform 'defineProperty' on a proxy that has been revoked"},{"label":"ownKeys","success":false,"name":"TypeError","message":"Cannot perform 'ownKeys' on a proxy that has been revoked"},{"label":"deleteProperty","success":false,"name":"TypeError","message":"Cannot perform 'deleteProperty' on a proxy that has been revoked"},{"label":"getPrototypeOf","success":false,"name":"TypeError","message":"Cannot perform 'getPrototypeOf' on a proxy that has been revoked"},{"label":"setPrototypeOf","success":false,"name":"TypeError","message":"Cannot perform 'setPrototypeOf' on a proxy that has been revoked"},{"label":"isExtensible","success":false,"name":"TypeError","message":"Cannot perform 'isExtensible' on a proxy that has been revoked"},{"label":"preventExtensions","success":false,"name":"TypeError","message":"Cannot perform 'preventExtensions' on a proxy that has been revoked"},{"label":"apply","success":false,"name":"TypeError","message":"Cannot perform 'apply' on a proxy that has been revoked"},{"label":"construct","success":false,"name":"TypeError","message":"Cannot perform 'construct' on a proxy that has been revoked"},{"label":"IsArray","success":false,"name":"TypeError","message":"Cannot perform 'IsArray' on a proxy that has been revoked"},{"label":"object-toString","success":false,"name":"TypeError","message":"Cannot perform 'Object.prototype.toString' on a proxy that has been revoked"},{"label":"object-spread","success":false,"name":"TypeError","message":"Cannot perform 'ownKeys' on a proxy that has been revoked"},{"label":"array-spread","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked"},{"label":"json-stringify","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked"},{"label":"object-keys","success":false,"name":"TypeError","message":"Cannot perform 'ownKeys' on a proxy that has been revoked"},{"label":"object-assign","success":false,"name":"TypeError","message":"Cannot perform 'ownKeys' on a proxy that has been revoked"},{"label":"typeof-callable-control","success":true,"type":"string","value":"function"},{"label":"function-source-control","success":true,"type":"string","value":"function () { [native code] }"}],"firefox":[{"label":"get","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"get-through-prototype","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"set","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"has","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"getOwnPropertyDescriptor","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"defineProperty","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"ownKeys","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"deleteProperty","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"getPrototypeOf","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"setPrototypeOf","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"isExtensible","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"preventExtensions","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"apply","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"construct","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"IsArray","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"object-toString","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"object-spread","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"array-spread","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"json-stringify","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"object-keys","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"object-assign","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy"},{"label":"typeof-callable-control","success":true,"type":"string","value":"function"},{"label":"function-source-control","success":true,"type":"string","value":"function () {\n    [native code]\n}"}]};
function collectProxyErrorResults() {
  return cases.map(([label, action]) => {
    try {
      const value = action();
      return {label, success: true, type: typeof value, value};
    } catch (error) {
      const descriptor = Object.getOwnPropertyDescriptor(error, 'message');
      return {label, success: false, name: error.name, message: error.message,
        nativeTypeError: error instanceof TypeError && Object.getPrototypeOf(error) === TypeError.prototype,
        messageDescriptor: !!descriptor && descriptor.writable && descriptor.configurable && !descriptor.enumerable};
    }
  });
}
function verifyProxyErrorContracts(family) {
  let checks = 0;
  function check(ok, label) {
    if (!ok) throw new Error('Proxy contract ' + family + ': ' + label);
    checks++;
  }
  check(Object.hasOwn(expectedByFamily, family), 'explicit family');
  for (const row of collectProxyErrorResults()) {
    const expected = expectedByFamily[family].find(item => item.label === row.label);
    check(!!expected, row.label + ' pinned reference');
    for (const key of Object.keys(expected)) {
      check(Object.is(row[key], expected[key]), row.label + ' ' + key);
    }
    if (!row.success) {
      check(row.nativeTypeError, row.label + ' genuine intrinsic TypeError');
      check(row.messageDescriptor, row.label + ' native message descriptor');
    }
  }
  // A user exception from a trap must propagate unchanged, including frozen
  // errors and non-Error values. Never reformat an arbitrary pending exception.
  for (const thrown of [Object.freeze(new Error('authored')), Object.freeze({value: 1}), 7, null, undefined]) {
    let ran = 0, caught = false;
    const value = new Proxy({}, {get() {ran++; throw thrown;}});
    try { value.field; } catch (error) {caught = true;check(error === thrown, 'authored exception identity');}
    check(caught && ran === 1, 'exact trap invocation');
  }
  const log = [];
  const value = new Proxy({field: 3}, {get(target, key, receiver) {
    log.push(key);return Reflect.get(target, key, receiver);
  }});
  check(value.field === 3 && log.length === 1 && log[0] === 'field', 'successful native proxy behavior');
  return checks;
}
