// Copyright 2026, mozc-ko contributors.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of the copyright holders nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// Runs the keystroke -> expected output cases carried by a layout file
// (Layout.test). Lives in the library so a tool can check user layouts too.

#ifndef MOZC_HANGUL_TEST_CASE_RUNNER_H_
#define MOZC_HANGUL_TEST_CASE_RUNNER_H_

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "hangul/layout.h"

namespace mozc::hangul {

// Expands the expectation notation of one side of a step: "–" is empty, "␠"
// a space, "{Lㅎ,Tㄴ}" the role-wise jamo with fillers; other text is kept.
absl::StatusOr<std::string> ExpandExpectation(std::string_view text);

// Runs `test` on a fresh engine. Returns "" on success, else a message that
// shows the expected and the actual steps.
std::string RunTestCase(std::shared_ptr<const CompiledLayout> layout,
                        const TestCase& test);

// Runs every case of `layout`; returns one message per failing case.
std::vector<std::string> RunLayoutTests(
    std::shared_ptr<const CompiledLayout> layout);

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_TEST_CASE_RUNNER_H_
