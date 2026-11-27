/// @file radio_sx1262.cpp
/// @brief The SX1262 port (see the header).
/// @ingroup kite_ports

#include "ports/sx1262/radio_sx1262.h"

#include "core/critical_section.h"
#include "core/profile_gfsk.h"
#include "core/time.h"

#include <algorithm>
#include <cstring>

namespace kite::ports::sx1262 {

namespace m = models::sx1262;

namespace {

// === Opcodes of the SX126x command set (datasheet "Commands Interface") ===
constexpr uint8_t OP_SET_STANDBY = 0x80;          ///< `SetStandby`: 0 RC, 1 XOSC.
constexpr uint8_t OP_SET_RX = 0x82;               ///< `SetRx` with a 24-bit timeout.
constexpr uint8_t OP_SET_TX = 0x83;               ///< `SetTx` with a 24-bit timeout.
constexpr uint8_t OP_SET_RF_FREQUENCY = 0x86;     ///< `SetRfFrequency`.
constexpr uint8_t OP_SET_PACKET_TYPE = 0x8A;      ///< `SetPacketType`.
constexpr uint8_t OP_SET_MODULATION = 0x8B;       ///< `SetModulationParams`.
constexpr uint8_t OP_SET_PACKET_PARAMS = 0x8C;    ///< `SetPacketParams`.
constexpr uint8_t OP_SET_TX_PARAMS = 0x8E;        ///< `SetTxParams`.
constexpr uint8_t OP_SET_BUFFER_BASE = 0x8F;      ///< `SetBufferBaseAddress`.
constexpr uint8_t OP_SET_PA_CONFIG = 0x95;        ///< `SetPaConfig`.
constexpr uint8_t OP_SET_REGULATOR = 0x96;        ///< `SetRegulatorMode`.
constexpr uint8_t OP_SET_DIO3_TCXO = 0x97;        ///< `SetDio3AsTcxoCtrl`.
constexpr uint8_t OP_SET_DIO2_RF_SWITCH = 0x9D;   ///< `SetDio2AsRfSwitchCtrl`.
constexpr uint8_t OP_SET_FALLBACK = 0x93;         ///< `SetRxTxFallbackMode`.
constexpr uint8_t OP_CALIBRATE = 0x89;            ///< `Calibrate`.
constexpr uint8_t OP_CALIBRATE_IMAGE = 0x98;      ///< `CalibrateImage`.
constexpr uint8_t OP_SET_DIO_IRQ = 0x08;          ///< `SetDioIrqParams`.
constexpr uint8_t OP_GET_IRQ = 0x12;              ///< `GetIrqStatus`.
constexpr uint8_t OP_CLEAR_IRQ = 0x02;            ///< `ClearIrqStatus`.
constexpr uint8_t OP_GET_RX_BUFFER = 0x13;        ///< `GetRxBufferStatus`.
constexpr uint8_t OP_GET_PACKET_STATUS = 0x14;    ///< `GetPacketStatus`.
constexpr uint8_t OP_GET_RSSI_INST = 0x15;        ///< `GetRssiInst`.
constexpr uint8_t OP_GET_DEVICE_ERRORS = 0x17;    ///< `GetDeviceErrors`.
constexpr uint8_t OP_CLEAR_DEVICE_ERRORS = 0x07;  ///< `ClearDeviceErrors`.
constexpr uint8_t OP_WRITE_REGISTER = 0x0D;       ///< `WriteRegister`.
constexpr uint8_t OP_READ_REGISTER = 0x1D;        ///< `ReadRegister`.
constexpr uint8_t OP_WRITE_BUFFER = 0x0E;         ///< `WriteBuffer`.
constexpr uint8_t OP_READ_BUFFER = 0x1E;          ///< `ReadBuffer`.

constexpr uint8_t NOP = 0x00;                 ///< The byte clocked out while a reply is clocked in.
constexpr uint8_t STANDBY_RC = 0x00;          ///< `SetStandby` argument: the 13 MHz RC oscillator.
constexpr uint8_t STANDBY_XOSC = 0x01;        ///< `SetStandby` argument: the crystal / TCXO.
constexpr uint8_t PACKET_TYPE_GFSK = 0x00;    ///< `SetPacketType` argument.
constexpr uint8_t REGULATOR_DC_DC = 0x01;     ///< `SetRegulatorMode` argument: DC-DC and LDO.
constexpr uint8_t RF_SWITCH_ON = 0x01;        ///< `SetDio2AsRfSwitchCtrl` argument: DIO2 drives the switch.
constexpr uint8_t CALIBRATE_ALL = 0x7F;       ///< `Calibrate` argument: every block.
constexpr uint8_t TIMEOUT_NONE = 0x00;        ///< A zero timeout (`SetTx`): until done.
constexpr uint8_t TIMEOUT_CONTINUOUS = 0xFF;  ///< Each byte of the `SetRx` timeout for continuous receive.
constexpr uint8_t BUFFER_OFFSET = 0x00;       ///< Where the TX and the RX buffer begin in the chip's 256 bytes.
/// Bytes of the longest command frame: `WriteBuffer` or `ReadBuffer` with a full payload and its header.
constexpr size_t MAX_FRAME = m::MAX_PAYLOAD_BYTES + 3;
/// The TCXO start-up delays the start-up tries, in ms, until the calibration leaves no device error.
constexpr uint32_t TCXO_DELAYS_MS[] = {5, 10, 50};
/// The chip's timer units of the `SetDio3AsTcxoCtrl` delay: 15.625 µs, so 64 per ms.
constexpr uint32_t TCXO_UNITS_PER_MS = 64;
/// A pause after the reset and after the calibration, in µs, for the crystal to settle.
constexpr uint32_t START_PAUSE_US = 1000;
/// Bits of a byte, and the shift of a byte in a 16-bit word.
constexpr unsigned BYTE_BITS = 8;
/// An RSSI byte of the chip is minus twice the level in dBm.
constexpr int RSSI_HALF_DB = 2;
/// The IRQ word's bits the port listens to.
constexpr uint16_t IRQ_MASK = m::IRQ_TX_DONE | m::IRQ_RX_DONE | m::IRQ_PREAMBLE_DETECTED | m::IRQ_SYNC_WORD_VALID;
/// The bits of the word `ClearIrqStatus` clears: all of them.
constexpr uint16_t IRQ_ALL = 0xFFFF;

/// Hi and lo byte of @p value, as the chip's 16-bit parameters are sent.
constexpr uint8_t hi(uint16_t value) { return static_cast<uint8_t>(value >> BYTE_BITS); }
constexpr uint8_t lo(uint16_t value) { return static_cast<uint8_t>(value & 0xFFU); }

}  // namespace

RadioSx1262::RadioSx1262(hal::SpiBus &bus, hal::PlatformHal &platform, const Board &board)
    : bus_(bus), platform_(platform), board_(board), info_(m::radio_info()) {}

void RadioSx1262::attach(hal::CoreEvents *events, uint8_t index) {
  events_ = events;
  index_ = index;
}

template<class Fn> void RadioSx1262::to_core_(Fn fn) {
  if (events_ == nullptr)
    return;
  core::CriticalSection section(platform_);
  fn(*events_);
}

bool RadioSx1262::command_(const uint8_t *cmd, size_t len, uint8_t *reply) {
  if (!bus_.transfer(cmd, reply, len)) {
    fault_(fault::BUSY_TIMEOUT);
    return false;
  }
  return true;
}

void RadioSx1262::tx_overdue_() {
  uint16_t irq = 0;
  if (!read_irq_(irq))
    return;  // the failed transfer already reported a fault
  fault_((irq & m::IRQ_TX_DONE) != 0 ? fault::DIO1_SILENT : fault::TX_TIMEOUT);
}

void RadioSx1262::fault_(uint16_t code) {
  if (faulted_)
    return;
  faulted_ = true;
  fault_code_ = code;
  mode_ = Mode::STANDBY;
  tx_pending_ = false;
  intent_ = Intent::NONE;
  rssi_requested_ = false;  // the fault answers the reading
  bus_.set_rx_enable(false);
  to_core_([&](hal::CoreEvents &events) { events.on_radio_fault(index_, code); });
}

// === Start-up ===

bool RadioSx1262::init() {
  if (!bus_.reset_chip()) {
    fault_(fault::BUSY_TIMEOUT);
    return false;
  }
  const uint8_t standby_rc[] = {OP_SET_STANDBY, STANDBY_RC};
  if (!command_(standby_rc, sizeof(standby_rc)))
    return false;
  // The TCXO is powered from DIO3 and needs time to start: try 5, 10 and 50 ms, and accept the first
  // that leaves the calibration without device errors.
  bool clean = false;
  for (const uint32_t delay_ms : TCXO_DELAYS_MS) {
    const uint32_t units = delay_ms * TCXO_UNITS_PER_MS;
    const uint8_t tcxo[] = {OP_SET_DIO3_TCXO, board_.tcxo_voltage_code, static_cast<uint8_t>(units >> 16),
                            static_cast<uint8_t>(units >> BYTE_BITS), static_cast<uint8_t>(units)};
    const uint8_t calibrate[] = {OP_CALIBRATE, CALIBRATE_ALL};
    const uint8_t clear_errors[] = {OP_CLEAR_DEVICE_ERRORS, NOP, NOP};
    if (!command_(tcxo, sizeof(tcxo)) || !command_(calibrate, sizeof(calibrate)))
      return false;
    bus_.delay_us(delay_ms * 1000U + START_PAUSE_US);
    uint8_t errors[4] = {OP_GET_DEVICE_ERRORS, NOP, NOP, NOP};
    uint8_t reply[sizeof(errors)] = {};
    if (!command_(errors, sizeof(errors), reply))
      return false;
    if (reply[2] == 0 && reply[3] == 0) {  // status, then the 16-bit error word
      clean = true;
      break;
    }
    if (!command_(clear_errors, sizeof(clear_errors)))
      return false;
  }
  if (!clean) {
    fault_(fault::DEVICE_ERRORS);
    return false;
  }
  const uint8_t standby_xosc[] = {OP_SET_STANDBY, STANDBY_XOSC};
  const uint8_t regulator[] = {OP_SET_REGULATOR, REGULATOR_DC_DC};
  const uint8_t rf_switch[] = {OP_SET_DIO2_RF_SWITCH, RF_SWITCH_ON};
  const uint8_t fallback[] = {OP_SET_FALLBACK, m::FALLBACK_STDBY_XOSC};
  const uint8_t packet_type[] = {OP_SET_PACKET_TYPE, PACKET_TYPE_GFSK};
  const uint8_t image[] = {OP_CALIBRATE_IMAGE, m::IMAGE_CALIBRATION[0], m::IMAGE_CALIBRATION[1]};
  const uint8_t gain[] = {OP_WRITE_REGISTER, hi(m::REG_RX_GAIN), lo(m::REG_RX_GAIN), m::RX_GAIN_BOOSTED};
  const uint8_t pa[] = {OP_SET_PA_CONFIG, m::PA_CONFIG[0], m::PA_CONFIG[1], m::PA_CONFIG[2], m::PA_CONFIG[3]};
  const uint8_t buffers[] = {OP_SET_BUFFER_BASE, BUFFER_OFFSET, BUFFER_OFFSET};
  // Every event of the port on DIO1 (and enabled in the word): the edge is what carries the time.
  const uint8_t irq[] = {OP_SET_DIO_IRQ, hi(IRQ_MASK), lo(IRQ_MASK), hi(IRQ_MASK), lo(IRQ_MASK), NOP, NOP, NOP, NOP};
  const uint8_t *const sequence[] = {standby_xosc, regulator, rf_switch, fallback, packet_type,
                                     image,        gain,      pa,        buffers,  irq};
  const size_t sizes[] = {sizeof(standby_xosc), sizeof(regulator), sizeof(rf_switch), sizeof(fallback),
                          sizeof(packet_type),  sizeof(image),     sizeof(gain),      sizeof(pa),
                          sizeof(buffers),      sizeof(irq)};
  for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
    if (!command_(sequence[i], sizes[i]))
      return false;
  }
  // The PA clamp erratum: bits 4:1 of the register are set for better tolerance of an RF mismatch.
  uint8_t read_clamp[] = {OP_READ_REGISTER, hi(m::REG_TX_CLAMP), lo(m::REG_TX_CLAMP), NOP, NOP};
  uint8_t clamp[sizeof(read_clamp)] = {};
  if (!command_(read_clamp, sizeof(read_clamp), clamp))
    return false;
  const uint8_t write_clamp[] = {OP_WRITE_REGISTER, hi(m::REG_TX_CLAMP), lo(m::REG_TX_CLAMP),
                                 static_cast<uint8_t>(clamp[4] | m::TX_CLAMP_BITS)};
  if (!command_(write_clamp, sizeof(write_clamp)))
    return false;
  // The calibrations above leave the chip in STDBY_RC; the first SetTx or SetRx from there waits for the TCXO
  // (measured: the first transmission after boot took 10 ms longer than every later one). Starting the
  // crystal now moves that wait into the start-up.
  if (!command_(standby_xosc, sizeof(standby_xosc)))
    return false;
  mode_ = Mode::STANDBY;
  bus_.set_rx_enable(false);
  return true;
}

