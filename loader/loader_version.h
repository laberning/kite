#pragma once

/// @file loader_version.h
/// @brief The loader's own version: the `fw_version` of its `ready`.
/// @ingroup kite_loader
///
/// The loader never changes once it is on a board, so its version is not the version of the Kite release that installed
/// it. It is a plain semantic version kept here and nowhere else, and it is raised only when the loader's code changes
/// (a bug fix: patch; a new behaviour of the loader: minor; a changed rule: major). `scripts/loader_version_test.py`
/// ties it to a hash of the loader's sources and layout, so a change to the loader without a new version fails the
/// script test.

namespace kite::loader {

/// The loader's version, ASCII, at most 32 bytes (the `fw_version` bound of the protocol).
static constexpr const char *kLoaderVersion = "1.0.0";

}  // namespace kite::loader
