/// @file host_link.cpp
/// @brief Host links (see the header).
/// @ingroup kite_core

#include "core/host_link.h"

#include "bridle_protocol.h"
#include "core/codec/messages.h"
#include "core/critical_section.h"

#include <algorithm>

namespace kite::core {

uint8_t HostLinks::add_link(hal::LinkHal &link) {
  if (port_count_ == MAX_LINKS)
    return NO_LINK;
  ports_[port_count_].link = &link;
  return static_cast<uint8_t>(port_count_++);
}

void HostLinks::stage(Port &port, uint8_t msg_type, const uint8_t *body, size_t len) {
  port.out_len = codec::encode_link_frame(msg_type, port.event_seq++, body, len, port.out, sizeof(port.out));
  port.out_pos = 0;
}

void HostLinks::flush(Port &port) {
  if (port.out_pos < port.out_len)
    port.out_pos += port.link->write(port.out + port.out_pos, port.out_len - port.out_pos);
  if (port.out_pos == port.out_len)
    port.out_len = port.out_pos = 0;
}

void HostLinks::send_boot_ready(ReadySource &source) {
  for (size_t i = 0; i < port_count_; i++) {
    Port &port = ports_[i];
    port.boot_ready_len = source.build_ready(0, port.link->serves_loader(), port.boot_ready, sizeof(port.boot_ready));
    port.event_seq = 0;
    stage(port, static_cast<uint8_t>(bridle::MsgType::READY), port.boot_ready, port.boot_ready_len);
  }
}

bool HostLinks::refuse_(size_t index) {
  Port &port = ports_[index];
  if (port.out_len != 0)
    return false;
  uint8_t body[4];  // cmd_seq, code, detail (u16)
  codec::ByteWriter w(body, sizeof(body));
  codec::encode(codec::Error{port.deframer.message().seq, static_cast<uint8_t>(bridle::ErrorCode::LINK_IN_USE), 0}, w);
  stage(port, static_cast<uint8_t>(bridle::MsgType::ERROR), body, w.size());
  return true;
}

void HostLinks::check_expiry_() {
  if (host_ != NO_LINK && !expired_ && platform_.uptime_ms() - last_command_ms_ >= CLAIM_EXPIRY_MS)
    expired_ = true;
}

void HostLinks::release_(size_t index, CommandHandler &handler) {
  Port &port = ports_[index];
  port.in_len = port.in_pos = 0;  // what the gone host sent is not for the next one
  port.pending = false;
  port.deframer = codec::Deframer{};
  port.out_len = port.out_pos = 0;
  host_ = NO_LINK;
  released_ = true;
  expired_ = false;
  handler.reset_protocol_state(false);
}

bool HostLinks::dispatch_(size_t index, CommandHandler &handler) {
  Port &port = ports_[index];
  const bool is_hello = port.deframer.message().msg_type == static_cast<uint8_t>(bridle::MsgType::HELLO);
  const bool free_claim = (host_ == NO_LINK && released_) || (host_ != NO_LINK && host_ != index && expired_);
  if (free_claim && !is_hello)
    return refuse_(index);
  if (host_ != NO_LINK && host_ != index && !expired_)
    return refuse_(index);
  if (!queue_.accepting_commands() || !handler.ready_for_command())
    return false;
  if (free_claim) {
    // The takeover: the new link's counter restarts with the `ready` that answers its `hello`, which needs
    // the link to have nothing staged or half-written.
    if (port.out_len != 0)
      return false;
    handler.reset_protocol_state(true);
    port.event_seq = 0;
    released_ = false;
  }
  host_ = static_cast<uint8_t>(index);
  expired_ = false;
  last_command_ms_ = platform_.uptime_ms();
  // The handler takes the critical sections it needs itself.
  handler.handle_command(port.deframer.message(), port.link->serves_loader());
  return true;
}

void HostLinks::take_link_events_(CommandHandler &handler) {
  for (size_t index = 0; index < port_count_; index++) {
    if (ports_[index].link->take_closed() && host_ == index)
      release_(index, handler);
    if (ports_[index].link->take_rx_lost() != 0)
      stats_.link_err++;  // a run of lost bytes counts once, however many bytes it took
  }
}

void HostLinks::poll_rx(CommandHandler &handler) {
  take_link_events_(handler);
  check_expiry_();
  for (size_t index = 0; index < port_count_; index++) {
    Port &port = ports_[index];
    for (;;) {
      if (port.pending) {
        if (!dispatch_(index, handler))
          break;
        port.pending = false;
      }
      if (port.in_pos == port.in_len) {
        port.in_len = port.link->read(port.in, sizeof(port.in));
        port.in_pos = 0;
        if (port.in_len == 0)
          break;
      }
      switch (port.deframer.feed(port.in[port.in_pos++])) {
        case codec::Deframer::Result::MESSAGE:
          port.pending = true;  // dispatched at the top of the loop, once the gate allows
          break;
        case codec::Deframer::Result::INVALID:
          stats_.link_err++;
          break;
        case codec::Deframer::Result::NONE:
          break;
      }
    }
  }
}

bool HostLinks::drained() const {
  if (queue_.size() != 0)
    return false;
  for (size_t i = 0; i < port_count_; i++) {
    if (ports_[i].out_len != 0 || !ports_[i].link->tx_idle())
      return false;
  }
  return true;
}

uint32_t HostLinks::tx_withhold_max_ms() const {
  uint32_t longest = 0;
  for (size_t i = 0; i < port_count_; i++)
    longest = std::max(longest, ports_[i].link->tx_withhold_max_ms());
  return longest;
}

void HostLinks::pump_tx() {
  for (size_t index = 0; index < port_count_; index++) {
    Port &port = ports_[index];
    if (port.link->take_opened() && host_ == NO_LINK && !released_ && port.boot_ready_len != 0 && port.out_pos == 0) {
      port.event_seq = 0;  // nothing else was ever sent here: this is the first message again
      stage(port, static_cast<uint8_t>(bridle::MsgType::READY), port.boot_ready, port.boot_ready_len);
    }
    flush(port);
    while (port.out_len == 0 && host_ == index) {
      QueuedEvent event;
      {
        const CriticalSection section(platform_);
        if (!queue_.pop(event))
          break;
      }
      stage(port, event.msg_type, event.body, event.len);
      flush(port);
    }
  }
}

}  // namespace kite::core
