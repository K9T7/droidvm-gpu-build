/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

bool translate_compute_tokens(const uint32_t *tokens, uint32_t count, std::vector<uint32_t> &spirv);
bool translate_dxbc(const uint32_t *container, size_t words, std::vector<uint32_t> &spirv);
