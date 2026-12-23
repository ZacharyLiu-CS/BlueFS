//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// Structured output for the BlueFS port: the part of Ceph's
// common/Formatter.h that the ported dump functions use.

#pragma once

// The pragmas keep it warning-free under RocksDB's warning flags:
// -Wshadow for constructor parameters named like the members they initialise,
// -Wdeprecated-copy for a Ceph type with a copy constructor but no copy
// assignment, -Wunused-parameter for the parameters an interface defines
// that are not used here, and -Wimplicit-fallthrough for switch statements
// that deliberately fall through.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wdeprecated-copy"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif

#include <cstdint>
#include <memory>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

#include "../include/buffer_fwd.h"

namespace ceph {

class Formatter {
 public:
  virtual ~Formatter() = default;

  virtual void flush(std::ostream& os) = 0;
  virtual void flush(ceph::buffer::list& bl) = 0;

  virtual void open_object_section(const std::string& name) = 0;
  virtual void open_array_section(const std::string& name) = 0;
  virtual void close_section() = 0;

  virtual void dump_string(const std::string& name, const std::string& s) = 0;
  virtual void dump_unsigned(const std::string& name, uint64_t u) = 0;
  virtual void dump_int(const std::string& name, int64_t u) = 0;
  virtual void dump_float(const std::string& name, double d) = 0;
  virtual void dump_null(const std::string& name) = 0;

  // Returns a stream that the value of `name` is written to. The value is
  // complete when the next Formatter call is made.
  virtual std::ostream& dump_stream(const std::string& name) = 0;

  template <typename T>
  void dump_object(const std::string& name, const T& value) {
    dump_stream(name) << value;
  }

  // Returns a formatter of the given type; "json" is supported.
  static std::unique_ptr<Formatter> create(const std::string& type);

 protected:
  Formatter() = default;
};

class JSONFormatter : public Formatter {
 public:
  // `pretty` selects the indented output of Ceph's JSONFormatter; the port
  // always writes compact JSON.
  explicit JSONFormatter(bool pretty = false);
  ~JSONFormatter() override;

  void flush(std::ostream& os) override;
  void flush(ceph::buffer::list& bl) override;

  void open_object_section(const std::string& name) override;
  void open_array_section(const std::string& name) override;
  void close_section() override;

  void dump_string(const std::string& name, const std::string& s) override;
  void dump_unsigned(const std::string& name, uint64_t u) override;
  void dump_int(const std::string& name, int64_t u) override;
  void dump_float(const std::string& name, double d) override;
  void dump_null(const std::string& name) override;
  std::ostream& dump_stream(const std::string& name) override;

 private:
  enum class section_type { object, array };

  void print_name(const std::string& name);
  void print_comma();
  // Finishes a value started by dump_stream(), if there is one.
  void finish_pending();

  std::string buf;
  // Stack of the open sections.
  std::vector<section_type> stack;
  // Whether the current section already contains an element.
  std::vector<bool> has_element;
  std::string pending_name;
  std::stringstream pending;
  bool pending_open = false;
};

}  // namespace ceph

// Ceph code names the class unqualified.
using ceph::Formatter;

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
