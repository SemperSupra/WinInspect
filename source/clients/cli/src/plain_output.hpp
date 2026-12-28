#pragma once

#include <ostream>
#include <string>
#include "wininspect/tinyjson.hpp"

namespace wininspect_cli {
// A linear labelled representation for narration and narrow terminals. Never
// render received terminal escape/control characters as commands or cursor moves.
inline void print_plain(std::ostream& out, const wininspect::json::Value& value,
                        int indent = 0) {
  const std::string pad(static_cast<std::size_t>(indent), ' ');
  if (value.is_obj()) {
    const auto& object = value.as_obj();
    if (object.empty()) { out << pad << "Empty object\n"; return; }
    for (const auto& item : object) {
      out << pad << wininspect::json::dumps(wininspect::json::Value(item.first)) << ":";
      if (item.second.is_obj() || item.second.is_arr()) {
        out << "\n";
        print_plain(out, item.second, indent + 2);
      } else {
        out << " " << wininspect::json::dumps(item.second) << "\n";
      }
    }
  } else if (value.is_arr()) {
    const auto& array = value.as_arr();
    if (array.empty()) { out << pad << "No items\n"; return; }
    for (std::size_t i = 0; i < array.size(); ++i) {
      out << pad << "Item " << i + 1 << " of " << array.size() << ":\n";
      print_plain(out, array[i], indent + 2);
    }
  } else {
    out << pad << wininspect::json::dumps(value) << "\n";
  }
}
} // namespace wininspect_cli