// === RadioHal: intents ===

void RadioSx1262::set_profile(bridle::PhyProfile /*profile*/) {
  intent_ = Intent::IDLE;
  tx_pending_ = false;
  config_ = hal::GfskConfig{};
  modem_dirty_ = true;
}

bool RadioSx1262::check_gfsk(const hal::GfskConfig &wanted, hal::GfskConfig &applied) const {
  return m::apply_gfsk(wanted, applied);
}

void RadioSx1262::set_gfsk(const hal::GfskConfig &applied) {
  config_ = applied;
  modem_dirty_ = true;
}

int8_t RadioSx1262::set_tx_power(int8_t requested_dbm) {
  power_dbm_ = m::apply_tx_power(requested_dbm);
  power_dirty_ = true;
  return power_dbm_;
}

void RadioSx1262::idle() { intent_ = Intent::IDLE; }

void RadioSx1262::receive(uint32_t freq_hz) {
  intent_ = Intent::RX;
  intent_freq_hz_ = freq_hz;
}

void RadioSx1262::transmit(const hal::TxRequest &request) {
  tx_.request = request;
  std::memcpy(tx_.bytes, request.psdu, std::min<size_t>(request.len, sizeof(tx_.bytes)));
  tx_.request.psdu = tx_.bytes;
  tx_pending_ = true;
}

