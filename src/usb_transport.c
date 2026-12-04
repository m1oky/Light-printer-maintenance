#define WIN32_LEAN_AND_MEAN
#include "usb_transport.h"

#include <windows.h>
#include <setupapi.h>
#include <winioctl.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* {28d78fad-5a12-11d1-ae5b-0000f803a8c2} - GUID_DEVINTERFACE_USBPRINT */
static const GUID kGuidDevInterfaceUsbPrint = {
    0x28d78fadUL, 0x5a12U, 0x11d1U,
    { 0xae, 0x5b, 0x00, 0x00, 0xf8, 0x03, 0xa8, 0xc2 }
};

#ifndef IOCTL_USBPRINT_GET_LPT_STATUS
#define IOCTL_USBPRINT_GET_LPT_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 12, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

#ifndef IOCTL_USBPRINT_GET_1284_ID
#define IOCTL_USBPRINT_GET_1284_ID \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 13, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

struct usb_device {
    HANDLE handle;
    DWORD last_error;
    char device_path[USB_MAX_PATH_LEN];
};

static const char* find_substr_icase(const char* haystack, const char* needle) {
    if (!haystack || !needle || *needle == '\0') {
        return NULL;
    }
    size_t needle_len = strlen(needle);
    for (const char* p = haystack; *p != '\0'; ++p) {
        size_t i = 0;
        while (i < needle_len && p[i] != '\0' &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == needle_len) {
            return p;
        }
    }
    return NULL;
}

static bool parse_hex_u16_after(const char* str, const char* prefix, uint16_t* out_val) {
    const char* pos = find_substr_icase(str, prefix);
    if (!pos) {
        return false;
    }
    pos += strlen(prefix);

    uint32_t value = 0;
    size_t digits = 0;
    while (digits < 4 && isxdigit((unsigned char)pos[digits])) {
        char c = (char)tolower((unsigned char)pos[digits]);
        uint32_t nibble = (c >= '0' && c <= '9')
                              ? (uint32_t)(c - '0')
                              : (uint32_t)(c - 'a' + 10);
        value = (value << 4) | nibble;
        ++digits;
    }
    if (digits != 4) {
        return false;
    }
    *out_val = (uint16_t)value;
    return true;
}

static void extract_model_from_1284(const char* id1284, char* out_model, size_t out_size) {
    if (!out_model || out_size == 0) {
        return;
    }
    out_model[0] = '\0';
    if (!id1284 || id1284[0] == '\0') {
        return;
    }

    const char* start = find_substr_icase(id1284, "MDL:");
    if (start) {
        start += 4;
    } else {
        start = find_substr_icase(id1284, "DES:");
        if (start) {
            start += 4;
        }
    }

    if (!start) {
        return;
    }

    size_t i = 0;
    while (start[i] != '\0' && start[i] != ';' && i + 1 < out_size) {
        out_model[i] = start[i];
        ++i;
    }
    out_model[i] = '\0';
}

static usb_status_t usb_ioctl_sync(
    usb_device_t* dev,
    DWORD ioctl_code,
    void* out_buf,
    DWORD out_size,
    DWORD* out_bytes,
    uint32_t timeout_ms
) {
    if (!dev || dev->handle == INVALID_HANDLE_VALUE) {
        return USB_ERR_NOT_OPEN;
    }

    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) {
        dev->last_error = GetLastError();
        return USB_ERR_IO_FAILED;
    }

    DWORD bytes_returned = 0;
    BOOL ok = DeviceIoControl(
        dev->handle,
        ioctl_code,
        NULL,
        0,
        out_buf,
        out_size,
        &bytes_returned,
        &ov
    );

    usb_status_t status = USB_OK;
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            DWORD wait_res = WaitForSingleObject(ov.hEvent, timeout_ms);
            if (wait_res == WAIT_OBJECT_0) {
                if (!GetOverlappedResult(dev->handle, &ov, &bytes_returned, FALSE)) {
                    dev->last_error = GetLastError();
                    status = USB_ERR_IO_FAILED;
                }
            } else if (wait_res == WAIT_TIMEOUT) {
                CancelIoEx(dev->handle, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(dev->handle, &ov, &ignored, TRUE);
                dev->last_error = ERROR_TIMEOUT;
                status = USB_ERR_TIMEOUT;
            } else {
                CancelIoEx(dev->handle, &ov);
                dev->last_error = GetLastError();
                status = USB_ERR_IO_FAILED;
            }
        } else {
            dev->last_error = err;
            status = USB_ERR_IO_FAILED;
        }
    }

    CloseHandle(ov.hEvent);
    if (out_bytes) {
        *out_bytes = bytes_returned;
    }
    return status;
}

