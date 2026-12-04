#pragma once

/// @file start_rule.h
/// @brief What the loader does after a reset: start the application, or stay and serve the update protocol.
/// @ingroup kite_loader

namespace kite::loader {

/// What the loader runs after a reset.
enum class StartDecision {
  APPLICATION,  ///< Hand over to the stored application.
  LOADER,       ///< Stay in loader mode: answer the host until it updates or starts the application.
};

/// The start rule (spec §3.3). A co-processor that holds no valid application starts in the loader after every reset
/// and never starts an application that is not valid. One that holds a valid application starts it, and enters the
/// loader only when the application asked for it with `enter_loader`.
/// @param loader_requested the application left the request across the reset (`enter_loader`).
/// @param application_valid the state page holds a complete record and the stored application hashes to it
/// (LoaderCore::application_valid()).
[[nodiscard]] constexpr StartDecision decide_start(bool loader_requested, bool application_valid) {
  return application_valid && !loader_requested ? StartDecision::APPLICATION : StartDecision::LOADER;
}

/// The start rule of a board, which also looks at the application's first words: an application whose hash matched
/// but whose vector table is not a program for this chip (app_image.h) is never started, so the loader keeps
/// answering instead of jumping into the unknown. The loader then waits for a new update, as it does with no valid
/// application.
/// @param application_startable the application's header passes is_startable().
[[nodiscard]] constexpr StartDecision decide_boot(bool loader_requested, bool application_valid,
                                                  bool application_startable) {
  return application_startable ? decide_start(loader_requested, application_valid) : StartDecision::LOADER;
}

}  // namespace kite::loader