void RadioSx1262::request_rssi() { rssi_requested_ = true; }

// === Chip sequences ===

bool RadioSx1262::standby_() {
  if (mode_ != Mode::STANDBY) {
    const uint8_t cmd[] = {OP_SET_STANDBY, STANDBY_XOSC};
    mode_ = Mode::STANDBY;
    if (!command_(cmd, sizeof(cmd)))
      return false;
  }
  bus_.set_rx_enable(false);  // the RF path follows the chip: off once it no longer receives
  return true;
}

bool RadioSx1262::tune_(uint32_t freq_hz) {
  const uint32_t reg = m::frequency_register(freq_hz);
  const uint8_t tune[] = {OP_SET_RF_FREQUENCY, static_cast<uint8_t>(reg >> 24), static_cast<uint8_t>(reg >> 16),
                          static_cast<uint8_t>(reg >> BYTE_BITS), static_cast<uint8_t>(reg)};
  if (!command_(tune, sizeof(tune)))
    return false;
  freq_hz_ = freq_hz;
  return true;
}

bool RadioSx1262::apply_modem_() {
  if (!modem_dirty_ && !packet_dirty_)
    return true;
  if (config_.bitrate_bps == 0 || config_.sync_len == 0 || config_.rx_capture_bytes == 0)
    return true;  // not set yet: the core does not receive or transmit before it is
  uint8_t modulation_params[m::MODULATION_PARAMS_BYTES];
  uint8_t packet_params[m::PACKET_PARAMS_BYTES];
  if (!m::modulation_params(config_, modulation_params) ||
      !m::packet_params(config_, bridle::profile_gfsk_raw::STANDARD_PREAMBLE_BYTES, config_.rx_capture_bytes,
                        packet_params)) {
    fault_(fault::BAD_PARAMS);
    return false;
  }
  uint8_t modulation[1 + m::MODULATION_PARAMS_BYTES] = {OP_SET_MODULATION};
  uint8_t packet[1 + m::PACKET_PARAMS_BYTES] = {OP_SET_PACKET_PARAMS};
  uint8_t sync[3 + hal::GfskConfig::SYNC_WORD_MAX] = {OP_WRITE_REGISTER, hi(m::REG_SYNC_WORD), lo(m::REG_SYNC_WORD)};
  std::memcpy(modulation + 1, modulation_params, sizeof(modulation_params));
  std::memcpy(packet + 1, packet_params, sizeof(packet_params));
  std::memcpy(sync + 3, config_.sync_word, config_.sync_len);
  if (modem_dirty_ && (!command_(modulation, sizeof(modulation)) || !command_(sync, sizeof(sync))))
    return false;
  if (!command_(packet, sizeof(packet)))
    return false;
  modem_dirty_ = false;
  packet_dirty_ = false;
  return true;
}

