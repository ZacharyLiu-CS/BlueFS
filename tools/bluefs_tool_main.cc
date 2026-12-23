//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).

#include <iostream>

#include "tools/bluefs_tool.h"

int main(int argc, char** argv) {
  return bluefs_tool::run(argc, argv, std::cout, std::cerr);
}
