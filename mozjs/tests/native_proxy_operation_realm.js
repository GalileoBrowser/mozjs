/* MPL-2.0: Shared local browser/native regression fixture. */
function collectForwardingOperationRealms(outer, inner, bridge, assert_equals) {
  const realms = [['outer', outer], ['inner', inner], ['bridge', bridge]];
  // Capture intrinsics before any author replacement control runs.
  const prototypes = realms.map(([name, r]) => [name, r.TypeError.prototype]);
  const getPrototypeOf = Object.getPrototypeOf;
  const rows = [];
  function revoked(r, callable = false) {
    const result = r.Proxy.revocable(callable ? r.Function('') : new r.Object(), new r.Object());
    result.revoke();
    return result.proxy;
  }
  function observe(label, action, original) {
    try {
      const value = action();
      rows.push({label, success: true, type: typeof value,
        ...(typeof value === 'number' ? {value} : {})});
    } catch (error) {
      const proto = error !== null && (typeof error === 'object' || typeof error === 'function') ? getPrototypeOf(error) : null;
      rows.push({label, success: false, name: error && error.name, message: error && error.message,
        errorRealm: prototypes.find(([, prototype]) => proto === prototype)?.[0] || 'other',
        ...(original !== undefined ? {authoredIdentityPreserved: error === original} : {})});
    }
  }
  const directions = [['outer-on-inner', outer, inner], ['inner-on-outer', inner, outer]];
  for (const [direction, caller, owner] of directions) {
    for (const [name, callable, operation] of [
      ['get', false, p => caller.Reflect.get(p, 'field')],
      ['ownKeys', false, p => caller.Reflect.ownKeys(p)],
      ['apply', true, p => caller.Reflect.apply(p, null, [])],
      ['construct', true, p => caller.Reflect.construct(p, [])],
    ]) {
      const target = revoked(bridge, callable);
      const proxy = new owner.Proxy(target, new owner.Object());
      observe('transparent-chain-' + name + ':' + direction, () => operation(proxy));
    }
    for (const [name, operation] of [
      ['get', p => caller.Reflect.get(p, 'field')],
      ['has', p => caller.Reflect.has(p, 'field')],
      ['set', p => caller.Reflect.set(p, 'field', 1)],
    ]) {
      const object = new owner.Object();
      owner.Object.setPrototypeOf(object, revoked(bridge));
      observe('inherited-revoked-' + name + ':' + direction, () => operation(object));
    }
    {
      const proxy = new owner.Proxy(new owner.Object(), revoked(bridge));
      observe('revoked-handler:' + direction, () => caller.Reflect.get(proxy, 'field'));
    }
    {
      const handler = new owner.Object();
      const bad = revoked(bridge);
      owner.Object.defineProperty(handler, 'get', {
        get: owner.Function('bad', 'return function () { return bad.field; }')(bad)
      });
      const proxy = new owner.Proxy(new owner.Object(), handler);
      observe('script-trap-getter-reentry:' + direction, () => caller.Reflect.get(proxy, 'field'));
    }
    {
      const object = new owner.Object();
      owner.Object.setPrototypeOf(object, revoked(bridge));
      owner.Object.defineProperty(object, 'field', {get: owner.Array.prototype.join});
      observe('native-getter-reentry:' + direction, () => caller.Reflect.get(object, 'field'));
    }
    {
      const object = new owner.Object();
      owner.Object.setPrototypeOf(object, revoked(bridge));
      owner.Object.defineProperty(object, 'field', {get: caller.Array.prototype.join});
      observe('caller-native-getter-reentry:' + direction, () => caller.Reflect.get(object, 'field'));
    }
    {
      const target = revoked(bridge);
      const handler = new owner.Object();
      owner.Object.defineProperty(handler, 'get', {get: owner.Function('return undefined')});
      const proxy = new owner.Proxy(target, handler);
      observe('script-getter-returns-forwarding:' + direction, () => caller.Reflect.get(proxy, 'field'));
    }
    {
      const target = revoked(bridge);
      const handler = new owner.Object();
      let proxyAndRevoke;
      owner.Object.defineProperty(handler, 'get', {get() { proxyAndRevoke.revoke(); return undefined; }});
      proxyAndRevoke = owner.Proxy.revocable(target, handler);
      observe('getter-revokes-then-forwards:' + direction, () => caller.Reflect.get(proxyAndRevoke.proxy, 'field'));
    }
    {
      const original = Object.freeze(new bridge.TypeError('nested authored fixture'));
      const target = new bridge.Proxy(new bridge.Object(), {get() {throw original;}});
      const proxy = new owner.Proxy(target, new owner.Object());
      observe('frozen-authored-forwarding:' + direction, () => caller.Reflect.get(proxy, 'field'), original);
    }
    {
      const original = Object.freeze({name: 'AuthoredValue', message: 'non-error fixture'});
      const proxy = new owner.Proxy(new owner.Object(), {get() {throw original;}});
      observe('non-error-authored:' + direction, () => caller.Reflect.get(proxy, 'field'), original);
    }
    {
      const pair = owner.Proxy.revocable(owner.Function('return 7'), new owner.Object());
      const bound = caller.Function.prototype.bind.call(pair.proxy, null);
      pair.revoke();
      observe('bound-revoked-call:' + direction, () => caller.Reflect.apply(bound, null, []));
      observe('bound-revoked-construct:' + direction, () => caller.Reflect.construct(bound, []));
    }
    {
      const proxy = new owner.Proxy(owner.Object.assign(new owner.Object(), {field: 7}), new owner.Object());
      observe('successful-forwarding:' + direction, () => caller.Reflect.get(proxy, 'field'));
    }
    {
      const original = owner.TypeError;
      const bad = revoked(owner);
      let replacementCalls = 0;
      owner.TypeError = function () { replacementCalls++; throw new Error('must not invoke authored TypeError'); };
      try {
        observe('replaced-public-TypeError:' + direction, () => caller.Reflect.get(bad, 'field'));
        assert_equals(replacementCalls, 0, 'Native error creation uses captured intrinsics');
      } finally {
        owner.TypeError = original;
      }
    }
  }
  return rows;
}
const forwardingOperationRealmReferences = {"chrome":[{"label":"transparent-chain-get:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"transparent-chain-ownKeys:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'ownKeys' on a proxy that has been revoked","errorRealm":"outer"},{"label":"transparent-chain-apply:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'apply' on a proxy that has been revoked","errorRealm":"outer"},{"label":"transparent-chain-construct:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'construct' on a proxy that has been revoked","errorRealm":"outer"},{"label":"inherited-revoked-get:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"inherited-revoked-has:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'has' on a proxy that has been revoked","errorRealm":"outer"},{"label":"inherited-revoked-set:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'set' on a proxy that has been revoked","errorRealm":"outer"},{"label":"revoked-handler:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"script-trap-getter-reentry:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"native-getter-reentry:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"caller-native-getter-reentry:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"script-getter-returns-forwarding:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"getter-revokes-then-forwards:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"frozen-authored-forwarding:outer-on-inner","success":false,"name":"TypeError","message":"nested authored fixture","errorRealm":"bridge","authoredIdentityPreserved":true},{"label":"non-error-authored:outer-on-inner","success":false,"name":"AuthoredValue","message":"non-error fixture","errorRealm":"other","authoredIdentityPreserved":true},{"label":"bound-revoked-call:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'apply' on a proxy that has been revoked","errorRealm":"outer"},{"label":"bound-revoked-construct:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'construct' on a proxy that has been revoked","errorRealm":"outer"},{"label":"successful-forwarding:outer-on-inner","success":true,"type":"number","value":7},{"label":"replaced-public-TypeError:outer-on-inner","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"transparent-chain-get:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"transparent-chain-ownKeys:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'ownKeys' on a proxy that has been revoked","errorRealm":"inner"},{"label":"transparent-chain-apply:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'apply' on a proxy that has been revoked","errorRealm":"inner"},{"label":"transparent-chain-construct:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'construct' on a proxy that has been revoked","errorRealm":"inner"},{"label":"inherited-revoked-get:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"inherited-revoked-has:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'has' on a proxy that has been revoked","errorRealm":"inner"},{"label":"inherited-revoked-set:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'set' on a proxy that has been revoked","errorRealm":"inner"},{"label":"revoked-handler:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"script-trap-getter-reentry:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"native-getter-reentry:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"outer"},{"label":"caller-native-getter-reentry:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"script-getter-returns-forwarding:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"getter-revokes-then-forwards:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"},{"label":"frozen-authored-forwarding:inner-on-outer","success":false,"name":"TypeError","message":"nested authored fixture","errorRealm":"bridge","authoredIdentityPreserved":true},{"label":"non-error-authored:inner-on-outer","success":false,"name":"AuthoredValue","message":"non-error fixture","errorRealm":"other","authoredIdentityPreserved":true},{"label":"bound-revoked-call:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'apply' on a proxy that has been revoked","errorRealm":"inner"},{"label":"bound-revoked-construct:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'construct' on a proxy that has been revoked","errorRealm":"inner"},{"label":"successful-forwarding:inner-on-outer","success":true,"type":"number","value":7},{"label":"replaced-public-TypeError:inner-on-outer","success":false,"name":"TypeError","message":"Cannot perform 'get' on a proxy that has been revoked","errorRealm":"inner"}],"firefox":[{"label":"transparent-chain-get:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"transparent-chain-ownKeys:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"transparent-chain-apply:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"transparent-chain-construct:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"inherited-revoked-get:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"inherited-revoked-has:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"inherited-revoked-set:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"revoked-handler:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"script-trap-getter-reentry:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"native-getter-reentry:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"caller-native-getter-reentry:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"script-getter-returns-forwarding:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"getter-revokes-then-forwards:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"frozen-authored-forwarding:outer-on-inner","success":false,"name":"TypeError","message":"nested authored fixture","errorRealm":"bridge","authoredIdentityPreserved":true},{"label":"non-error-authored:outer-on-inner","success":false,"name":"AuthoredValue","message":"non-error fixture","errorRealm":"other","authoredIdentityPreserved":true},{"label":"bound-revoked-call:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"bound-revoked-construct:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"successful-forwarding:outer-on-inner","success":true,"type":"number","value":7},{"label":"replaced-public-TypeError:outer-on-inner","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"transparent-chain-get:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"transparent-chain-ownKeys:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"transparent-chain-apply:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"transparent-chain-construct:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"inherited-revoked-get:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"inherited-revoked-has:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"inherited-revoked-set:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"revoked-handler:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"script-trap-getter-reentry:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"native-getter-reentry:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"outer"},{"label":"caller-native-getter-reentry:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"script-getter-returns-forwarding:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"getter-revokes-then-forwards:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"frozen-authored-forwarding:inner-on-outer","success":false,"name":"TypeError","message":"nested authored fixture","errorRealm":"bridge","authoredIdentityPreserved":true},{"label":"non-error-authored:inner-on-outer","success":false,"name":"AuthoredValue","message":"non-error fixture","errorRealm":"other","authoredIdentityPreserved":true},{"label":"bound-revoked-call:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"bound-revoked-construct:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"},{"label":"successful-forwarding:inner-on-outer","success":true,"type":"number","value":7},{"label":"replaced-public-TypeError:inner-on-outer","success":false,"name":"TypeError","message":"illegal operation attempted on a revoked proxy","errorRealm":"inner"}]};
function verifyForwardingOperationRealms(outer, inner, bridge, family, check) {
  function equal(actual, expected, label) {check(actual === expected, label + ': ' + actual + ' !== ' + expected);}
  const rows = collectForwardingOperationRealms(outer, inner, bridge, equal);
  // Native qualification also mixes immutable realm policies in one runtime.
  // Each expected error's intrinsic realm was pinned in both real browsers;
  // select that realm's independent reference message, not the proxy's policy.
  const reference = typeof family === 'string' ? forwardingOperationRealmReferences[family] :
    forwardingOperationRealmReferences.chrome.map((row, i) =>
      forwardingOperationRealmReferences[family[row.errorRealm] || family.outer][i]);
  equal(rows.length, 38, 'forwarding path count');
  for (let i = 0; i < reference.length; i++) {
    const actual = rows[i], expected = reference[i];
    equal(Object.keys(actual).sort().join(','), Object.keys(expected).sort().join(','), actual.label + ' fields');
    for (const key of Object.keys(expected)) equal(actual[key], expected[key], actual.label + ' ' + key);
  }
  return rows.length;
}
