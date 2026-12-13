/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

extern crate mozjs as js;

// Exercise the production embedding policy, not a copied helper implementation.
#[path = "../../../components/script_bindings/native_function_source.rs"]
mod native_function_source;