usb_status_t usb_open(const char* device_path, usb_device_t** out_dev) {
    if (!device_path || device_path[0] == '\0' || !out_dev) {
        return USB_ERR_INVALID_ARG;
    }
    *out_dev = NULL;

    HANDLE h = CreateFileA(
        device_path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
        NULL
    );

    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            return USB_ERR_ACCESS_DENIED;
        }
        return USB_ERR_OPEN_FAILED;
    }

    usb_device_t* dev = (usb_device_t*)calloc(1, sizeof(usb_device_t));
    if (!dev) {
        CloseHandle(h);
        return USB_ERR_OUT_OF_MEMORY;
    }

    dev->handle = h;
    dev->last_error = ERROR_SUCCESS;
    strncpy(dev->device_path, device_path, USB_MAX_PATH_LEN - 1);
    dev->device_path[USB_MAX_PATH_LEN - 1] = '\0';

    *out_dev = dev;
    return USB_OK;
}

void usb_close(usb_device_t* dev) {
    if (!dev) {
        return;
    }
    if (dev->handle != INVALID_HANDLE_VALUE && dev->handle != NULL) {
        CancelIo(dev->handle);
        CloseHandle(dev->handle);
        dev->handle = INVALID_HANDLE_VALUE;
    }
    free(dev);
}

bool usb_is_open(const usb_device_t* dev) {
    return (dev != NULL && dev->handle != INVALID_HANDLE_VALUE && dev->handle != NULL);
}

usb_status_t usb_get_ieee1284_id(usb_device_t* dev, char* out_buf, size_t buf_size) {
    if (!usb_is_open(dev)) {
        return USB_ERR_NOT_OPEN;
    }
    if (!out_buf || buf_size < 2) {
        return USB_ERR_INVALID_ARG;
    }

    uint8_t raw[1024];
    memset(raw, 0, sizeof(raw));
    DWORD bytes_returned = 0;

    usb_status_t st = usb_ioctl_sync(
        dev,
        IOCTL_USBPRINT_GET_1284_ID,
        raw,
        (DWORD)(sizeof(raw) - 1),
        &bytes_returned,
        1500
    );
    if (st != USB_OK) {
        out_buf[0] = '\0';
        return st;
    }

    if (bytes_returned == 0) {
        out_buf[0] = '\0';
        return USB_ERR_IO_FAILED;
    }

    size_t offset = 0;
    size_t copy_len = (size_t)bytes_returned;
    if (bytes_returned >= 2) {
        uint16_t be_len = (uint16_t)(((uint16_t)raw[0] << 8) | raw[1]);
        if (be_len >= 2 && be_len <= bytes_returned + 2) {
            offset = 2;
            copy_len = (size_t)bytes_returned - 2;
        }
    }

    if (copy_len >= buf_size) {
        copy_len = buf_size - 1;
    }

    size_t dst_idx = 0;
    for (size_t i = 0; i < copy_len; ++i) {
        uint8_t ch = raw[offset + i];
        if (ch == '\0') {
            break;
        }
        if (ch >= 0x20 && ch <= 0x7E) {
            out_buf[dst_idx++] = (char)ch;
        }
    }
    out_buf[dst_idx] = '\0';
    return USB_OK;
}

usb_status_t usb_get_lpt_status(usb_device_t* dev, uint8_t* out_status) {
    if (!usb_is_open(dev)) {
        return USB_ERR_NOT_OPEN;
    }
    if (!out_status) {
        return USB_ERR_INVALID_ARG;
    }

    uint8_t status_byte = 0;
    DWORD bytes_returned = 0;
    usb_status_t st = usb_ioctl_sync(
        dev,
        IOCTL_USBPRINT_GET_LPT_STATUS,
        &status_byte,
        sizeof(status_byte),
        &bytes_returned,
        1000
    );
    if (st != USB_OK) {
        return st;
    }
    *out_status = status_byte;
    return USB_OK;
}

