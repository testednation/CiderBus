//! Rust FFI & safe wrapper for the CiderBus C11 ABI (`idevice_driver.h`).

use std::ffi::{CStr, CString};
use std::os::raw::{c_char, c_int, c_void};
use std::ptr;

#[repr(C)]
#[derive(Debug, Clone)]
pub struct IdeviceSerialMeta {
    pub cpid: u16,
    pub cprv: u8,
    pub cpfm: u8,
    pub scep: u8,
    pub bdid: u8,
    pub ecid: u64,
    pub ibfl: u8,
    pub has_cpid: c_int,
    pub has_ecid: c_int,
    pub srtg: [c_char; 64],
    pub srnm: [c_char; 64],
    pub nonc: [c_char; 128],
    pub udid: [c_char; 64],
}

#[repr(C)]
#[derive(Debug, Clone)]
pub struct IdeviceInfo {
    pub device_id: u32,
    pub vendor_id: u16,
    pub product_id: u16,
    pub bcd_device: u16,
    pub bus_number: u8,
    pub device_address: u8,
    pub mode: c_int,
    pub serial: [c_char; 256],
    pub meta: IdeviceSerialMeta,
}

#[link(name = "idevice_driver")]
extern "C" {
    pub fn idevice_status_str(status: c_int) -> *const c_char;
    pub fn idevice_mode_str(mode: c_int) -> *const c_char;
    pub fn idevice_parse_serial_string(serial: *const c_char, out_meta: *mut IdeviceSerialMeta) -> c_int;
    pub fn idevice_context_create(out_ctx: *mut *mut c_void) -> c_int;
    pub fn idevice_context_destroy(ctx: *mut c_void);
    pub fn idevice_enumerate(ctx: *mut c_void, out_list: *mut *mut IdeviceInfo, out_count: *mut usize) -> c_int;
    pub fn idevice_free_list(list: *mut IdeviceInfo);
}

pub struct Context {
    raw: *mut c_void,
}

impl Context {
    pub fn new() -> Result<Self, i32> {
        let mut raw: *mut c_void = ptr::null_mut();
        let rc = unsafe { idevice_context_create(&mut raw) };
        if rc != 0 || raw.is_null() {
            return Err(rc);
        }
        Ok(Self { raw })
    }

    pub fn enumerate(&self) -> Result<Vec<IdeviceInfo>, i32> {
        let mut list: *mut IdeviceInfo = ptr::null_mut();
        let mut count: usize = 0;
        let rc = unsafe { idevice_enumerate(self.raw, &mut list, &mut count) };
        if rc != 0 {
            return Err(rc);
        }
        let mut out = Vec::with_capacity(count);
        if !list.is_null() && count > 0 {
            let slice = unsafe { std::slice::from_raw_parts(list, count) };
            out.extend_from_slice(slice);
            unsafe { idevice_free_list(list) };
        }
        Ok(out)
    }

    pub fn parse_serial(serial: &str) -> Result<IdeviceSerialMeta, i32> {
        let cstr = CString::new(serial).map_err(|_| -1)?;
        let mut meta = unsafe { std::mem::zeroed::<IdeviceSerialMeta>() };
        let rc = unsafe { idevice_parse_serial_string(cstr.as_ptr(), &mut meta) };
        if rc != 0 { Err(rc) } else { Ok(meta) }
    }

    pub fn status_message(code: i32) -> String {
        unsafe { CStr::from_ptr(idevice_status_str(code)) }
            .to_string_lossy()
            .into_owned()
    }
}

impl Drop for Context {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { idevice_context_destroy(self.raw) };
            self.raw = ptr::null_mut();
        }
    }
}
