// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/publication_receipt.hpp"

namespace adi::render {
struct Result;
namespace detail {
// Publish a closed export file with the usual folded-name collision check.
// The caller retains the receipt until every delivery is accepted.
void publishOutput(const std::filesystem::path& stage, Result&, media::PublicationReceipt&,
                   media::PublicationReceiptHooks, const char* collisionMessage);
} // namespace detail
} // namespace adi::render
