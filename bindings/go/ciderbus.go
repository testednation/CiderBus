// Package ciderbus provides Go cgo bindings to the CiderBus C11 ABI.
package ciderbus

/*
#cgo CFLAGS: -I../../include
#cgo LDFLAGS: -L../../build -lidevice_driver -lstdc++ -lusb-1.0 -lpthread
#include <stdlib.h>
#include "idevice/idevice_driver.h"
*/
import "C"
import (
	"errors"
	"unsafe"
)

type DeviceInfo struct {
	DeviceID  uint32
	VendorID  uint16
	ProductID uint16
	Mode      string
	Serial    string
	UDID      string
	ECID      uint64
	HasECID   bool
}

type Context struct {
	raw *C.idevice_context_t
}

func NewContext() (*Context, error) {
	var raw *C.idevice_context_t
	if rc := C.idevice_context_create(&raw); rc != C.IDEVICE_OK {
		return nil, errors.New(C.GoString(C.idevice_status_str(rc)))
	}
	return &Context{raw: raw}, nil
}

func (c *Context) Close() {
	if c.raw != nil {
		C.idevice_context_destroy(c.raw)
		c.raw = nil
	}
}

func (c *Context) Enumerate() ([]DeviceInfo, error) {
	var list *C.idevice_info_t
	var count C.size_t
	if rc := C.idevice_enumerate(c.raw, &list, &count); rc != C.IDEVICE_OK {
		return nil, errors.New(C.GoString(C.idevice_status_str(rc)))
	}
	if list == nil || count == 0 {
		return nil, nil
	}
	defer C.idevice_free_list(list)

	slice := unsafe.Slice(list, int(count))
	out := make([]DeviceInfo, len(slice))
	for i, d := range slice {
		out[i] = DeviceInfo{
			DeviceID:  uint32(d.device_id),
			VendorID:  uint16(d.vendor_id),
			ProductID: uint16(d.product_id),
			Mode:      C.GoString(C.idevice_mode_str(d.mode)),
			Serial:    C.GoString(&d.serial[0]),
			UDID:      C.GoString(&d.meta.udid[0]),
			ECID:      uint64(d.meta.ecid),
			HasECID:   d.meta.has_ecid != 0,
		}
	}
	return out, nil
}
