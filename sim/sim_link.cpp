/// @file sim_link.cpp
/// @brief The simulated host link (see the header).
/// @ingroup kite_sim

#include "sim/sim_link.h"

#include <algorithm>

namespace kite::sim {

size_t SimLink::read(uint8_t *buffer, size_t capacity) {
  const size_t n = std::min(capacity, inbound_.size());
  std::copy_n(inbound_.begin(), n, buffer);
  inbound_.erase(inbound_.begin(), inbound_.begin() + static_cast<std::ptrdiff_t>(n));
  return n;
}

void SimLink::deliver_(const uint8_t *bytes, size_t length) {
  if (length == 0)
    return;
  if (output_.empty() || output_.back().t_us != clock_.now_us())
    output_.push_back({clock_.now_us(), {}});
  output_.back().bytes.insert(output_.back().bytes.end(), bytes, bytes + length);
}

bool SimLink::take_opened() {
  const bool opened = opened_pending_;
  opened_pending_ = false;
  return opened;
}

bool SimLink::take_closed() {
  const bool closed = closed_pending_;
  closed_pending_ = false;
  return closed;
}

void SimLink::close_port() {
  port_closed_ = true;
  closed_pending_ = true;
  opened_pending_ = false;
}

void SimLink::open_port() {
  port_closed_ = false;
  opened_pending_ = true;
}

size_t SimLink::write(const uint8_t *data, size_t length) {
  if (port_closed_)
    return 0;  // nobody has the port open: nothing is accepted, as a USB port with DTR low
  if (length != 0)
    tx_free_us_ = clock_.now_us() + tx_time_us_;
  if (!held_) {
    deliver_(data, length);
    bytes_written_ += length;
    return length;
  }
  const size_t room = capacity_ - held_bytes_.size();
  const size_t n = std::min(length, room);
  held_bytes_.insert(held_bytes_.end(), data, data + n);
  bytes_written_ += n;
  return n;
}

void SimLink::set_hold(bool held) {
  held_ = held;
  if (!held_) {
    deliver_(held_bytes_.data(), held_bytes_.size());
    held_bytes_.clear();
  }
}

std::vector<SimLink::Chunk> SimLink::take_output() {
  std::vector<Chunk> out;
  out.swap(output_);
  return out;
}

void SimLink::reboot() {
  held_ = false;
  port_closed_ = opened_pending_ = closed_pending_ = false;
  inbound_.clear();
  held_bytes_.clear();
  tx_free_us_ = 0;
}

void SimLink::reset() {
  held_ = false;
  port_closed_ = opened_pending_ = closed_pending_ = false;
  inbound_.clear();
  held_bytes_.clear();
  output_.clear();
  tx_free_us_ = 0;
}

}  // namespace kite::sim
