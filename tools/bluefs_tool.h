//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).
//
// bluefs-tool: the commands that Ceph's ceph-bluestore-tool and its admin
// socket offer for BlueFS, run on a BlueFS volume of this module. See
// tools/bluefs_tool.cc for what each command does.

#pragma once

#include <iosfwd>

namespace bluefs_tool {

// Runs one command. Returns the process exit status: 0 on success, 1 when
// the command failed, 2 for a malformed command line.
int run(int argc, const char* const* argv, std::ostream& out, std::ostream& err);

}  // namespace bluefs_tool
