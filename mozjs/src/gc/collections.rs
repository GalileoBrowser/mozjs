use crate::gc::RootedTraceableSet;
use crate::jsapi::{Heap, JSTracer};
use crate::rust::{Handle, Runtime};
use mozjs_sys::jsapi::JS;
use mozjs_sys::jsgc::{GCMethods, Rooted};
use mozjs_sys::jsval::JSVal;
use mozjs_sys::trace::Traceable;
use std::marker::PhantomData;
use std::mem::MaybeUninit;
use std::ops::{Deref, DerefMut};
use std::ptr;

/// A vector of items to be rooted with `RootedVec`.
/// Guaranteed to be empty when not rooted.
#[cfg_attr(feature = "crown", allow(crown::unrooted_must_root))]
#[cfg_attr(
    feature = "crown",
    crown::unrooted_must_root_lint::allow_unrooted_interior
)]
pub struct RootableVec<T: Traceable> {
    root: MaybeUninit<Rooted<Vec<T>>>,
    initialized: bool,
}

impl<T: Traceable> RootableVec<T> {
    /// Create a vector of items of type T that can be rooted later.
    pub fn new_unrooted() -> RootableVec<T> {
        RootableVec {
            root: MaybeUninit::uninit(),
            initialized: false,
        }
    }
}

unsafe impl<T: Traceable> Traceable for RootableVec<T> {
    unsafe fn trace(&self, trc: *mut JSTracer) {
        // The storage contains a live Vec only while its guard is registered.
        if self.initialized {
            self.root.assume_init_ref().data.trace(trc);
        }
    }
}

/// A vector of items rooted for the lifetime 'a.
///
/// Like `rooted!`, this uses the current runtime's native stack roots and must
/// be destroyed in reverse rooting order. Extra embedding roots alone are not
/// sufficient: SpiderMonkey skips them during minor collections, and raw values
/// in a Vec do not have Heap write barriers. The stack root traces the current
/// vector allocation during both minor and major collections.
#[cfg_attr(
    feature = "crown",
    crown::unrooted_must_root_lint::allow_unrooted_interior
)]
pub struct RootedVec<'a, T: Traceable + 'static> {
    root: super::RootedGuard<'a, Vec<T>>,
    initialized: &'a mut bool,
    // Native stack roots must be removed on the registering thread.
    _not_send: PhantomData<*mut ()>,
}

impl From<&RootedVec<'_, JSVal>> for JS::HandleValueArray {
    fn from(vec: &RootedVec<'_, JSVal>) -> JS::HandleValueArray {
        JS::HandleValueArray {
            length_: vec.len(),
            elements_: vec.deref().as_ptr(),
        }
    }
}

impl From<&super::RootedGuard<'_, Vec<JSVal>>> for JS::HandleValueArray {
    fn from(vec: &super::RootedGuard<'_, Vec<JSVal>>) -> JS::HandleValueArray {
        JS::HandleValueArray {
            length_: vec.len(),
            elements_: vec.deref().as_ptr(),
        }
    }
}

impl<'a, T: Traceable + 'static> RootedVec<'a, T> {
    pub fn new(root: &'a mut RootableVec<T>) -> RootedVec<'a, T> {
        let cx = Runtime::get().expect("RootedVec requires a current JS runtime");
        let guard = super::RootedGuard::new(cx.as_ptr(), &mut root.root, Vec::new());
        root.initialized = true;
        RootedVec {
            root: guard,
            initialized: &mut root.initialized,
            _not_send: PhantomData,
        }
    }

    pub fn from_iter<I>(root: &'a mut RootableVec<T>, iter: I) -> Self
    where
        I: Iterator<Item = T>,
    {
        // Register before advancing the iterator, which can itself allocate JS
        // values and collect after yielding earlier elements.
        let mut rooted = Self::new(root);
        rooted.extend(iter);
        rooted
    }
}

impl<'a, T: Traceable + 'static> Drop for RootedVec<'a, T> {
    fn drop(&mut self) {
        self.clear();
        *self.initialized = false;
        // RootedGuard drops the empty Vec and unregisters the native stack root.
    }
}

impl<'a, T: Traceable> Deref for RootedVec<'a, T> {
    type Target = Vec<T>;
    fn deref(&self) -> &Vec<T> {
        &self.root
    }
}

impl<'a, T: Traceable> DerefMut for RootedVec<'a, T> {
    fn deref_mut(&mut self) -> &mut Vec<T> {
        // Preserve the existing Vec API. As with RootedGuard's mutable access,
        // callers must not retain this reference across an operation that GCs.
        unsafe { self.root.as_mut() }
    }
}

#[cfg_attr(
    feature = "crown",
    crown::unrooted_must_root_lint::allow_unrooted_interior
)]
/// Roots any JSTraceable thing
///
/// If you have GC things like *mut JSObject or JSVal, use rooted!.
/// If you know what you're doing, use this.
pub struct RootedTraceableBox<T: Traceable + 'static> {
    ptr: *mut T,
}

impl<T: Traceable + 'static> RootedTraceableBox<T> {
    /// Root a JSTraceable thing for the life of this RootedTraceableBox
    pub fn new(traceable: T) -> RootedTraceableBox<T> {
        Self::from_box(Box::new(traceable))
    }

    /// Consumes a boxed JSTraceable and roots it for the life of this RootedTraceableBox.
    pub fn from_box(boxed_traceable: Box<T>) -> RootedTraceableBox<T> {
        let traceable = Box::into_raw(boxed_traceable);
        unsafe {
            RootedTraceableSet::add(traceable);
        }
        RootedTraceableBox { ptr: traceable }
    }

    /// Returns underlying pointer
    pub unsafe fn ptr(&self) -> *mut T {
        self.ptr
    }

    /// Destroys this root and returns the boxed value.
    /// This value is no longer rooted, but is still safe to stored
    /// in some other rooted or traceable location.
    pub fn into_box(mut self) -> Box<T> {
        self.cleanup()
    }

    fn cleanup(&mut self) -> Box<T> {
        unsafe {
            let ptr = std::mem::replace(&mut self.ptr, ptr::null_mut());
            RootedTraceableSet::remove(ptr);
            Box::from_raw(ptr)
        }
    }
}

impl<T> RootedTraceableBox<Heap<T>>
where
    Heap<T>: Traceable + 'static,
    T: GCMethods + Copy,
{
    pub fn handle(&'_ self) -> Handle<'_, T> {
        unsafe { Handle::from_raw((*self.ptr).handle()) }
    }
}

unsafe impl<T: Traceable + 'static> Traceable for RootedTraceableBox<T> {
    unsafe fn trace(&self, trc: *mut JSTracer) {
        (*self.ptr).trace(trc)
    }
}

impl<T: Traceable> Deref for RootedTraceableBox<T> {
    type Target = T;
    fn deref(&self) -> &T {
        unsafe { &*self.ptr }
    }
}

impl<T: Traceable> DerefMut for RootedTraceableBox<T> {
    fn deref_mut(&mut self) -> &mut T {
        unsafe { &mut *self.ptr }
    }
}

impl<T: Traceable + 'static> Drop for RootedTraceableBox<T> {
    fn drop(&mut self) {
        if !self.ptr.is_null() {
            self.cleanup();
        }
    }
}