usb_status_t usb_enumerate_printers(
    uint16_t target_vid,
    usb_device_info_t* out_list,
    size_t max_count,
    size_t* out_count
) {
    if (!out_count || (max_count > 0 && !out_list)) {
        return USB_ERR_INVALID_ARG;
    }
    *out_count = 0;

    HDEVINFO dev_info = SetupDiGetClassDevsA(
        &kGuidDevInterfaceUsbPrint,
        NULL,
        NULL,
        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE
    );
    if (dev_info == INVALID_HANDLE_VALUE) {
        return USB_ERR_NOT_FOUND;
    }

    SP_DEVICE_INTERFACE_DATA iface_data;
    memset(&iface_data, 0, sizeof(iface_data));
    iface_data.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    size_t found = 0;
    for (DWORD idx = 0;
         SetupDiEnumDeviceInterfaces(dev_info, NULL, &kGuidDevInterfaceUsbPrint, idx, &iface_data);
         ++idx) {
        DWORD required_size = 0;
        SetupDiGetDeviceInterfaceDetailA(dev_info, &iface_data, NULL, 0, &required_size, NULL);
        if (required_size == 0) {
            continue;
        }

        PSP_DEVICE_INTERFACE_DETAIL_DATA_A detail =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(required_size);
        if (!detail) {
            SetupDiDestroyDeviceInfoList(dev_info);
            return USB_ERR_OUT_OF_MEMORY;
        }
        memset(detail, 0, required_size);
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);

        if (SetupDiGetDeviceInterfaceDetailA(
                dev_info, &iface_data, detail, required_size, NULL, NULL)) {
            uint16_t vid = 0;
            uint16_t pid = 0;
            parse_hex_u16_after(detail->DevicePath, "vid_", &vid);
            parse_hex_u16_after(detail->DevicePath, "pid_", &pid);

            if (target_vid == 0 || vid == target_vid) {
                if (found < max_count) {
                    usb_device_info_t* item = &out_list[found];
                    memset(item, 0, sizeof(*item));
                    item->vid = vid;
                    item->pid = pid;
                    strncpy(item->device_path, detail->DevicePath, USB_MAX_PATH_LEN - 1);

                    usb_device_t* probe = NULL;
                    if (usb_open(item->device_path, &probe) == USB_OK) {
                        if (usb_get_ieee1284_id(probe, item->ieee1284_id, USB_MAX_ID_LEN) == USB_OK) {
                            extract_model_from_1284(
                                item->ieee1284_id,
                                item->model_name,
                                USB_MAX_MODEL_LEN
                            );
                        }
                        usb_close(probe);
                    }

                    if (item->model_name[0] == '\0') {
                        snprintf(
                            item->model_name,
                            USB_MAX_MODEL_LEN,
                            "USB Printer (VID_%04X&PID_%04X)",
                            (unsigned)vid,
                            (unsigned)pid
                        );
                    }

                    if (find_substr_icase(item->ieee1284_id, "L4150") != NULL ||
                        find_substr_icase(item->model_name, "L4150") != NULL) {
                        item->is_l4150_match = true;
                    }
                    if (find_substr_icase(item->ieee1284_id, ",D4") != NULL ||
                        find_substr_icase(item->ieee1284_id, "D4PX") != NULL) {
                        item->supports_d4 = true;
                    }
                }
                ++found;
            }
        }
        free(detail);
    }

    SetupDiDestroyDeviceInfoList(dev_info);
    *out_count = found;

    if (found == 0) {
        return USB_ERR_NOT_FOUND;
    }
    if (found > max_count) {
        return USB_ERR_BUFFER_TOO_SMALL;
    }
    return USB_OK;
}

usb_status_t usb_find_epson_l4150(usb_device_info_t* out_info) {
    if (!out_info) {
        return USB_ERR_INVALID_ARG;
    }

    usb_device_info_t devices[USB_MAX_DEVICES];
    size_t count = 0;
    usb_status_t st = usb_enumerate_printers(USB_EPSON_VID, devices, USB_MAX_DEVICES, &count);
    if (st != USB_OK && st != USB_ERR_BUFFER_TOO_SMALL) {
        return st;
    }
    if (count == 0) {
        return USB_ERR_NOT_FOUND;
    }

    size_t limit = (count < USB_MAX_DEVICES) ? count : USB_MAX_DEVICES;
    for (size_t i = 0; i < limit; ++i) {
        if (devices[i].is_l4150_match) {
            *out_info = devices[i];
            return USB_OK;
        }
    }

    *out_info = devices[0];
    return USB_OK;
}

