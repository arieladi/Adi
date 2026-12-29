// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/op_transaction_resources.hpp"
#include "adi/store_rows.hpp"
#include <span>
namespace adi {
struct DeviceRemoteReference {
    std::int64_t id=0,port=0;
    std::string host,protocol;
    friend bool operator==(const DeviceRemoteReference&,const DeviceRemoteReference&)=default;
};
struct DeviceCopy {
    bool ok=false;
    std::string error,sourceFile;
    Payload insert;
    std::optional<rows::PluginRef> reference;
    std::optional<DeviceRemoteReference> remoteHost;
    bool hasNestedChains=false;
    /// Owned live role bytes that may have no corresponding row in the source.
    std::vector<OpStateBlob> stateBlobs;
    std::string infoText{};
    // A live rack switch can differ from the stored one until the next edit.
    std::optional<bool> rackAutoSelect{};
};
/// Stored state on this connection's owner, off the callback. Uses the same
/// settings capture as device.remove, without copying its same-identity Undo image.
[[nodiscard]] DeviceCopy readDeviceCopy(Store&,std::int64_t);
struct PreparedDevicePaste {
    bool ok=false;
    std::string error,sourceFile;
    std::vector<OpRequest> requests;
    CommitOptions options;
    std::int64_t chainId = 0; // selected existing or staged destination chain
};
/// Same-project copy. A null before appends; otherwise insert before that
/// device in the given chain. All IDs/order moves are captured in preparation.
/// Nested rack images and cross-project state/ref import are separate work.
[[nodiscard]] PreparedDevicePaste prepareDevicePaste(Store&,const DeviceCopy&,
    std::int64_t newId,std::int64_t chain,std::optional<std::int64_t> before={});
/// Paste an ordered block. Each copy gets its corresponding fresh ID and all
/// devices share one legal placement and one captured transaction.
[[nodiscard]] PreparedDevicePaste prepareDevicePaste(Store&, std::span<const DeviceCopy>,
    std::span<const std::int64_t> newIds, std::int64_t chain, std::optional<std::int64_t> before = {});
/// Append on a track: use its first top-level chain (ord,id), or stage a new
/// chain before the device in the same undo step. Preparation writes no rows.
/// The complete packet is sealed with destination/head guards; submit it intact
/// through commitDevicePaste or the ordinary journal, without an appended op.
[[nodiscard]] PreparedDevicePaste
prepareDevicePasteForTrack(Store &, const DeviceCopy &, std::int64_t newId, std::int64_t track);
[[nodiscard]] PreparedDevicePaste prepareDevicePasteForTrack(Store &, std::span<const DeviceCopy>,
    std::span<const std::int64_t> newIds, std::int64_t track);
[[nodiscard]] CommitResult commitDevicePaste(Store&,const PreparedDevicePaste&,Actor=Actor::User);
}
