/// @file loader.cpp
/// @brief The loader on a link (see the header).
/// @ingroup kite_loader

#include "loader.h"

namespace kite::loader {

void Loader::stage_(uint8_t type, const uint8_t *body, size_t length) {
  out_len_ = codec::encode_link_frame(type, counter_++, body, length, out_, sizeof(out_));
  out_pos_ = 0;
}

void Loader::flush_() {
  if (out_len_ == 0)
    return;
  out_pos_ += link_.write(out_ + out_pos_, out_len_ - out_pos_);
  if (out_pos_ == out_len_)
    out_len_ = 0;
}

void Loader::start() {
  uint8_t body[codec::MAX_BODY];
  const size_t length = core_.build_ready(0, body, sizeof(body));
  stage_(static_cast<uint8_t>(bridle::MsgType::READY), body, length);
  flush_();
}

void Loader::dispatch_() {
  LoaderCore::Reply reply;
  LoaderCore::Action action = LoaderCore::Action::NONE;
  if (!core_.handle(deframer_.message(), reply, action))
    return;
  stage_(reply.type, reply.body, reply.len);
  start_pending_ = action == LoaderCore::Action::START_APPLICATION;
  flush_();
}

void Loader::poll() {
  flush_();
  while (out_len_ == 0 && !start_pending_) {
    if (in_pos_ == in_len_) {
      in_len_ = link_.read(in_, sizeof(in_));
      in_pos_ = 0;
      if (in_len_ == 0)
        return;
    }
    if (deframer_.feed(in_[in_pos_++]) == codec::Deframer::Result::MESSAGE)
      dispatch_();
  }
}

}  // namespace kite::loader
