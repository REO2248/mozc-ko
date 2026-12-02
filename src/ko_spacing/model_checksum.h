#ifndef MOZC_KO_SPACING_MODEL_CHECKSUM_H_
#define MOZC_KO_SPACING_MODEL_CHECKSUM_H_

#include <string_view>

namespace mozc::ko_spacing::internal {

// Checks the bytes of the pinned model, including the serialized bias and
// transitions. This check detects corruption of an already embedded model.
bool HasExpectedModelChecksum(std::string_view model);

}  // namespace mozc::ko_spacing::internal

#endif  // MOZC_KO_SPACING_MODEL_CHECKSUM_H_
