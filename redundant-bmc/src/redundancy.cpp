// SPDX-License-Identifier: Apache-2.0
#include "redundancy.hpp"

#include <phosphor-logging/lg2.hpp>

namespace rbmc
{
namespace redundancy
{

ReasonsForNoRedundancy getNoRedundancyReasons(const Input& input)
{
    using enum ReasonForNoRedundancy;
    ReasonsForNoRedundancy reasons;

    if (input.role != Role::Active)
    {
        reasons.push_back(BMCNotActive);
    }

    if (input.manualDisable)
    {
        reasons.push_back(ManuallyDisabled);
    }

    if (input.concurrentMaintenance)
    {
        reasons.push_back(ConcurrentMaintenance);
    }

    if (!input.siblingPresent)
    {
        reasons.push_back(SiblingMissing);
    }
    else
    {
        // If the passive BMC's chassis isn't available, there is no
        // guarantee what state the BMC is in so don't check anything else.
        if (!input.passiveChassisAvailable)
        {
            reasons.push_back(PassiveBMCChassisNotAvailable);
            return reasons;
        }

        if (!input.siblingAlive)
        {
            reasons.push_back(SiblingNotAlive);
        }
        else
        {
            if (!input.siblingPaired)
            {
                reasons.push_back(SiblingNotProvisioned);
            }

            if (input.siblingRole != Role::Passive)
            {
                reasons.push_back(SiblingNotPassive);
            }

            if (input.siblingCannotBeActive)
            {
                reasons.push_back(SiblingCannotBeActive);
            }

            if (!input.codeVersionsMatch)
            {
                reasons.push_back(CodeVersionMismatch);
            }

            if (!input.currentBootSidesMatch)
            {
                reasons.push_back(BootSideMismatch);
            }

            if (!input.peerConnected)
            {
                reasons.push_back(NetworkError);
            }

            if (input.siblingState != BMCState::Ready)
            {
                reasons.push_back(SiblingNotAtReady);
            }

            if (input.syncFailed)
            {
                reasons.push_back(DataSyncFailed);
            }
        }
    }

    if (input.redundancyOffAtRuntimeStart)
    {
        reasons.push_back(RedundancyOffAtRuntimeStart);
    }

    if (input.passiveHWIssue)
    {
        reasons.push_back(SystemHWConfigIssue);
    }

    return reasons;
}

} // namespace redundancy

namespace fona
{

FailoversNotAllowedReason getFailoversNotAllowedReason(const Input& input)
{
    using enum FailoversNotAllowedReason;

    if (!input.redundancyEnabled)
    {
        return NoRedundancy;
    }

    if (input.failoverInProgress)
    {
        return FailoverInProgress;
    }

    if (!input.fullSyncComplete)
    {
        return FullSyncNotComplete;
    }

    if ((input.systemState != SystemState::off) &&
        (input.systemState != SystemState::runtime))
    {
        return WrongSystemState;
    }

    return None;
}

std::string getFailoversNotAllowedDescription(FailoversNotAllowedReason reason)
{
    using enum FailoversNotAllowedReason;
    using namespace std::string_literals;
    std::string desc;

    switch (reason)
    {
        case WrongSystemState:
            desc = "System state is not off or runtime"s;
            break;
        case FullSyncNotComplete:
            desc = "A full sync hasn't been completed"s;
            break;
        case FailoverInProgress:
            desc = "A failover is in progress"s;
            break;
        case NoRedundancy:
            desc = "Redundancy is disabled"s;
            break;
        case None:
            desc = "No reason"s;
            break;
    }
    return desc;
}

} // namespace fona

namespace fo_blocked
{

Reason getPassiveFailoverBlockedReason(const PassiveInput& input)
{
    // The sibling's redundancy values can only be trusted if it
    // is alive and is an active BMC.  Otherwise fall into using
    // the last known redundancy state.
    if (input.siblingAlive && input.siblingRole != Role::Passive)
    {
        if (!input.redundancyEnabled)
        {
            if (input.codeUpdateFailoverMode && input.forceOption)
            {
                lg2::warning(
                    "Redundancy not enabled but code update failover "
                    "mode is active with the force option so allowing");
            }
            else
            {
                return Reason::redundancyNotEnabled;
            }
        }
        else if (input.failoversNotAllowed)
        {
            // Don't block a failover even if the failover is not allowed when:
            //  1. the force option was given on the start failover cmd, or
            //  2. the requester is host and host failovers are allowed, or
            //  3. the active BMC is Quiesced.
            if (input.forceOption)
            {
                // Trace it but don't block it.
                lg2::warning(
                    "The failover 'Force' option is set while failovers are not allowed");
            }
            else if (input.hostRequester && input.hostFailoversAllowed)
            {
                // Host failovers may still be OK.
                lg2::warning(
                    "FailoversAllowed = false but requester is host and HostFailoversAllowed = true");
            }
            else if (input.siblingState == BMCState::Quiesced)
            {
                // If the active BMC is quiesced, it may be stuck in
                // failovers-not-allowed so don't block it, just trace it.
                lg2::warning(
                    "The sibling BMC is quiesced while failovers are not allowed");
            }
            else
            {
                return Reason::failoversNotAllowed;
            }
        }
        else if (input.failoverInProgress)
        {
            return Reason::failoverAlreadyInProgress;
        }
    }
    else
    {
        // The other BMC isn't responding (or is alive but passive, so its
        // values can't be used).  Use its last known value of
        // RedundancyEnabled to decide if a failover is OK.  Not perfect, but
        // otherwise we could be stuck with 1 dead BMC and 1 passive BMC with no
        // way to fail over.
        // If codeUpdateFailoverMode is active, then redundancy was at one time
        // enabled, so still allow the failover there too.
        if (!input.lastKnownRedundancyEnabled)
        {
            if (input.codeUpdateFailoverMode && input.forceOption)
            {
                lg2::warning(
                    "Sibling dead and redundancy not enabled but code "
                    "update failover mode is active with the force option "
                    "so allowing");
            }
            else
            {
                return Reason::siblingDeadButRedundancyNotEnabled;
            }
        }

        lg2::info(
            "Sibling dead or passive but redundancy was last known to be enabled");

        if (input.failoversNotAllowed)
        {
            // Still allow the failover in this case because the value could
            // have been latched by the active BMC before it died.
            lg2::info("In addition, failovers were previously not allowed");
        }
    }

    // If this BMC is not at Ready, that needs to be fixed first
    // before it can fail over to active.  Normally redundancy would
    // have been disabled in this case if active BMC is alive.
    if (input.state != BMCState::Ready)
    {
        return Reason::notAtReady;
    }

    return Reason::none;
}

Reason getActiveFailoverBlockedReason(const ActiveInput& input)
{
    if (!input.redundancyEnabled)
    {
        return Reason::redundancyNotEnabled;
    }

    if (!input.failoversAllowed)
    {
        if (input.forceOption)
        {
            // Trace it but don't block it.
            lg2::warning(
                "The failover 'Force' option is set while failovers are not allowed");
        }
        else if (input.hostRequester && input.hostFailoversAllowed)
        {
            // Host failovers may still be OK.
            lg2::warning(
                "FailoversAllowed = false but requester is host and HostFailoversAllowed = true");
        }
        else
        {
            return Reason::failoversNotAllowed;
        }
    }

    if (input.failoverInProgress)
    {
        return Reason::failoverAlreadyInProgress;
    }

    return Reason::none;
}

std::string getFailoverBlockedDescription(Reason reason)
{
    using namespace std::string_literals;
    std::string desc;

    switch (reason)
    {
        case Reason::none:
            desc = "No reason"s;
            break;
        case Reason::redundancyNotEnabled:
            desc = "Redundancy is not enabled"s;
            break;
        case Reason::failoversNotAllowed:
            desc = "Failovers are not allowed"s;
            break;
        case Reason::siblingDeadButRedundancyNotEnabled:
            desc = "Sibling is dead but redundancy wasn't previously enabled"s;
            break;
        case Reason::notAtReady:
            desc = "This BMC is not at Ready state"s;
            break;
        case Reason::bmcNotPassive:
            desc = "This BMC is not passive"s;
            break;
        case Reason::failoverAlreadyInProgress:
            desc = "A failover is already in progress"s;
            break;
        case Reason::tooEarly:
            desc = "It is too early in the BMC boot to start a failover"s;
            break;
        case Reason::invalidFailoverOption:
            desc = "Invalid failover option provided"s;
            break;
    }
    return desc;
}

} // namespace fo_blocked

} // namespace rbmc
