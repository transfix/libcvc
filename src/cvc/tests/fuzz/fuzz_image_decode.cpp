// Fuzz the image decoders (fuzz_harness.h): a picture's bytes as the Runtime's image cache decodes
// them (media.cpp: decode_image_animation under the cache's limits), and the still decode. The
// sandbox lets a document show only PNG and JPEG (by their signature), but every decoder
// decode_image dispatches to is fuzzed: the launcher's documents reach them all.

#include "fuzz_harness.h"

#include <cvc/core/app.h>
#include <cvc/image/image.h>
#include <cvc/image/image_decode.h>
#include <cvc/image/image_encode.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  cvc::image_decode_limits lim;
  lim.max_side = 2048; // the fuzzer's memory, not the cache's: a header may claim anything
  lim.max_pixels = 4u * 1000u * 1000u;
  std::string why;
  (void)cvc::decode_image(data, size, lim, &why);
  (void)cvc::decode_image_animation(data, size, lim, &why, 16, 64u * 1024u * 1024u);
  (void)cvc::sniff_image_format(data, size);
  return 0;
}

// A small RGBA picture as PNG, and as JPEG (written through the app's image writer).
std::vector<std::string> cvc_fuzz_seeds() {
  cvc::image img(8, 6, cvc::image::pixel_format::RGBA);
  std::vector<std::uint8_t> px(8 * 6 * 4);
  for (std::size_t i = 0; i < px.size(); ++i)
    px[i] = static_cast<std::uint8_t>(i * 37);
  img = cvc::image(8, 6, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8, px.data());
  std::vector<std::string> out{cvc::encode_png(img)};
  try {
    cvc::app app;
    const std::filesystem::path jpg =
        std::filesystem::temp_directory_path() / "cvc_fuzz_image_seed.jpg";
    cvc::write_image(app, img.converted(cvc::image::pixel_format::RGB, cvc::image::data_type::u8),
                     jpg.string());
    std::ifstream in(jpg, std::ios::binary);
    out.emplace_back(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    std::filesystem::remove(jpg, ec);
  } catch (const std::exception &) {
  }
  return out;
}
