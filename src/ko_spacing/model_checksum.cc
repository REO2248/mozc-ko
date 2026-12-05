#include "ko_spacing/model_checksum.h"

#include <cstdint>
#include <string_view>

namespace mozc::ko_spacing::internal {

bool HasExpectedModelChecksum(std::string_view model) {
  // 64-bit FNV-1a. Update the pin only when regenerating model.bin.
  uint64_t hash = 0xcbf29ce484222325ULL;
  for (unsigned char byte : model) {
    hash = (hash ^ byte) * 0x100000001b3ULL;
  }
  return hash == 0xc285102f8c9aadf3ULL;
}

}  // namespace mozc::ko_spacing::internal