bool RadioSx1262::enter_rx_(uint32_t freq_hz) {
  if (!standby_() || !apply_modem_())
    return false;
  const uint8_t clear[] = {OP_CLEAR_IRQ, hi(IRQ_ALL), lo(IRQ_ALL)};
  const uint8_t rx[] = {OP_SET_RX, TIMEOUT_CONTINUOUS, TIMEOUT_CONTINUOUS, TIMEOUT_CONTINUOUS};
  if (!tune_(freq_hz) || !command_(clear, sizeof(clear)))
    return false;
  bus_.set_rx_enable(true);
  if (!command_(rx, sizeof(rx)))
    return false;
  mode_ = Mode::RX;
  in_frame_ = false;
  rssi_due_us_ =
      platform_.now_us() + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US;  // the chip listens, and its RSSI is settled
  return true;
}

bool RadioSx1262::start_cca_() {
  if (!enter_rx_(tx_.request.freq_hz))
    return false;
  mode_ = Mode::CCA;
  cca_due_us_ = platform_.now_us() + m::RX_ON_LATENCY_US + m::RSSI_SETTLE_US;
  return true;
}

bool RadioSx1262::read_rssi_now_(int8_t &dbm) {
  const uint8_t cmd[] = {OP_GET_RSSI_INST, NOP, NOP};
  uint8_t reply[sizeof(cmd)] = {};
  if (!command_(cmd, sizeof(cmd), reply))
    return false;
  dbm = static_cast<int8_t>(-static_cast<int>(reply[2]) / RSSI_HALF_DB);  // the byte is minus twice the level
  return true;
}

