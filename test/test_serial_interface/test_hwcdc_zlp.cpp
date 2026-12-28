#include <gtest/gtest.h>
#include <Arduino.h>
#include <algorithm>
#include <random>
#include <string>

#define ARDUINO_USB_MODE        1
#define ARDUINO_USB_CDC_ON_BOOT 1

// A model, not the real driver: HWCDC's TX ring, the 64 byte hardware FIFO, the TX interrupt
// (ESP32 Arduino core 2.0.17, cores/esp32/HWCDC.cpp) and a host that only hands data to the
// application when it gets a short or zero length packet.
struct HwCdcModel : public Stream {
  static constexpr size_t RING = 256, PACKET = 64;
  std::string ring, fifo, held, received;
  size_t tail = 0;                     // read position: one read stops at the end of the ring
  bool fifo_busy = false;              // packet committed, waiting for the host to take it
  bool irq_raw = true, irq_on = false;
  std::mt19937* rng = nullptr;         // null: interrupt and host react at once
  bool reading = true;
  bool irq_during_check = false;       // the interrupt fires while loop() is checking

  int availableForWrite() override {
    if (irq_during_check) interrupt();
    return RING - ring.size();
  }

  size_t write(const uint8_t* buf, size_t size) override {
    for (size_t i = 0; i < size; ) {
      size_t n = std::min(size - i, RING - ring.size());
      if (n == 0) { interrupt(); hostPoll(); continue; }
      ring.append((const char*)buf + i, n);
      i += n;
      flushFifo();
      irq_on = true;
      run();
    }
    return size;
  }

  void flushFifo() { fifo_busy = true; }   // with an empty FIFO this is a zero length packet

  void interrupt() {
    if (!irq_on || !irq_raw) return;
    irq_raw = false;
    if (fifo_busy) return;
    if (ring.empty()) { irq_on = false; irq_raw = true; return; }   // no zero length packet here
    fifo = ring.substr(0, std::min(PACKET, RING - tail));
    ring.erase(0, fifo.size());
    tail = (tail + fifo.size()) % RING;
    fifo_busy = true;                      // a full FIFO is sent by the hardware itself
  }

  void hostPoll() {
    if (!fifo_busy || !reading) return;
    held += fifo;
    if (fifo.size() < PACKET) { received += held; held.clear(); }
    fifo.clear();
    fifo_busy = false;
    irq_raw = true;
  }

  void run() {
    if (!rng) {
      for (int i = 0; i < 16; i++) { interrupt(); hostPoll(); }
      return;
    }
    for (int i = (*rng)() % 4; i > 0; i--) {
      if ((*rng)() & 1) interrupt(); else hostPoll();
    }
  }
};

static HwCdcModel Serial;
static int zlp_flushes;

int usb_serial_jtag_ll_txfifo_writable() { return !Serial.fifo_busy; }
void usb_serial_jtag_ll_txfifo_flush() { zlp_flushes++; Serial.flushFifo(); }

#include "helpers/ArduinoSerialInterface.cpp"

static std::string sendFrame(BaseSerialInterface& iface, size_t len) {
  uint8_t payload[MAX_FRAME_SIZE];
  memset(payload, 'x', len);
  iface.writeFrame(payload, len);
  return std::string{'>', (char)len, '\0'} + std::string(len, 'x');
}

static void idle(BaseSerialInterface& iface) {
  for (int i = 0; i < 50; i++) { Serial.interrupt(); Serial.hostPoll(); iface.loop(); }
  for (int i = 0; i < 4; i++) { Serial.interrupt(); Serial.hostPoll(); }
}

TEST(HwCdcZlp, FrameOfExactlyOnePacketStallsWithoutTheZlp) {
  Serial = HwCdcModel();
  ArduinoSerialInterface iface;
  iface.begin(Serial);
  std::string sent = sendFrame(iface, 64);
  EXPECT_EQ(Serial.received, sent.substr(0, 3));   // header went alone, payload is held back
  idle(iface);
  EXPECT_EQ(Serial.received, sent);
}

TEST(HwCdcZlp, EveryLengthArrivesAtOnce) {
  for (size_t len = 1; len <= MAX_FRAME_SIZE; len++) {
    Serial = HwCdcModel();
    ArduinoSerialInterface iface;
    iface.begin(Serial);
    std::string sent = sendFrame(iface, len);
    idle(iface);
    EXPECT_EQ(Serial.received, sent) << "len " << len;
  }
}

TEST(HwCdcZlp, AnyTimingBetweenWritesInterruptAndHost) {
  std::mt19937 rng(1);
  for (int run = 0; run < 20000; run++) {
    Serial = HwCdcModel();
    Serial.rng = &rng;
    ArduinoSerialInterface iface;
    iface.begin(Serial);
    std::string sent;
    for (int frames = 1 + rng() % 4; frames > 0; frames--) {
      sent += sendFrame(iface, 1 + rng() % MAX_FRAME_SIZE);
      for (int i = rng() % 4; i > 0; i--) { Serial.run(); iface.loop(); }
    }
    idle(iface);
    ASSERT_EQ(Serial.received, sent) << "run " << run;
  }
}

TEST(HwCdcZlp, InterruptBetweenTheTwoChecks) {
  Serial = HwCdcModel();
  ArduinoSerialInterface iface;
  iface.begin(Serial);
  Serial.reading = false;
  std::string sent = sendFrame(iface, 61);   // with its header one full packet, still in the ring
  Serial.reading = true;
  Serial.hostPoll();
  Serial.irq_during_check = true;
  iface.loop();
  Serial.irq_during_check = false;
  idle(iface);
  EXPECT_EQ(Serial.received, sent);
}

TEST(HwCdcZlp, DoesNothingWhileTheHostIsNotReading) {
  Serial = HwCdcModel();
  ArduinoSerialInterface iface;
  iface.begin(Serial);
  Serial.reading = false;
  zlp_flushes = 0;
  sendFrame(iface, 64);
  for (int i = 0; i < 100; i++) iface.loop();
  EXPECT_EQ(zlp_flushes, 0);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
