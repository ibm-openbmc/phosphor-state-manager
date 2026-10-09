// SPDX-License-Identifier: Apache-2.0

#include "role_determination.hpp"

namespace rbmc::role_determination
{

// Reasons for being passive that are errors.
constexpr auto errorRoleReasons = std::to_array(
    {RoleReason::notPaired, RoleReason::siblingServiceNotRunning,
     RoleReason::exception, RoleReason::unknownBMCPosition,
     RoleReason::systemInventoryNotAvailable});

RoleInfo determineRole(const Input& input)
{
    RoleInfo result;

    // Must check this before any other sibling fields
    if (!input.siblingAlive)
    {
        // With a CM in progress the sibling may just have its cables
        // removed, so stay passive so that it can continue when they
        // are reconnected.
        if (input.cmInProgress)
        {
            result = {Role::Passive, RoleReason::cmInProgress};
        }
        else
        {
            result = {Role::Active, RoleReason::siblingNotAlive};
        }
    }

    else if (input.siblingRole == Role::Passive)
    {
        result = {Role::Active, RoleReason::siblingPassive};
    }

    else if (input.siblingRole == Role::Active)
    {
        result = {Role::Passive, RoleReason::siblingActive};
    }

    else if (input.failoverInProgress)
    {
        result = {Role::Active, RoleReason::failoverInProgress};
    }

    else if (input.siblingFailoverInProgress)
    {
        result = {Role::Passive, RoleReason::siblingFailoverInProgress};
    }

    else if (input.previousRole == Role::Active)
    {
        result = {Role::Active, RoleReason::resumePrevious};
    }

    else if (input.previousRole == Role::Passive)
    {
        result = {Role::Passive, RoleReason::resumePrevious};
    }

    else if (input.bmcPosition == 0)
    {
        result = {Role::Active, RoleReason::positionZero};
    }

    else
    {
        result = {Role::Passive, RoleReason::positionNonzero};
    }

    return result;
}

std::string getRoleReasonDescription(RoleReason reason)
{
    using namespace std::string_literals;
    std::string desc;

    switch (reason)
    {
        case RoleReason::unknown:
            desc = "Unknown reason"s;
            break;
        case RoleReason::siblingNotAlive:
            desc = "Sibling not alive"s;
            break;
        case RoleReason::siblingPassive:
            desc = "Sibling is already passive"s;
            break;
        case RoleReason::siblingActive:
            desc = "Sibling is already active"s;
            break;
        case RoleReason::resumePrevious:
            desc = "Resuming previous role"s;
            break;
        case RoleReason::positionZero:
            desc = "BMC is position 0"s;
            break;
        case RoleReason::positionNonzero:
            desc = "BMC is not position 0"s;
            break;
        case RoleReason::notPaired:
            desc = "BMC is not paired"s;
            break;
        case RoleReason::siblingServiceNotRunning:
            desc = "Sibling BMC service is not running"s;
            break;
        case RoleReason::failoverInProgress:
            desc = "Newly active from failover";
            break;
        case RoleReason::siblingFailoverInProgress:
            desc = "Sibling was driving a failover";
            break;
        case RoleReason::exception:
            desc = "Exception thrown while determining role"s;
            break;
        case RoleReason::failover:
            desc = "Failover"s;
            break;
        case RoleReason::unknownBMCPosition:
            desc = "Cannot determine BMC position"s;
            break;
        case RoleReason::systemInventoryNotAvailable:
            desc = "System inventory is not available";
            break;
        case RoleReason::cmInProgress:
            desc = "Active BMC absent with concurrent maintenance in progress"s;
            break;
    }

    return desc;
}

bool isErrorReason(RoleReason reason)
{
    return std::ranges::contains(errorRoleReasons, reason);
}

bool needDeferToSibling(const RoleInfo& roleInfo,
                        std::optional<size_t> bmcPosition,
                        std::optional<Role> siblingRole)
{
    // If the sibling role was known, then no need to defer.
    if (siblingRole.value_or(Role::Unknown) != Role::Unknown)
    {
        return false;
    }

    // BMC 0 didn't have a previous role so only active
    // due to position. Defer to BMC 1 in case it was resuming
    // the active role.
    if (roleInfo.role == Role::Active &&
        roleInfo.reason == RoleReason::positionZero)
    {
        return true;
    }

    // BMC 0 has a previous role. For cases:
    // - BMC 0 was active and BMC 1 resuming previous role of active
    //   - BMC 0 will choose passive to avoid active/active
    // - BMC 0 was passive and BMC 1 resuming previous role of passive
    //   - BMC 0 will choose active to avoid passive/passive
    if (roleInfo.reason == RoleReason::resumePrevious &&
        bmcPosition.value_or(1) == 0)
    {
        return true;
    }

    return false;
}

} // namespace rbmc::role_determination