void RadioSx1262::finish_cca_() {
  int8_t level = 0;
  if (!read_rssi_now_(level))
    return;
  if (level < tx_.request.cca_threshold_dbm) {
    start_tx_();
    return;
  }
  tx_pending_ = false;
  if (tx_.request.then_rx) {
    mode_ = Mode::RX;  // the chip already listens on the frequency: the spec leaves it there
  } else if (!standby_()) {
    return;
  }
  to_core_([&](hal::CoreEvents &events) { events.on_tx_busy(index_, level); });
}

bool RadioSx1262::start_tx_() {
  if (!standby_() || !apply_modem_())
    return false;
  const hal::TxRequest &request = tx_.request;
  uint8_t packet_params[m::PACKET_PARAMS_BYTES];
  if (!m::packet_params(config_, request.preamble_bytes, request.len, packet_params)) {
    fault_(fault::BAD_PARAMS);
    return false;
  }
  uint8_t packet[1 + m::PACKET_PARAMS_BYTES] = {OP_SET_PACKET_PARAMS};
  std::memcpy(packet + 1, packet_params, sizeof(packet_params));
  if (freq_hz_ != request.freq_hz && !tune_(request.freq_hz))
    return false;
  if (power_dirty_) {
    const uint8_t power[] = {OP_SET_TX_PARAMS, static_cast<uint8_t>(power_dbm_), m::PA_RAMP_CODE};
    if (!command_(power, sizeof(power)))
      return false;
    power_dirty_ = false;
  }
  uint8_t buffer[MAX_FRAME] = {OP_WRITE_BUFFER, BUFFER_OFFSET};
  std::memcpy(buffer + 2, request.psdu, request.len);
  // The GFSK modulation erratum asks for one bit of a register before every transmission.
  const uint8_t read_mod[] = {OP_READ_REGISTER, hi(m::REG_TX_MODULATION), lo(m::REG_TX_MODULATION), NOP, NOP};
  uint8_t mod[sizeof(read_mod)] = {};
  const uint8_t clear[] = {OP_CLEAR_IRQ, hi(IRQ_ALL), lo(IRQ_ALL)};
  if (!command_(packet, sizeof(packet)) || !command_(buffer, 2U + request.len) ||
      !command_(read_mod, sizeof(read_mod), mod))
    return false;
  const uint8_t write_mod[] = {OP_WRITE_REGISTER, hi(m::REG_TX_MODULATION), lo(m::REG_TX_MODULATION),
                               static_cast<uint8_t>(mod[4] | m::TX_MODULATION_BIT)};
  const uint8_t tx[] = {OP_SET_TX, TIMEOUT_NONE, TIMEOUT_NONE, TIMEOUT_NONE};
  if (!command_(write_mod, sizeof(write_mod)) || !command_(clear, sizeof(clear)))
    return false;
  if (!command_(tx, sizeof(tx)))
    return false;
  tx_settx_done_us_ = platform_.now_us();  // just after NSS rose: the chip starts its ramp from here
  tx_deadline_us_ = tx_settx_done_us_ + m::RAMP_UP_US + m::TX_GUARD_US +
                    core::gfsk::airtime_us(request.preamble_bytes, config_.sync_len, request.len, config_.bitrate_bps);
  mode_ = Mode::TX;
  packet_dirty_ = true;  // the packet params of the chip are the frame's now, not the receiver's
  return true;
}

