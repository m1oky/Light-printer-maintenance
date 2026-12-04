#ifndef LIGHT_PRINTER_MAINTENANCE_USB_TRANSPORT_H
#define LIGHT_PRINTER_MAINTENANCE_USB_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USB_EPSON_VID        0x04B8u
#define USB_MAX_PATH_LEN     512u
#define USB_MAX_ID_LEN       512u
#define USB_MAX_MODEL_LEN    128u
#define USB_MAX_DEVICES      16u

typedef enum usb_status {
    USB_OK = 0,
    USB_ERR_INVALID_ARG = -1,
    USB_ERR_NOT_FOUND = -2,
    USB_ERR_OPEN_FAILED = -3,
    USB_ERR_ACCESS_DENIED = -4,
    USB_ERR_IO_FAILED = -5,
    USB_ERR_TIMEOUT = -6,
    USB_ERR_BUFFER_TOO_SMALL = -7,
    USB_ERR_NOT_OPEN = -8,
    USB_ERR_OUT_OF_MEMORY = -9
} usb_status_t;

typedef struct usb_device_info {
    uint16_t vid;
    uint16_t pid;
    char device_path[USB_MAX_PATH_LEN];
    char ieee1284_id[USB_MAX_ID_LEN];
    char model_name[USB_MAX_MODEL_LEN];
    bool is_l4150_match;
    bool supports_d4;
} usb_device_info_t;

/* Opaque handle for an opened USB printer interface (usbprint.sys). */
typedef struct usb_device usb_device_t;

usb_status_t usb_enumerate_printers(
    uint16_t target_vid,
    usb_device_info_t* out_list,
    size_t max_count,
    size_t* out_count
);

usb_status_t usb_find_epson_l4150(usb_device_info_t* out_info);

usb_status_t usb_open(const char* device_path, usb_device_t** out_dev);
void usb_close(usb_device_t* dev);
bool usb_is_open(const usb_device_t* dev);

usb_status_t usb_write_raw(
    usb_device_t* dev,
    const uint8_t* data,
    size_t length,
    size_t* out_written,
    uint32_t timeout_ms
);

usb_status_t usb_read_raw(
    usb_device_t* dev,
    uint8_t* buffer,
    size_t buffer_size,
    size_t* out_read,
    uint32_t timeout_ms
);

usb_status_t usb_drain_input(usb_device_t* dev, uint32_t drain_timeout_ms);

usb_status_t usb_get_ieee1284_id(
    usb_device_t* dev,
    char* out_buf,
    size_t buf_size
);

usb_status_t usb_get_lpt_status(usb_device_t* dev, uint8_t* out_status);

uint32_t usb_get_last_win32_error(const usb_device_t* dev);
const char* usb_status_to_string(usb_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* LIGHT_PRINTER_MAINTENANCE_USB_TRANSPORT_H */