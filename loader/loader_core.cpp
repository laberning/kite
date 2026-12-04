/// @file loader_core.cpp
/// @brief The loader's protocol and update logic (see the header).
/// @ingroup kite_loader

#include "loader_core.h"

#include <cstring>

#include "core/codec/messages.h"
#include "sha256.h"

namespace kite::loader {

namespace {

using bridle::ErrorCode;
using bridle::InfoId;
using bridle::MsgType;

/// The header version of an image this loader accepts (spec §3.3).
constexpr uint8_t kImageHeaderVersion = 1;

/// Length of the ASCII text at @p text, at most @p limit, without any ending 0 or padding.
size_t text_length(const char *text, size_t limit) {
  size_t n = 0;
  while (n < limit && text[n] != '\0')
    n++;
  return n;
}

/// Appends an info TLV that holds ASCII text.
void put_text_tlv(codec::ByteWriter &w, InfoId id, const char *text) {
  const size_t n = text_length(text, AppRecord::kVersionBytes);
  codec::put_tlv(w, static_cast<uint8_t>(id), reinterpret_cast<const uint8_t *>(text), static_cast<uint8_t>(n));
}

/// Appends an info TLV that holds one byte.
void put_u8_tlv(codec::ByteWriter &w, InfoId id, uint8_t value) {
  codec::put_tlv(w, static_cast<uint8_t>(id), &value, 1);
}

/// True when the 32-byte header field @p field (ASCII padded with 0) is the text @p text, byte for byte
/// (spec §3.3: compared as written).
bool field_equals(const uint8_t *field, const char *text) {
  const size_t n = text_length(text, codec::FwBegin::FIELD_BYTES);
  for (size_t i = 0; i < codec::FwBegin::FIELD_BYTES; i++) {
    const uint8_t expected = i < n ? static_cast<uint8_t>(text[i]) : 0;
    if (field[i] != expected)
      return false;
  }
  return true;
}

}  // namespace

// === Replies ===

void LoaderCore::ack_(uint8_t seq, Reply &reply) {
  codec::ByteWriter w(reply.body, sizeof(reply.body));
  codec::encode(codec::Ack{seq}, w);
  reply.type = static_cast<uint8_t>(MsgType::ACK);
  reply.len = w.size();
}

void LoaderCore::error_(uint8_t seq, ErrorCode code, uint16_t detail, Reply &reply) {
  codec::ByteWriter w(reply.body, sizeof(reply.body));
  codec::encode(codec::Error{seq, static_cast<uint8_t>(code), detail, 0}, w);
  reply.type = static_cast<uint8_t>(MsgType::ERROR);
  reply.len = w.size();
}

void LoaderCore::out_of_order_(uint8_t seq, uint32_t expected_offset, Reply &reply) {
  codec::ByteWriter w(reply.body, sizeof(reply.body));
  codec::encode(codec::Error{seq, static_cast<uint8_t>(ErrorCode::OUT_OF_ORDER), 0, expected_offset}, w);
  reply.type = static_cast<uint8_t>(MsgType::ERROR);
  reply.len = w.size();
}

void LoaderCore::flash_fail_(uint8_t seq, FlashFailStage stage, Reply &reply) {
  error_(seq, ErrorCode::FLASH_FAIL, static_cast<uint16_t>(stage), reply);
}

// === State ===

bool LoaderCore::application(AppRecord &record) const {
  AppRecord stored;
  if (!decode_record(flash_.read(layout_.state_origin), stored) || stored.body_bytes == 0 ||
      stored.body_bytes > layout_.app_bytes)
    return false;
  // The record says what the application must hash to; the loader holds the strongest start rule, so it asks flash
  // every time, not only after an update: bytes that changed since (corruption, an application written without a
  // record) never start.
  uint8_t digest[kSha256Bytes];
  hash_application_(stored.body_bytes, digest);
  if (std::memcmp(digest, stored.sha256, kSha256Bytes) != 0)
    return false;
  record = stored;
  return true;
}

bool LoaderCore::application_valid() const {
  AppRecord record;
  return application(record);
}

bool LoaderCore::state_page_erased_() const {
  const uint8_t *page = flash_.read(layout_.state_origin);
  for (size_t i = 0; i < kPageBytes; i++) {
    if (page[i] != kErasedByte)
      return false;
  }
  return true;
}

size_t LoaderCore::build_ready(uint8_t cmd_seq, uint8_t *out, size_t capacity) const {
  codec::ByteWriter w(out, capacity);
  w.u8(cmd_seq);
  w.u8(bridle::LOADER_PROTO_MAJOR);
  w.u8(bridle::LOADER_REVISION);
  put_text_tlv(w, InfoId::FW_VERSION, identity_.version);
  put_text_tlv(w, InfoId::BOARD, identity_.board);
  put_u8_tlv(w, InfoId::RESET_CAUSE, static_cast<uint8_t>(cause_));
  AppRecord record;
  const bool valid = application(record);
  put_u8_tlv(w, InfoId::APP_VALID, valid ? 1 : 0);
  const uint8_t max_reply[2] = {static_cast<uint8_t>(identity_.max_reply_ms),
                                static_cast<uint8_t>(identity_.max_reply_ms >> codec::BITS_PER_BYTE)};
  codec::put_tlv(w, static_cast<uint8_t>(InfoId::MAX_REPLY_MS), max_reply, sizeof(max_reply));
  if (valid) {
    codec::put_tlv(w, static_cast<uint8_t>(InfoId::APP_FW_VERSION), reinterpret_cast<const uint8_t *>(record.version),
                   record.version_len);
    const uint8_t proto[2] = {record.proto_major, record.proto_minor};
    codec::put_tlv(w, static_cast<uint8_t>(InfoId::APP_PROTO), proto, sizeof(proto));
  }
  return w.ok() ? w.size() : 0;
}

// === Commands ===

bool LoaderCore::handle(const codec::Message &message, Reply &reply, Action &action) {
  action = Action::NONE;
  if (message.msg_type >= static_cast<uint8_t>(MsgType::READY))
    return false;  // not a command (spec §3.3)
  if (!bridle::is_loader_command(message.msg_type)) {
    error_(message.seq, ErrorCode::UNKNOWN_TYPE, 0, reply);
    return true;
  }
  switch (static_cast<MsgType>(message.msg_type)) {
    case MsgType::HELLO: {
      codec::EmptyBody body;
      if (!codec::decode(message.body, message.body_len, body)) {
        error_(message.seq, ErrorCode::MALFORMED, 0, reply);
        break;
      }
      reply.type = static_cast<uint8_t>(MsgType::READY);
      reply.len = build_ready(message.seq, reply.body, sizeof(reply.body));
      break;
    }
    case MsgType::FW_BEGIN:
      begin_(message, reply);
      break;
    case MsgType::FW_DATA:
      data_(message, reply);
      break;
    case MsgType::FW_END:
      end_(message, reply, action);
      break;
    case MsgType::LOADER_EXIT:
      exit_(message, reply, action);
      break;
    default:
      error_(message.seq, ErrorCode::UNKNOWN_TYPE, 0, reply);  // is_loader_command() lets nothing else through
      break;
  }
  return true;
}

void LoaderCore::begin_(const codec::Message &message, Reply &reply) {
  codec::FwBegin header;
  if (!codec::decode(message.body, message.body_len, header)) {
    error_(message.seq, ErrorCode::MALFORMED, 0, reply);
    return;
  }
  if (header.header_version != kImageHeaderVersion || header.body_bytes == 0 || header.body_bytes > layout_.app_bytes) {
    error_(message.seq, ErrorCode::BAD_IMAGE, 0, reply);
    return;
  }
  if (!field_equals(header.board, identity_.board)) {
    error_(message.seq, ErrorCode::WRONG_BOARD, 0, reply);
    return;
  }
  // The application becomes invalid, durably, before anything of it is erased or written: an interruption from here on
  // ends in the loader (see the header). An erased page already says so.
  update_ = Update{};
  if (!state_page_erased_() && !flash_.erase_page(layout_.state_origin)) {
    flash_fail_(message.seq, FlashFailStage::ERASE_STATE, reply);
    return;
  }
  update_.active = true;
  update_.body_bytes = header.body_bytes;
  update_.proto_major = header.app_proto_major;
  update_.proto_minor = header.app_proto_minor;
  update_.version_len =
      static_cast<uint8_t>(text_length(reinterpret_cast<const char *>(header.fw_version), codec::FwBegin::FIELD_BYTES));
  for (size_t i = 0; i < update_.version_len; i++)
    update_.version[i] = static_cast<char>(header.fw_version[i]);
  for (size_t i = 0; i < kSha256Bytes; i++)
    update_.sha256[i] = header.sha256[i];
  ack_(message.seq, reply);
}

bool LoaderCore::erase_through_(uint32_t end) {
  while (update_.erased_end < end) {
    if (!flash_.erase_page(layout_.app_origin + update_.erased_end))
      return false;
    update_.erased_end += kPageBytes;
  }
  return true;
}

bool LoaderCore::store_words_(uint32_t offset, const uint8_t *words, size_t length, FlashFailStage &failed) {
  if (!erase_through_(offset + static_cast<uint32_t>(length))) {
    failed = FlashFailStage::ERASE_APPLICATION;
    return false;
  }
  if (!flash_.write_words(layout_.app_origin + offset, words, length)) {
    failed = FlashFailStage::WRITE_APPLICATION;
    return false;
  }
  return true;
}

void LoaderCore::data_(const codec::Message &message, Reply &reply) {
  codec::FwData chunk;
  if (!codec::decode(message.body, message.body_len, chunk)) {
    error_(message.seq, ErrorCode::MALFORMED, 0, reply);
    return;
  }
  if (chunk.data_len == 0 || chunk.data_len > bridle::FW_DATA_MAX_BYTES) {
    error_(message.seq, ErrorCode::OUT_OF_RANGE, bridle::field::fw_data::DATA, reply);
    return;
  }
  const uint32_t length = static_cast<uint32_t>(chunk.data_len);
  if (!update_.active) {
    out_of_order_(message.seq, 0, reply);
    return;
  }
  if (update_.has_last && chunk.offset == update_.last_offset && length == update_.last_len) {
    ack_(message.seq, reply);  // the host lost the reply: acknowledged again, not written again
    return;
  }
  if (chunk.offset != update_.next_offset) {
    out_of_order_(message.seq, update_.next_offset, reply);
    return;
  }
  if (length > update_.body_bytes - chunk.offset) {  // body_bytes >= next_offset always holds
    error_(message.seq, ErrorCode::OUT_OF_RANGE, bridle::field::fw_data::DATA, reply);
    return;
  }
  // The bytes owed to the word the last chunk left open, then this chunk: whole words go to flash, the rest waits.
  uint8_t words[kWordBytes + bridle::FW_DATA_MAX_BYTES];
  size_t have = 0;
  for (size_t i = 0; i < update_.tail_len; i++)
    words[have++] = update_.tail[i];
  for (size_t i = 0; i < chunk.data_len; i++)
    words[have++] = chunk.data[i];
  const size_t whole = have - have % kWordBytes;
  const uint32_t first_word = update_.next_offset - static_cast<uint32_t>(update_.tail_len);
  FlashFailStage failed = FlashFailStage::WRITE_APPLICATION;
  if (whole != 0 && !store_words_(first_word, words, whole, failed)) {
    update_.active = false;  // the update is over; the application stays invalid
    flash_fail_(message.seq, failed, reply);
    return;
  }
  update_.tail_len = have - whole;
  for (size_t i = 0; i < update_.tail_len; i++)
    update_.tail[i] = words[whole + i];
  update_.next_offset += length;
  update_.has_last = true;
  update_.last_offset = chunk.offset;
  update_.last_len = chunk.data_len;
  ack_(message.seq, reply);
}

void LoaderCore::hash_application_(uint32_t length, uint8_t *digest) const {
  // Fed in pieces that fit the stack; the flash is read through the address space, so this reads what is really there.
  constexpr uint32_t kPiece = 256;
  Sha256 sha;
  const uint8_t *app = flash_.read(layout_.app_origin);
  for (uint32_t at = 0; at < length; at += kPiece)
    sha.update(app + at, length - at < kPiece ? length - at : kPiece);
  sha.finish(digest);
}

void LoaderCore::end_(const codec::Message &message, Reply &reply, Action &action) {
  codec::EmptyBody body;
  if (!codec::decode(message.body, message.body_len, body)) {
    error_(message.seq, ErrorCode::MALFORMED, 0, reply);
    return;
  }
  if (!update_.active || update_.next_offset != update_.body_bytes) {
    out_of_order_(message.seq, update_.active ? update_.next_offset : 0, reply);
    return;
  }
  FlashFailStage failed = FlashFailStage::WRITE_APPLICATION;
  if (update_.tail_len != 0) {
    // The last bytes do not fill a word: the rest of it stays erased, as it would be had the image been longer.
    uint8_t word[kWordBytes];
    for (size_t i = 0; i < kWordBytes; i++)
      word[i] = i < update_.tail_len ? update_.tail[i] : kErasedByte;
    if (!store_words_(update_.body_bytes - static_cast<uint32_t>(update_.tail_len), word, kWordBytes, failed)) {
      update_.active = false;
      flash_fail_(message.seq, failed, reply);
      return;
    }
    update_.tail_len = 0;
  }
  uint8_t digest[kSha256Bytes];
  hash_application_(update_.body_bytes, digest);
  bool match = true;
  for (size_t i = 0; i < kSha256Bytes; i++)
    match = match && digest[i] == update_.sha256[i];
  if (!match) {
    update_.active = false;  // the update is over; the application stays invalid and a new fw_begin starts again
    error_(message.seq, ErrorCode::BAD_HASH, 0, reply);
    return;
  }
  AppRecord record;
  record.body_bytes = update_.body_bytes;
  record.proto_major = update_.proto_major;
  record.proto_minor = update_.proto_minor;
  record.version_len = update_.version_len;
  for (size_t i = 0; i < update_.version_len; i++)
    record.version[i] = update_.version[i];
  for (size_t i = 0; i < kSha256Bytes; i++)
    record.sha256[i] = update_.sha256[i];
  uint8_t bytes[kRecordBytes];
  encode_record(record, bytes);
  update_.active = false;
  if (!flash_.write_words(layout_.state_origin, bytes, kRecordBytes)) {
    flash_fail_(message.seq, FlashFailStage::WRITE_RECORD, reply);
    return;
  }
  ack_(message.seq, reply);
  action = Action::START_APPLICATION;
}

void LoaderCore::exit_(const codec::Message &message, Reply &reply, Action &action) {
  codec::EmptyBody body;
  if (!codec::decode(message.body, message.body_len, body)) {
    error_(message.seq, ErrorCode::MALFORMED, 0, reply);
    return;
  }
  if (!application_valid()) {
    error_(message.seq, ErrorCode::NO_APP, 0, reply);
    return;
  }
  ack_(message.seq, reply);
  action = Action::START_APPLICATION;
}

}  // namespace kite::loader
