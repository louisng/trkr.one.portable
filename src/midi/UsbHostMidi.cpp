#include "UsbHostMidi.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <string.h>
#include <usb/usb_host.h>

namespace usbhost {

static bool started = false;
static QueueHandle_t inbox = nullptr;
static usb_host_client_handle_t client = nullptr;

// the one MIDI device we read
static usb_device_handle_t dev = nullptr;
static uint8_t ifNum = 0;
static usb_transfer_t* xfer = nullptr;
static volatile bool inFlight = false;
static volatile bool gone = false;
static volatile bool isOpen = false;
static char name[40] = "";
static uint8_t pendingAddr = 0;   // a new device to look at (set in the event callback)

static void closeDevice() {
  if (!dev) return;
  if (xfer && !inFlight) { usb_host_transfer_free(xfer); xfer = nullptr; }
  if (xfer) return;   // still in flight: finish when its callback comes back
  usb_host_interface_release(client, dev, ifNum);
  usb_host_device_close(client, dev);
  dev = nullptr;
  isOpen = false;
  gone = false;
  name[0] = 0;
}

static void inDone(usb_transfer_t* t) {
  inFlight = false;
  if (t->status == USB_TRANSFER_STATUS_COMPLETED && t->actual_num_bytes > 0) {
    usbmidi::parse(t->data_buffer, t->actual_num_bytes, [](const usbmidi::Msg& m) {
      xQueueSend(inbox, &m, 0);   // drop if the app is behind
    });
  }
  if (gone || t->status == USB_TRANSFER_STATUS_NO_DEVICE || t->status == USB_TRANSFER_STATUS_CANCELED) {
    gone = true;
    closeDevice();
    return;
  }
  if (usb_host_transfer_submit(t) == ESP_OK) inFlight = true;
}

static void copyName(const usb_str_desc_t* s) {
  name[0] = 0;
  if (!s) return;
  int n = (s->bLength - 2) / 2, j = 0;
  for (int i = 0; i < n && j < (int)sizeof(name) - 1; i++) {
    const uint16_t c = s->wData[i];
    name[j++] = c < 128 ? (char)c : '?';
  }
  name[j] = 0;
}

// Look for a MIDI streaming interface (audio class 1, subclass 3) and its IN endpoint.
static void tryOpen(uint8_t addr) {
  if (dev) return;   // one controller at a time
  usb_device_handle_t d;
  if (usb_host_device_open(client, addr, &d) != ESP_OK) return;
  const usb_config_desc_t* cfg = nullptr;
  if (usb_host_get_active_config_descriptor(d, &cfg) != ESP_OK || !cfg) { usb_host_device_close(client, d); return; }
  const uint8_t* p = (const uint8_t*)cfg;
  const int total = cfg->wTotalLength;
  int midiIf = -1, ep = -1, mps = 64;
  for (int i = 0; i + 2 <= total && p[i] >= 2;) {
    const uint8_t len = p[i], type = p[i + 1];
    if (type == USB_B_DESCRIPTOR_TYPE_INTERFACE && i + 9 <= total) {
      const uint8_t num = p[i + 2], alt = p[i + 3], cls = p[i + 5], sub = p[i + 6];
      if (midiIf >= 0 && ep >= 0) break;
      midiIf = (cls == 0x01 && sub == 0x03 && alt == 0) ? num : -1;
      ep = -1;
    } else if (type == USB_B_DESCRIPTOR_TYPE_ENDPOINT && midiIf >= 0 && ep < 0 && i + 7 <= total) {
      const uint8_t addrEp = p[i + 2], attr = p[i + 3] & 3;
      if ((addrEp & 0x80) && (attr == 2 || attr == 3)) {   // bulk or interrupt IN
        ep = addrEp;
        mps = p[i + 4] | (p[i + 5] << 8);
      }
    }
    i += len;
  }
  if (midiIf < 0 || ep < 0 || usb_host_interface_claim(client, d, (uint8_t)midiIf, 0) != ESP_OK) {
    usb_host_device_close(client, d);   // not a MIDI device (a hub, a keyboard ...)
    return;
  }
  if (mps <= 0 || mps > 512) mps = 64;
  if (usb_host_transfer_alloc(mps, 0, &xfer) != ESP_OK) {
    usb_host_interface_release(client, d, (uint8_t)midiIf);
    usb_host_device_close(client, d);
    return;
  }
  dev = d;
  ifNum = (uint8_t)midiIf;
  usb_device_info_t info;
  if (usb_host_device_info(d, &info) == ESP_OK) copyName(info.str_desc_product);
  if (!name[0]) strcpy(name, "USB MIDI");
  xfer->device_handle = d;
  xfer->bEndpointAddress = (uint8_t)ep;
  xfer->callback = inDone;
  xfer->context = nullptr;
  xfer->num_bytes = mps;
  gone = false;
  isOpen = true;
  if (usb_host_transfer_submit(xfer) == ESP_OK) inFlight = true;
}

static void onEvent(const usb_host_client_event_msg_t* msg, void*) {
  if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
    pendingAddr = msg->new_dev.address;
  } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
    if (dev && msg->dev_gone.dev_hdl == dev) {
      gone = true;
      closeDevice();
    }
  }
}

static void libTask(void*) {
  for (;;) {
    uint32_t flags = 0;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
    if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
  }
}

static void clientTask(void*) {
  usb_host_client_config_t cc = {};
  cc.is_synchronous = false;
  cc.max_num_event_msg = 5;
  cc.async.client_event_callback = onEvent;
  cc.async.callback_arg = nullptr;
  if (usb_host_client_register(&cc, &client) != ESP_OK) { vTaskDelete(nullptr); return; }
  for (;;) {
    usb_host_client_handle_events(client, pdMS_TO_TICKS(50));
    if (pendingAddr) {
      const uint8_t a = pendingAddr;
      pendingAddr = 0;
      tryOpen(a);
    }
    if (gone) closeDevice();   // a transfer that was still out has come back
  }
}

bool begin() {
  if (started) return true;
  usb_host_config_t hc = {};
  hc.skip_phy_setup = false;
  hc.root_port_unpowered = false;
  hc.intr_flags = ESP_INTR_FLAG_LEVEL1;
  if (usb_host_install(&hc) != ESP_OK) return false;
  inbox = xQueueCreate(64, sizeof(usbmidi::Msg));
  xTaskCreatePinnedToCore(libTask, "usbhost", 4096, nullptr, 4, nullptr, 0);
  xTaskCreatePinnedToCore(clientTask, "usbmidi", 4096, nullptr, 4, nullptr, 0);
  started = true;
  return true;
}

bool running() { return started; }
bool connected() { return isOpen; }
const char* deviceName() { return name; }
bool read(usbmidi::Msg* out) { return inbox && xQueueReceive(inbox, out, 0) == pdTRUE; }

}  // namespace usbhost