usb_status_t usb_write_raw(
    usb_device_t* dev,
    const uint8_t* data,
    size_t length,
    size_t* out_written,
    uint32_t timeout_ms
) {
    if (out_written) {
        *out_written = 0;
    }
    if (!usb_is_open(dev)) {
        return USB_ERR_NOT_OPEN;
    }
    if (!data || length == 0) {
        return USB_ERR_INVALID_ARG;
    }

    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) {
        dev->last_error = GetLastError();
        return USB_ERR_IO_FAILED;
    }

    DWORD written = 0;
    BOOL ok = WriteFile(dev->handle, data, (DWORD)length, &written, &ov);
    usb_status_t status = USB_OK;

    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            DWORD wait_res = WaitForSingleObject(ov.hEvent, timeout_ms);
            if (wait_res == WAIT_OBJECT_0) {
                if (!GetOverlappedResult(dev->handle, &ov, &written, FALSE)) {
                    dev->last_error = GetLastError();
                    status = USB_ERR_IO_FAILED;
                }
            } else if (wait_res == WAIT_TIMEOUT) {
                CancelIoEx(dev->handle, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(dev->handle, &ov, &ignored, TRUE);
                dev->last_error = ERROR_TIMEOUT;
                status = USB_ERR_TIMEOUT;
            } else {
                CancelIoEx(dev->handle, &ov);
                dev->last_error = GetLastError();
                status = USB_ERR_IO_FAILED;
            }
        } else {
            dev->last_error = err;
            status = USB_ERR_IO_FAILED;
        }
    }

    CloseHandle(ov.hEvent);
    if (out_written) {
        *out_written = (size_t)written;
    }
    return status;
}

usb_status_t usb_read_raw(
    usb_device_t* dev,
    uint8_t* buffer,
    size_t buffer_size,
    size_t* out_read,
    uint32_t timeout_ms
) {
    if (out_read) {
        *out_read = 0;
    }
    if (!usb_is_open(dev)) {
        return USB_ERR_NOT_OPEN;
    }
    if (!buffer || buffer_size == 0) {
        return USB_ERR_INVALID_ARG;
    }

    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) {
        dev->last_error = GetLastError();
        return USB_ERR_IO_FAILED;
    }

    DWORD bytes_read = 0;
    BOOL ok = ReadFile(dev->handle, buffer, (DWORD)buffer_size, &bytes_read, &ov);
    usb_status_t status = USB_OK;

    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            DWORD wait_res = WaitForSingleObject(ov.hEvent, timeout_ms);
            if (wait_res == WAIT_OBJECT_0) {
                if (!GetOverlappedResult(dev->handle, &ov, &bytes_read, FALSE)) {
                    dev->last_error = GetLastError();
                    status = USB_ERR_IO_FAILED;
                }
            } else if (wait_res == WAIT_TIMEOUT) {
                CancelIoEx(dev->handle, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(dev->handle, &ov, &ignored, TRUE);
                dev->last_error = ERROR_TIMEOUT;
                status = USB_ERR_TIMEOUT;
            } else {
                CancelIoEx(dev->handle, &ov);
                dev->last_error = GetLastError();
                status = USB_ERR_IO_FAILED;
            }
        } else {
            dev->last_error = err;
            status = USB_ERR_IO_FAILED;
        }
    }

    CloseHandle(ov.hEvent);
    if (out_read) {
        *out_read = (size_t)bytes_read;
    }
    return status;
}

usb_status_t usb_drain_input(usb_device_t* dev, uint32_t drain_timeout_ms) {
    if (!usb_is_open(dev)) {
        return USB_ERR_NOT_OPEN;
    }

    uint8_t discard[512];
    for (int iter = 0; iter < 8; ++iter) {
        size_t got = 0;
        usb_status_t st = usb_read_raw(dev, discard, sizeof(discard), &got, drain_timeout_ms);
        if (st == USB_ERR_TIMEOUT || got == 0) {
            return USB_OK;
        }
        if (st != USB_OK) {
            return st;
        }
    }
    return USB_OK;
}

uint32_t usb_get_last_win32_error(const usb_device_t* dev) {
    if (!dev) {
        return 0;
    }
    return (uint32_t)dev->last_error;
}

const char* usb_status_to_string(usb_status_t status) {
    switch (status) {
        case USB_OK:                   return "OK";
        case USB_ERR_INVALID_ARG:      return "Invalid argument";
        case USB_ERR_NOT_FOUND:        return "USB printer not found";
        case USB_ERR_OPEN_FAILED:      return "Failed to open USB device handle";
        case USB_ERR_ACCESS_DENIED:    return "Access denied (stop spooler jobs or run as Administrator)";
        case USB_ERR_IO_FAILED:        return "USB I/O transfer failed";
        case USB_ERR_TIMEOUT:          return "USB I/O timed out";
        case USB_ERR_BUFFER_TOO_SMALL: return "Output buffer too small";
        case USB_ERR_NOT_OPEN:         return "USB device is not open";
        case USB_ERR_OUT_OF_MEMORY:    return "Out of memory";
        default:                       return "Unknown USB error";
    }
}