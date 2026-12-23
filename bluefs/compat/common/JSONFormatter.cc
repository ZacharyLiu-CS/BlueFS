//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// JSON output for the BlueFS port.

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

#include "Formatter.h"

#include <cassert>

#include "../include/buffer.h"

#include <cmath>
#include <cstdio>

namespace ceph {

JSONFormatter::JSONFormatter(bool pretty) { (void)pretty; }

JSONFormatter::~JSONFormatter() = default;

void JSONFormatter::flush(std::ostream& os) { os << buf; }

void JSONFormatter::flush(ceph::buffer::list& bl) { bl.append(buf); }

void JSONFormatter::print_comma() {
  if (stack.empty()) {
    return;
  }
  if (has_element.back()) {
    buf += ",";
  }
  has_element.back() = true;
}

void JSONFormatter::print_name(const std::string& name) {
  if (name.empty()) {
    return;
  }
  buf += "\"";
  for (char c : name) {
    switch (c) {
      case '"':
        buf += "\\\"";
        break;
      case '\\':
        buf += "\\\\";
        break;
      case '\n':
        buf += "\\n";
        break;
      case '\t':
        buf += "\\t";
        break;
      case '\r':
        buf += "\\r";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char escaped[7];
          std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
          buf += escaped;
        } else {
          buf += c;
        }
    }
  }
  buf += "\":";
}

void JSONFormatter::finish_pending() {
  if (!pending_open) {
    return;
  }
  pending_open = false;
  print_comma();
  print_name(pending_name);
  buf += "\"";
  buf += pending.str();
  buf += "\"";
  pending.str("");
  pending.clear();
}

void JSONFormatter::open_object_section(const std::string& name) {
  finish_pending();
  print_comma();
  print_name(name);
  buf += "{";
  stack.push_back(section_type::object);
  has_element.push_back(false);
}

void JSONFormatter::open_array_section(const std::string& name) {
  finish_pending();
  print_comma();
  print_name(name);
  buf += "[";
  stack.push_back(section_type::array);
  has_element.push_back(false);
}

void JSONFormatter::close_section() {
  finish_pending();
  ceph_assert(!stack.empty());
  buf += stack.back() == section_type::object ? "}" : "]";
  stack.pop_back();
  has_element.pop_back();
}

void JSONFormatter::dump_string(const std::string& name, const std::string& value) {
  finish_pending();
  print_comma();
  print_name(name);
  buf += "\"";
  for (char c : value) {
    switch (c) {
      case '"':
        buf += "\\\"";
        break;
      case '\\':
        buf += "\\\\";
        break;
      case '\n':
        buf += "\\n";
        break;
      case '\t':
        buf += "\\t";
        break;
      case '\r':
        buf += "\\r";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char escaped[7];
          std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
          buf += escaped;
        } else {
          buf += c;
        }
    }
  }
  buf += "\"";
}

void JSONFormatter::dump_unsigned(const std::string& name, uint64_t u) {
  finish_pending();
  print_comma();
  print_name(name);
  buf += std::to_string(u);
}

void JSONFormatter::dump_int(const std::string& name, int64_t u) {
  finish_pending();
  print_comma();
  print_name(name);
  buf += std::to_string(u);
}

void JSONFormatter::dump_float(const std::string& name, double d) {
  finish_pending();
  print_comma();
  print_name(name);
  if (std::isnan(d)) {
    buf += "\"NaN\"";
  } else if (std::isinf(d)) {
    buf += d < 0 ? "\"-Inf\"" : "\"Inf\"";
  } else {
    char formatted[64];
    std::snprintf(formatted, sizeof(formatted), "%g", d);
    buf += formatted;
  }
}

void JSONFormatter::dump_null(const std::string& name) {
  finish_pending();
  print_comma();
  print_name(name);
  buf += "null";
}

std::ostream& JSONFormatter::dump_stream(const std::string& name) {
  finish_pending();
  pending_name = name;
  pending_open = true;
  return pending;
}

std::unique_ptr<Formatter> Formatter::create(const std::string& type) {
  if (type == "json") {
    return std::make_unique<JSONFormatter>();
  }
  return nullptr;
}

}  // namespace ceph

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
