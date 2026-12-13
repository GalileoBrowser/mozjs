/* MPL-2.0: Independent reference-pinned proxy invariant realm contracts. */
function verifyProxyInvariantRealms(outer, inner, check) {
  const rows = [];
  for (const [direction, caller, owner] of [['outer-on-inner', outer, inner], ['inner-on-outer', inner, outer]]) {
    for (const [name, setup, handler, action] of [
      ['get-readonly', r => r.Object.defineProperty(new r.Object(), 'field', {value: 7}), {get() {return 9;}}, (r,p) => r.Reflect.get(p,'field')],
      ['set-readonly', r => r.Object.defineProperty(new r.Object(), 'field', {value: 7}), {set() {return true;}}, (r,p) => r.Reflect.set(p,'field',9)],
      ['has-nonconfigurable', r => r.Object.defineProperty(new r.Object(), 'field', {value: 7}), {has() {return false;}}, (r,p) => r.Reflect.has(p,'field')],
      ['delete-nonconfigurable', r => r.Object.defineProperty(new r.Object(), 'field', {value: 7}), {deleteProperty() {return true;}}, (r,p) => r.Reflect.deleteProperty(p,'field')],
      ['ownKeys-missing', r => r.Object.defineProperty(new r.Object(), 'field', {value: 7}), {ownKeys() {return [];}}, (r,p) => r.Reflect.ownKeys(p)],
      ['descriptor-invalid', r => new r.Object(), {getOwnPropertyDescriptor() {return 7;}}, (r,p) => r.Object.getOwnPropertyDescriptor(p,'field')],
      ['prototype-invalid', r => new r.Object(), {getPrototypeOf() {return 7;}}, (r,p) => r.Object.getPrototypeOf(p)],
      ['extensibility-inconsistent', r => new r.Object(), {isExtensible() {return false;}}, (r,p) => r.Object.isExtensible(p)],
    ]) {
      const proxy = new owner.Proxy(setup(owner), handler);
      try {
        action(caller, proxy);
        rows.push({label: name + ':' + direction, success: true});
      } catch (error) {
        const proto = Object.getPrototypeOf(error);
        rows.push({label: name + ':' + direction, success: false, name: error.name, message: error.message,
          errorRealm: proto === outer.TypeError.prototype ? 'outer' : proto === inner.TypeError.prototype ? 'inner' : 'other'});
      }
    }
  }

 const expectedRows = [{"label":"get-readonly:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"set-readonly:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"has-nonconfigurable:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"delete-nonconfigurable:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"ownKeys-missing:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"descriptor-invalid:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"prototype-invalid:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"extensibility-inconsistent:outer-on-inner","success":false,"name":"TypeError","errorRealm":"outer"},{"label":"get-readonly:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"set-readonly:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"has-nonconfigurable:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"delete-nonconfigurable:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"ownKeys-missing:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"descriptor-invalid:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"prototype-invalid:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"},{"label":"extensibility-inconsistent:inner-on-outer","success":false,"name":"TypeError","errorRealm":"inner"}];
 for (let i = 0; i < expectedRows.length; i++) {
   const actual = rows[i], expected = expectedRows[i];
   for (const key of Object.keys(expected)) check(actual[key] === expected[key], actual.label + ' ' + key);
 }
 return rows.length;
}
