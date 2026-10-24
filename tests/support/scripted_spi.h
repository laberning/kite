#pragma once

/// @file scripted_spi.h
/// @brief A hal::SpiBus double for the SX1262 port: it records every frame the port clocks out, the RF
/// switch and the delays in one log, answers reads from replies a test scripts, and hands over DIO1
/// edges a test queues. It can fail BUSY, and it flags a transfer made inside a critical section.
/// @ingroup kite_tests

#include "hal/spi_bus.h"
#include "support/fake_hal.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <vector>

namespace kite::test {

/// @brief What the SX1262 port said to the chip, in order.
class ScriptedSpi : public hal::SpiBus {
 public:
  /// What one log entry is.
  enum class Kind : uint8_t {
    TRANSFER,   ///< A chip-select frame; @ref Entry::bytes is what the port clocked out.
    RESET,      ///< The RESET pulse.
    RX_ENABLE,  ///< The RF switch enable changed to @ref Entry::flag.
    DELAY,      ///< A blocking wait of @ref Entry::us.
  };
  /// One thing the port did to the chip.
  struct Entry {
    Kind kind{Kind::TRANSFER};   ///< What it is.
    std::vector<uint8_t> bytes;  ///< TRANSFER: the bytes out, the opcode first.
    bool flag{false};            ///< RX_ENABLE: the new level.
    uint32_t us{0};              ///< DELAY: the wait.
  };

  /// A bus whose transfers are checked against @p platform's critical sections, when not null.
  explicit ScriptedSpi(const FakePlatform *platform = nullptr) : platform_(platform) {}

  bool transfer(const uint8_t *tx, uint8_t *rx, size_t len) override {
    if (platform_ != nullptr && platform_->critical_depth_ != 0)
      transfer_in_critical_section = true;
    if (transfers_done_++ >= transfers_before_busy)
      busy_stuck = true;
    if (busy_stuck)
      return false;
    Entry entry;
    entry.bytes.assign(tx, tx + len);
    log.push_back(entry);
    if (rx != nullptr) {
      std::fill(rx, rx + len, 0);
      const std::vector<uint8_t> *reply = nullptr;
      auto queued = queued_replies_.find(tx[0]);
      if (queued != queued_replies_.end() && !queued->second.empty()) {
        replies_in_use_ = queued->second.front();
        queued->second.pop_front();
        reply = &replies_in_use_;
      } else if (replies_.count(tx[0]) != 0) {
        reply = &replies_[tx[0]];
      }
      if (reply != nullptr)
        std::copy(reply->begin(), reply->begin() + static_cast<long>(std::min(len, reply->size())), rx);
    }
    return true;
  }
  bool reset_chip() override {
    if (busy_stuck)
      return false;
    Entry entry;
    entry.kind = Kind::RESET;
    log.push_back(entry);
    return true;
  }
  void set_rx_enable(bool on) override {
    if (!log.empty() && log.back().kind == Kind::RX_ENABLE && log.back().flag == on)
      return;  // the level did not change: nothing happened on the pin
    Entry entry;
    entry.kind = Kind::RX_ENABLE;
    entry.flag = on;
    log.push_back(entry);
  }
  bool take_dio1_edge(uint32_t &t_us) override {
    if (edges.empty())
      return false;
    t_us = edges.front();
    edges.pop_front();
    return true;
  }
  [[nodiscard]] bool dio1_edge_pending() const override { return !edges.empty(); }
  void delay_us(uint32_t us) override {
    Entry entry;
    entry.kind = Kind::DELAY;
    entry.us = us;
    log.push_back(entry);
  }

  /// Every reply to a command with @p opcode is @p bytes (status byte first), until changed.
  void reply(uint8_t opcode, std::vector<uint8_t> bytes) { replies_[opcode] = std::move(bytes); }
  /// The next reply to a command with @p opcode is @p bytes, once.
  void reply_once(uint8_t opcode, std::vector<uint8_t> bytes) { queued_replies_[opcode].push_back(std::move(bytes)); }
  /// The IRQ word `GetIrqStatus` returns from now on. Replies are the bytes clocked in while the command goes
  /// out, so byte 0 is the one clocked in with the opcode, byte 1 the chip status, then the data.
  void irq(uint16_t word) { reply(0x12, {0, 0, static_cast<uint8_t>(word >> 8), static_cast<uint8_t>(word & 0xFF)}); }

  /// The TRANSFER frames of the log, oldest first.
  [[nodiscard]] std::vector<std::vector<uint8_t>> frames() const {
    std::vector<std::vector<uint8_t>> out;
    for (const Entry &e : log) {
      if (e.kind == Kind::TRANSFER)
        out.push_back(e.bytes);
    }
    return out;
  }
  /// The opcodes of the TRANSFER frames, oldest first.
  [[nodiscard]] std::vector<uint8_t> opcodes() const {
    std::vector<uint8_t> out;
    for (const auto &frame : frames())
      out.push_back(frame[0]);
    return out;
  }
  /// The frames whose opcode is @p opcode.
  [[nodiscard]] std::vector<std::vector<uint8_t>> frames_with(uint8_t opcode) const {
    std::vector<std::vector<uint8_t>> out;
    for (const auto &frame : frames()) {
      if (frame[0] == opcode)
        out.push_back(frame);
    }
    return out;
  }
  /// Forgets what the log holds (the replies and edges stay).
  void clear_log() { log.clear(); }

  std::vector<Entry> log;                    ///< Everything the port did, in order.
  std::deque<uint32_t> edges;                ///< Captured DIO1 edges the port has not taken, oldest first.
  bool busy_stuck{false};                    ///< BUSY never falls: transfers and the reset fail.
  size_t transfers_before_busy{SIZE_MAX};    ///< BUSY sticks at the transfer after this many (a fault-injection sweep).
  bool transfer_in_critical_section{false};  ///< A transfer ran while a critical section was open.

 private:
  size_t transfers_done_{0};                                            ///< Transfers attempted so far.
  const FakePlatform *platform_;                                        ///< Whose critical sections to watch, or null.
  std::map<uint8_t, std::vector<uint8_t>> replies_;                     ///< Standing replies, by opcode.
  std::map<uint8_t, std::deque<std::vector<uint8_t>>> queued_replies_;  ///< One-shot replies, by opcode.
  std::vector<uint8_t> replies_in_use_;                                 ///< The one-shot reply being copied.
};

}  // namespace kite::test