// === Events ===

bool RadioSx1262::read_irq_(uint16_t &irq) {
  const uint8_t get[] = {OP_GET_IRQ, NOP, NOP, NOP};
  uint8_t reply[sizeof(get)] = {};
  if (!command_(get, sizeof(get), reply))
    return false;
  irq = static_cast<uint16_t>((reply[2] << BYTE_BITS) | reply[3]);
  const uint8_t clear[] = {OP_CLEAR_IRQ, hi(irq), lo(irq)};
  return irq == 0 || command_(clear, sizeof(clear));
}

void RadioSx1262::handle_edge_(uint32_t t_us) {
  uint16_t irq = 0;
  if (!read_irq_(irq))
    return;
  if (mode_ == Mode::TX) {
    if ((irq & m::IRQ_TX_DONE) != 0)
      finish_tx_(t_us);
    return;
  }
  if (mode_ != Mode::RX)
    return;
  const bool preamble = (irq & m::IRQ_PREAMBLE_DETECTED) != 0;
  const bool sync = (irq & m::IRQ_SYNC_WORD_VALID) != 0;
  const bool done = (irq & m::IRQ_RX_DONE) != 0;
  if (preamble) {
    preamble_us_ = t_us;
    to_core_([&](hal::CoreEvents &events) { events.on_preamble(index_, preamble_us_); });
  }
  // DIO1 rose at the first of the bits: a later one has no edge of its own, so its time is derived.
  if (sync || (done && !in_frame_)) {
    const uint32_t capture_us = core::gfsk::bytes_us(config_.rx_capture_bytes, config_.bitrate_bps);
    if (done) {
      sync_us_ = t_us - capture_us;  // the edge is the end of the capture
    } else if (preamble) {
      sync_us_ = t_us + core::gfsk::bytes_us(config_.sync_len, config_.bitrate_bps);  // a lower bound: see header
    } else {
      sync_us_ = t_us;
    }
    in_frame_ = true;
    const uint32_t deadline =
        core::gfsk::rx_end_deadline_us(sync_us_, config_.rx_capture_bytes, config_.bitrate_bps, m::RX_END_MARGIN_US);
    // No length field on gfsk_raw: the core's rx_min_psdu never applies.
    to_core_([&](hal::CoreEvents &events) { events.on_frame_start(index_, sync_us_, deadline, 0); });
  }
  // The edge is the end of the capture only when RxDone raised it: with the preamble or sync word in the same
  // read, DIO1 rose earlier and this read is just the first time the port looked.
  if (done)
    read_frame_(sync_us_, preamble || sync ? 0 : t_us, !preamble && !sync);
}

