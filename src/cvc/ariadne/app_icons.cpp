// Ariadne application icons -- see app_icons.h.
#include <cctype>
#include <cvc/ariadne/app_icons.h>
#include <filesystem>

namespace cvc {
namespace ariadne {

const AppIcon *choose_icon(const std::vector<AppIcon> &icons, int px) {
  const AppIcon *fits = nullptr;    // the smallest at least px
  const AppIcon *largest = nullptr; // else the largest
  const AppIcon *unsized = nullptr; // else the first whose size is not said
  for (const AppIcon &i : icons) {
    if (i.src.empty())
      continue;
    if (i.size <= 0) {
      if (!unsized)
        unsized = &i;
      continue;
    }
    if (i.size >= px && (!fits || i.size < fits->size))
      fits = &i;
    if (!largest || i.size > largest->size)
      largest = &i;
  }
  return fits ? fits : largest ? largest : unsized;
}

std::string icon_uri(const std::string &src, const std::string &base_dir) {
  if (src.empty() || src.find("://") != std::string::npos || src.rfind("state:", 0) == 0)
    return src;
  namespace fs = std::filesystem;
  fs::path p(src);
  if (p.is_relative() && !base_dir.empty())
    p = fs::path(base_dir) / p;
  std::error_code ec;
  if (p.is_relative()) // no directory to read it against: the working directory's
    p = fs::absolute(p, ec);
  std::string path = p.lexically_normal().generic_string();
  return "file://" + path;
}

std::string icon_letter(const std::string &name) {
  for (std::size_t i = 0; i < name.size(); ++i) {
    const auto c = static_cast<unsigned char>(name[i]);
    if (c < 0x80) {
      if (std::isalnum(c))
        return std::string(1, static_cast<char>(std::toupper(c)));
      continue;
    }
    if ((c & 0xC0) == 0x80) // a stray continuation byte
      continue;
    const std::size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2; // the sequence it starts
    return name.substr(i, n);
  }
  return std::string();
}

} // namespace ariadne
} // namespace cvc
