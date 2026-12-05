/// @file main.cpp
/// @brief `kite-sim`: the simulated co-processor as a program the conformance runner drives
/// over the control channel of spec §11.1.
///
///     kite-sim --control-fd-in N --control-fd-out M [--link2-fd-in K] [--trace FILE] [--loader-links uart|none]
///
/// The runner opens the pipes. Bridle messages to the co-processor arrive on stdin (link 0) and on
/// K (link 1); what it writes comes back on M as stamped `frame` lines. FILE receives every message
/// of link 0 in the trace format of spec §12.1. The loader serves link 0 (`--loader-links uart`, the default) or no
/// link (`none`), in which case a run over link 0 meets what a run over the USB port of a board meets.
/// @ingroup kite_sim

#include "sim/control.h"

#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>

namespace {

using kite::sim::Control;
using kite::sim::SimDevice;
using kite::sim::Trace;

/// A file descriptor option that was not given.
constexpr int NO_FD = -1;

/// What the command line asked for.
struct Options {
  int control_in{NO_FD};      ///< Requests are read from this descriptor.
  int control_out{NO_FD};     ///< Replies are written to this descriptor.
  int link2_in{NO_FD};        ///< Bytes for link 1 arrive on this descriptor, if any.
  std::string trace;          ///< Trace file, or empty.
  bool loader_on_uart{true};  ///< The loader serves link 0 (`--loader-links uart`); false for `none`.
};

/// A descriptor number from @p text, or NO_FD when it is not one.
int parse_fd(const char *text) {
  char *end = nullptr;
  const long value = std::strtol(text, &end, 10);
  return (*end != '\0' || value < 0 || value > 1023) ? NO_FD : static_cast<int>(value);
}

/// Reads the command line. @return false after printing why not.
bool parse_args(int argc, char **argv, Options &options) {
  for (int i = 1; i < argc; i++) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--control-fd-in" && has_value) {
      options.control_in = parse_fd(argv[++i]);
    } else if (arg == "--control-fd-out" && has_value) {
      options.control_out = parse_fd(argv[++i]);
    } else if (arg == "--link2-fd-in" && has_value) {
      options.link2_in = parse_fd(argv[++i]);
    } else if (arg == "--trace" && has_value) {
      options.trace = argv[++i];
    } else if (arg == "--loader-links" && has_value &&
               (std::strcmp(argv[i + 1], "uart") == 0 || std::strcmp(argv[i + 1], "none") == 0)) {
      options.loader_on_uart = std::strcmp(argv[++i], "uart") == 0;
    } else {
      std::fprintf(stderr, "kite-sim: cannot use \"%s\"\n", arg.c_str());
      return false;
    }
  }
  if (options.control_in == NO_FD || options.control_out == NO_FD) {
    std::fprintf(stderr, "usage: kite-sim --control-fd-in N --control-fd-out M [--link2-fd-in K] [--trace FILE] "
                         "[--loader-links uart|none]\n"
                         "the simulator is driven over its control channel only (spec §11.1)\n");
    return false;
  }
  return true;
}

/// Writes all of @p text to @p fd.
void write_all(int fd, const std::string &text) {
  size_t done = 0;
  while (done < text.size()) {
    const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      std::exit(1);  // the runner is gone
    done += static_cast<size_t>(n);
  }
}

/// Moves whatever the host has written to @p fd (without waiting) into @p control as link @p link.
void take_host_bytes(int fd, size_t link, Control &control) {
  if (fd == NO_FD)
    return;
  uint8_t buffer[4096];
  while (true) {
    pollfd waiting{fd, POLLIN, 0};
    if (::poll(&waiting, 1, 0) <= 0 || (waiting.revents & POLLIN) == 0)
      return;
    const ssize_t n = ::read(fd, buffer, sizeof(buffer));
    if (n <= 0)
      return;
    control.host_bytes(link, buffer, static_cast<size_t>(n));
  }
}

}  // namespace

int main(int argc, char **argv) {
  Options options;
  if (!parse_args(argc, argv, options))
    return 2;
  std::ofstream trace_file;
  std::unique_ptr<Trace> trace;
  if (!options.trace.empty()) {
    trace_file.open(options.trace);
    if (!trace_file) {
      std::fprintf(stderr, "kite-sim: cannot write %s\n", options.trace.c_str());
      return 2;
    }
    trace = std::make_unique<Trace>(trace_file);
  }
  SimDevice device(options.loader_on_uart);
  Control control(device, trace.get());
  std::string pending;
  char buffer[4096];
  while (true) {
    const size_t newline = pending.find('\n');
    if (newline == std::string::npos) {
      const ssize_t n = ::read(options.control_in, buffer, sizeof(buffer));
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        return 0;  // the runner closed the channel
      pending.append(buffer, static_cast<size_t>(n));
      continue;
    }
    const std::string line = pending.substr(0, newline);
    pending.erase(0, newline + 1);
    // The runner wrote the link bytes before this request, so they are in the pipes by now.
    take_host_bytes(STDIN_FILENO, 0, control);
    take_host_bytes(options.link2_in, 1, control);
    std::string reply;
    for (const std::string &out : control.handle(line))
      reply += out + "\n";
    write_all(options.control_out, reply);
  }
}