void RadioSx1262::read_frame_(uint32_t sync_us, uint32_t end_us, bool has_end) {
  const uint8_t status[] = {OP_GET_RX_BUFFER, NOP, NOP, NOP};
  uint8_t status_reply[sizeof(status)] = {};
  if (!command_(status, sizeof(status), status_reply))
    return;
  const uint8_t start = status_reply[3];  // where the chip put the payload
  uint8_t read[MAX_FRAME] = {OP_READ_BUFFER, start, NOP};
  uint8_t data[MAX_FRAME] = {};
  if (!command_(read, 3U + config_.rx_capture_bytes, data))
    return;
  const uint8_t packet[] = {OP_GET_PACKET_STATUS, NOP, NOP, NOP, NOP};
  uint8_t packet_reply[sizeof(packet)] = {};
  if (!command_(packet, sizeof(packet), packet_reply))
    return;
  hal::RxFrame frame;
  frame.t_sync_us = sync_us;
  frame.end_us = end_us;
  frame.has_end = has_end;
  frame.freq_hz = freq_hz_;
  frame.psdu = data + 3;
  frame.len = config_.rx_capture_bytes;
  frame.rssi_dbm = static_cast<int8_t>(-static_cast<int>(packet_reply[3]) / RSSI_HALF_DB);  // RssiSync
  frame.fcs = bridle::FcsState::NOT_CHECKED;
  in_frame_ = false;
  // The chip fell back to standby at RxDone: listen again before the core hears of the frame, which it
  // answers by waiting for the next one, not by calling receive().
  mode_ = Mode::STANDBY;
  if (!enter_rx_(freq_hz_))
    return;
  to_core_([&](hal::CoreEvents &events) { events.on_frame_end(index_, frame); });
}

