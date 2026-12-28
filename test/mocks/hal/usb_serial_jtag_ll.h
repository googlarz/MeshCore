#pragma once

// Implemented by the test's model of the ESP32 USB Serial/JTAG TX FIFO
int usb_serial_jtag_ll_txfifo_writable();
void usb_serial_jtag_ll_txfifo_flush();
