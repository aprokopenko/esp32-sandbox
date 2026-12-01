#include "ld2410s_parser.h"

namespace drivers {

namespace {
  constexpr uint8_t TYPE_STANDARD = 0x01;
  constexpr uint8_t TYPE_THRESHOLD = 0x03;
  constexpr uint8_t STATE_MAX = 3;

  uint16_t u16le(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
  }
}  // namespace

bool Ld2410sParser::feed(uint8_t b) {
  switch (_state) {
    case State::Idle:
      startFrame(b);
      return false;

    case State::Header:
      if (b != _head[_pos]) {
        // the bad byte can be the start of the next frame
        dropFrame();
        startFrame(b);
        return false;
      }
      if (++_pos == 4) {
        _state = State::Length;
        _pos = 0;
        _len = 0;
      }
      return false;

    case State::Length:
      _len |= (uint16_t)b << (8 * _pos);
      if (++_pos == 2) {
        if (_len == 0 || _len > MAX_PAYLOAD) {
          dropFrame();
          return false;
        }
        _state = State::Payload;
        _fill = 0;
      }
      return false;

    case State::Payload:
      _buf[_fill++] = b;
      if (_fill == _len) {
        _state = State::Footer;
        _pos = 0;
      }
      return false;

    case State::Footer:
      if (b != _tail[_pos]) {
        dropFrame();
        startFrame(b);
        return false;
      }
      if (++_pos < _tailLen) {
        return false;
      }
      break;  // full frame
  }

  // Full frame. F4 frames: the type is the first payload byte.
  Ld2410sFrameType type = _type;
  if (type == Ld2410sFrameType::Standard) {
    if (_buf[0] == TYPE_THRESHOLD) {
      type = Ld2410sFrameType::Threshold;
    } else if (_buf[0] != TYPE_STANDARD) {
      dropFrame();
      return false;
    }
  }

  _frame.type = type;
  _frame.data = _buf;
  _frame.len = _len;
  reset();  // _buf stays as it is until the next payload byte
  return true;
}

void Ld2410sParser::reset() {
  _state = State::Idle;
  _type = Ld2410sFrameType::None;
  _head = nullptr;
  _tail = nullptr;
  _tailLen = 0;
  _pos = 0;
  _len = 0;
  _fill = 0;
}

bool Ld2410sParser::decodeReport(const Ld2410sFrame &f, uint8_t &state, uint16_t &distCm) {
  const uint8_t *p = nullptr;

  if (f.type == Ld2410sFrameType::Minimal && f.len >= MINIMAL_LEN) {
    p = f.data;                // state, dist
  } else if (f.type == Ld2410sFrameType::Standard && f.len >= 4) {
    p = f.data + 1;            // 01, state, dist, ...
  } else {
    return false;
  }

  if (p[0] > STATE_MAX) {
    return false;  // 6E (or F4) inside noise
  }

  state = p[0];
  distCm = u16le(p + 1);
  return true;
}

bool Ld2410sParser::decodeProgress(const Ld2410sFrame &f, uint16_t &progress) {
  if (f.type != Ld2410sFrameType::Threshold || f.len < 3) {
    return false;
  }

  progress = u16le(f.data + 1);  // 03, progress
  return true;
}

bool Ld2410sParser::decodeAck(const Ld2410sFrame &f, uint16_t &cmd, uint16_t &status,
                              const uint8_t *&value, uint16_t &valueLen) {
  if (f.type != Ld2410sFrameType::Ack || f.len < 4) {
    return false;
  }

  cmd = u16le(f.data);
  status = u16le(f.data + 2);
  value = f.data + 4;
  valueLen = f.len - 4;
  return true;
}

bool Ld2410sParser::startFrame(uint8_t b) {
  switch (b) {
    case MINIMAL_HEAD:
      // no header rest and no length: straight to the payload
      _type = Ld2410sFrameType::Minimal;
      _tail = &MINIMAL_TAIL;
      _tailLen = 1;
      _len = MINIMAL_LEN;
      _fill = 0;
      _state = State::Payload;
      return true;

    case 0xF4:  // REPORT_HEAD[0]; Standard or Threshold, decided at the end
      _type = Ld2410sFrameType::Standard;
      _head = REPORT_HEAD;
      _tail = REPORT_TAIL;
      break;

    case 0xFD:  // ACK_HEAD[0]
      _type = Ld2410sFrameType::Ack;
      _head = ACK_HEAD;
      _tail = ACK_TAIL;
      break;

    default:
      return false;
  }

  _tailLen = 4;
  _pos = 1;  // the first header byte is b
  _state = State::Header;
  return true;
}

void Ld2410sParser::dropFrame() {
  _errors++;
  reset();
}

}  // namespace drivers
