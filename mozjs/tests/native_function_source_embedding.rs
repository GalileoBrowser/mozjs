/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use mozjs::rust::RealmOptions;

// The browser tests its constructor formatter in its own workspace. Check
// the embedding options directly here, including their lifetime and defaults.
#[test]
fn formatting_options_are_independent_between_embeddings() {
    let mut first = RealmOptions::default();
    assert!(!first.creationOptions_.compactNativeFunctionSource_);
    first.creationOptions_.compactNativeFunctionSource_ = true;
    let mut second = RealmOptions::default();
    assert!(!second.creationOptions_.compactNativeFunctionSource_);
    second.creationOptions_.v8ErrorStackLimits_ = true;
    assert!(first.creationOptions_.compactNativeFunctionSource_);
    assert!(!first.creationOptions_.v8ErrorStackLimits_);
    drop(first);
    assert!(!second.creationOptions_.compactNativeFunctionSource_);
    assert!(second.creationOptions_.v8ErrorStackLimits_);
}
