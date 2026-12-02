#pragma once
#include <stdint.h>

// Byte state machine for all LD2410S frame types.
// No hardware here: it takes bytes and gives frames, so it can be tested without the board.

namespace drivers {

enum class Ld2410sFrameType : uint8_t {
  None,
  Minimal,    // 6E state dist_lo dist_hi 62
  Standard,   // F4 F3 F2 F1 len 01 state dist 2B 64B-energy F8 F7 F6 F5
  Threshold,  // F4 F3 F2 F1 len 03 progress F8 F7 F6 F5
  Ack,        // FD FC FB FA len cmd|0x0100 status value... 04 03 02 01
};

struct Ld2410sFrame {
  Ld2410sFrameType type = Ld2410sFrameType::None;
  const uint8_t *data = nullptr;  // payload (without header, len and footer), points into the parser buffer
  uint16_t len = 0;               // valid only until the next feed()
};

class Ld2410sParser {
public:
  // Gives one byte. Returns true when a full frame is ready, then read it with frame().
  bool feed(uint8_t b);
  const Ld2410sFrame &frame() const { return _frame; }
  // Drops a half-received frame, for example after a UART overflow.
  void reset();
  // Frames dropped: bad length, bad footer.
  uint32_t errors() const { return _errors; }

  // Payload decoders. Return false when the payload does not fit the type.
  static bool decodeReport(const Ld2410sFrame &f, uint8_t &state, uint16_t &distCm);
  static bool decodeProgress(const Ld2410sFrame &f, uint16_t &progress);
  static bool decodeAck(const Ld2410sFrame &f, uint16_t &cmd, uint16_t &status,
                        const uint8_t *&value, uint16_t &valueLen);

private:
  enum class State : uint8_t {
    Idle,        // waits for the first byte of any header
    Header,      // rest of the 4-byte header
    Length,      // 2 bytes, little endian
    Payload,     // _len bytes into _buf
    Footer,      // 4 bytes (1 byte for Minimal)
  };

  static constexpr uint16_t MAX_PAYLOAD = 96;  // Standard frame is 70 B
  static constexpr uint8_t MINIMAL_HEAD = 0x6E;
  static constexpr uint8_t MINIMAL_TAIL = 0x62;
  static constexpr uint16_t MINIMAL_LEN = 3;
  static constexpr uint8_t REPORT_HEAD[4] = {0xF4, 0xF3, 0xF2, 0xF1};
  static constexpr uint8_t REPORT_TAIL[4] = {0xF8, 0xF7, 0xF6, 0xF5};
  static constexpr uint8_t ACK_HEAD[4] = {0xFD, 0xFC, 0xFB, 0xFA};
  static constexpr uint8_t ACK_TAIL[4] = {0x04, 0x03, 0x02, 0x01};

  State _state = State::Idle;
  Ld2410sFrameType _type = Ld2410sFrameType::None;
  const uint8_t *_head = nullptr;  // header of the current frame type
  const uint8_t *_tail = nullptr;  // footer of the current frame type
  uint8_t _tailLen = 0;
  uint8_t _pos = 0;                // position inside Header / Length / Footer
  uint16_t _len = 0;               // payload length from the frame
  uint16_t _fill = 0;              // payload bytes already in _buf
  uint8_t _buf[MAX_PAYLOAD];
  Ld2410sFrame _frame;
  uint32_t _errors = 0;

  bool startFrame(uint8_t b);  // Sync: picks the frame type by the first byte
  void dropFrame();            // _errors++, back to Sync
};

}  // namespace drivers