void RadioSx1262::finish_tx_(uint32_t end_us) {
  const bool then_rx = tx_.request.then_rx;
  const uint32_t freq_hz = tx_.request.freq_hz;
  tx_pending_ = false;
  mode_ = Mode::STANDBY;  // the fallback mode: the chip is in standby once the frame is out
  if (then_rx) {
    settling_ = true;
    settle_until_us_ = platform_.now_us() + m::POST_TX_SETTLE_US;
    if (!enter_rx_(freq_hz))
      return;
    if (core::is_before(rssi_due_us_, settle_until_us_))
      rssi_due_us_ = settle_until_us_;  // the PA's ramp-down is over before a reading counts
  }
  // The chip has no TX-start edge: the start is when SetTx completed plus the model's start latency, so the
  // reported end - start is a measurement of the chip's airtime (`bench868.py txtime`), not the model's own number.
  const uint32_t start_us = tx_settx_done_us_ + m::RAMP_UP_US;
  to_core_([&](hal::CoreEvents &events) { events.on_tx_frame_done(index_, start_us, end_us); });
}

// === The main loop ===

void RadioSx1262::poll() {
  if (faulted_) {
    // The core may set the radio receiving again after the fault (the port ignores it): a reading asked of it then is
    // answered with the fault, since the core takes no command while a reading is open.
    bool want_rssi = false;
    {
      core::CriticalSection section(platform_);
      want_rssi = rssi_requested_;
      rssi_requested_ = false;
    }
    if (want_rssi)
      to_core_([&](hal::CoreEvents &events) { events.on_radio_fault(index_, fault_code_); });
    return;
  }
  uint32_t t_us = 0;
  while (!faulted_ && bus_.take_dio1_edge(t_us))
    handle_edge_(t_us);
  if (faulted_)
    return;
  const uint32_t now = platform_.now_us();
  if (mode_ == Mode::CCA && core::is_at_or_after(now, cca_due_us_)) {
    finish_cca_();
    return;
  }
  if (mode_ == Mode::TX && core::is_before(tx_deadline_us_, now)) {
    tx_overdue_();
    return;
  }
  if (mode_ == Mode::TX || mode_ == Mode::CCA)
    return;
  if (settling_ && !core::is_at_or_after(now, settle_until_us_))
    return;
  settling_ = false;
  // Once the receiver is trusted the mark follows the clock: on a reception that lasts longer than half the `t_us`
  // wrap (about 36 min) the wrap-safe comparison below would otherwise take the mark for one in the future, and a
  // request would wait for the next wrap.
  if (mode_ == Mode::RX && core::is_at_or_after(now, rssi_due_us_))
    rssi_due_us_ = now;
  // The intent is taken inside a critical section: a timer interrupt may be replacing it.
  Intent intent = Intent::NONE;
  uint32_t intent_freq_hz = 0;
  bool start_tx = false;
  bool want_rssi = false;
  {
    core::CriticalSection section(platform_);
    intent = intent_;
    intent_freq_hz = intent_freq_hz_;
    intent_ = Intent::NONE;
    start_tx = tx_pending_;
    want_rssi = rssi_requested_;
  }
  if (start_tx) {
    if (tx_.request.cca)
      start_cca_();
    else
      start_tx_();
    return;
  }
  if (intent == Intent::RX) {
    enter_rx_(intent_freq_hz);  // stands the chip down first, also when it already receives: a new receive() re-arms
  } else if (intent == Intent::IDLE) {
    rssi_requested_ = false;  // an idle radio has no reading to give; the core never asks it for one
    standby_();
  } else if (want_rssi && mode_ == Mode::RX && core::is_at_or_after(now, rssi_due_us_)) {
    answer_rssi_();
  }
}

void RadioSx1262::answer_rssi_() {
  int8_t dbm = 0;
  if (!read_rssi_now_(dbm))
    return;  // the failed transfer reported a fault, which answers the request
  rssi_requested_ = false;
  to_core_([&](hal::CoreEvents &events) { events.on_rssi(index_, dbm); });
}

}  // namespace kite::ports::sx1262
