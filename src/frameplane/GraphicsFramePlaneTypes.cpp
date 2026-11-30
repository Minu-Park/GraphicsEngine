#include "frameplane/GraphicsFramePlaneTypes.h"

namespace GraphicsFramePlane {

const char* endReasonName(const GraphicsSessionEndReason reason) noexcept
{
    switch (reason) {
    case GraphicsSessionEndReason::CleanGoodbye: return "CleanGoodbye";
    case GraphicsSessionEndReason::LeftoverLeases: return "LeftoverLeases";
    case GraphicsSessionEndReason::PeerClosed: return "PeerClosed";
    case GraphicsSessionEndReason::ChannelError: return "ChannelError";
    case GraphicsSessionEndReason::ProtocolError: return "ProtocolError";
    case GraphicsSessionEndReason::LocalClose: return "LocalClose";
    case GraphicsSessionEndReason::Shutdown: return "Shutdown";
    case GraphicsSessionEndReason::MappingFailed: return "MappingFailed";
    }
    return "Unknown";
}

const char* protocolErrorName(const GraphicsProtocolError error) noexcept
{
    switch (error) {
    case GraphicsProtocolError::None: return "None";
    case GraphicsProtocolError::UnexpectedMessage: return "UnexpectedMessage";
    case GraphicsProtocolError::UnknownMessageType: return "UnknownMessageType";
    case GraphicsProtocolError::MalformedMessage: return "MalformedMessage";
    case GraphicsProtocolError::UnsolicitedDescriptor: return "UnsolicitedDescriptor";
    case GraphicsProtocolError::MissingDescriptor: return "MissingDescriptor";
    case GraphicsProtocolError::UnknownLease: return "UnknownLease";
    case GraphicsProtocolError::LeaseMismatch: return "LeaseMismatch";
    case GraphicsProtocolError::DuplicateLease: return "DuplicateLease";
    case GraphicsProtocolError::PublishRejected: return "PublishRejected";
    case GraphicsProtocolError::StorageIndexOutOfRange: return "StorageIndexOutOfRange";
    case GraphicsProtocolError::FrameDecodeFailed: return "FrameDecodeFailed";
    case GraphicsProtocolError::ReleaseRejected: return "ReleaseRejected";
    case GraphicsProtocolError::UnknownBacking: return "UnknownBacking";
    case GraphicsProtocolError::InstallRejected: return "InstallRejected";
    case GraphicsProtocolError::GrantRejected: return "GrantRejected";
    case GraphicsProtocolError::OutboundStateViolation: return "OutboundStateViolation";
    case GraphicsProtocolError::RouteTooLarge: return "RouteTooLarge";
    case GraphicsProtocolError::InvalidBatch: return "InvalidBatch";
    case GraphicsProtocolError::StorageRoleMismatch: return "StorageRoleMismatch";
    case GraphicsProtocolError::ReaderReferenceRejected: return "ReaderReferenceRejected";
    case GraphicsProtocolError::ReferenceOutsideOffer: return "ReferenceOutsideOffer";
    case GraphicsProtocolError::PublishedReferenceRejected: return "PublishedReferenceRejected";
    }
    return "Unknown";
}

} // namespace GraphicsFramePlane
