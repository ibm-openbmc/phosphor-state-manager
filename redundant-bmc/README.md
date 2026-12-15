# Redundant BMC Management

The phosphor-rbmc-state-manager application manages redundant BMC functionality.

It hosts an xyz.openbmc_project.State.BMC.Redundancy interface on a service of
the same name, on the /xyz/openbmc_project/state/bmc0 object path. This
interface provides the Active vs Passive role property as well as some other
redundancy related properties.

## Startup

On startup, the code will first wait up to 30 seconds for the BMC to become
self-paired if it isn't already. Then, it will wait for up to six minutes for
the sibling BMC's heartbeat to start, assuming the BMC is present. After that it
will determine its role.

If the BMCs happen to get to determining the role at the same time, the BMC that
was previously passive will wait for the other BMC to determine its role first
to lessen the likelihood of a role switch or each them each thinking they should
be active. One example is when BMC 0 was forced to passive before but isn't
anymore and so would default to active based on its position, and BMC 1 was
active last time and would default to just restoring its role. Letting BMC 1 go
first in this case would ensure BMC 0 remains passive.

### Holding off BMC Ready

The phosphor-wait-for-active-passive-target.service prevents the BMC from
reaching the Ready state until the initial role determination and redundancy
work is complete. This service runs a script that:

1. Polls the Role D-Bus property until it becomes Active or Passive (max 20
   minutes)
2. Waits for the corresponding systemd target (obmc-bmc-active.target or
   obmc-bmc-passive.target) to complete (max 60 minutes)
3. On the active BMC only, waits for the /run/openbmc/bmc_redundancy_determined
   marker file to be created, indicating redundancy determination is complete
   (max 15 minutes)

## Role Determination Rules

The current rules for role determination are:

1. If the sibling BMC doesn't have a heartbeat, choose active. It could be the
   sibling isn't even present. See
   [reboots during concurrent maintenance](#reboots-during-concurrent-maintenance)
   for a possible exception.
1. If the sibling is already passive, choose active.
1. If the sibling is already active, choose passive.
1. If there was previously a failover in progress, choose active. See
   [below for more details](#reboots-in-the-middle-of-a-failover).
1. If the sibling has a failover in progress, choose passive.
1. If the previous role isn't unknown, choose that assuming it wasn't passive
   just due to an error.
1. Finally, if this BMC's position is zero choose active, otherwise passive.

The actual reason the code used to determine the role is saved in the
`RoleReason` field in `/var/lib/phosphor-state-manager/redundant-bmc/data.json`.

### Cases that require a BMC must be passive

There are some error cases that require that the BMC is passive regardless of
what the sibling is doing. These are:

1. The BMC is not paired.
1. The BMC position cannot be determined.
1. System inventory processing failed.
1. The systemd service that maintains the sibling API isn't running. Without
   this service running, the sibling BMC will think this BMC is dead and will
   become active.
1. There is an internal failure during role determination, like an exception.

The passive role in all but the last of these cases can be set before the
heartbeat is even started, and waiting for the sibling won't even need to be
done as it doesn't need that info for full role determination.

## After the role is determined

After the role has been determined, the code will

1. Update the Role property on D-Bus.
1. Start either the obmc-bmc-active.target or obmc-bmc-passive.target systemd
   target.
1. The active BMC will attempt to enable redundancy.

## Enabling Redundancy

One of the requirements for enabling redundancy is that the passive BMC must be
in the `Ready` state. As the roles can be determined before that state is
reached, the active BMC may need to wait for the passive BMC to get there. It
will wait up to ten minutes total for the passive BMC to get to a steady state
(assuming the passive BMC is alive), which would either be `Ready` or
`Quiesced`.

There is also a ten minute wait for the network connection between the BMCs.
This is in parallel with the steady state wait so if one is complete first it
will still wait for the other.

After the passive BMC reaches steady state, it will then check the following
items to see if redundancy can be enabled:

1. The BMC does have the active role.
1. The sibling BMC is present and is alive (has a heartbeat).
1. The sibling is at the Ready state.
1. The sibling BMC has the Passive role.
1. If the sibling BMC indicates that it can never be active.
1. Redundancy hasn't been manually disabled with the D-bus property that does
   so.
1. The sibling BMC has been paired.
1. The firmware versions are the same on the BMCs.
1. The current boot sides (Temp or Perm) are the same on the BMCs.
1. The network between the BMCs is connected.
1. If configured for it, the Available property on the passive BMC's parent
   chassis must be true.
1. If attempting to enable any time at runtime, redundancy must have been
   enabled when runtime was first reached.
1. The 'passive hardware problem'
   [external redundancy input](#another-application-needs-to-disable-redundancy)
   isn't set.

## Scenarios

### Passive BMC goes to the Quiesced state

If redundancy was enabled, it would be disabled. It would take rebooting the
passive BMC before redundancy could possibly be re-enabled.

### Passive BMC heartbeat changes

The passive BMC's heartbeat could be lost due to events like:

- The passive BMC is rebooted
- The passive BMC dies
- A cable is pulled
- The RBMC management application on the passive BMC dies

When the passive heartbeat stops, redundancy is functionally disabled as there
is no passive BMC alive to handle the failover method. The active BMC will not
do anything for five minutes to allow time for the passive BMC to come back
after a reboot. At five minutes, it is assumed that the BMC won't come back and
RedundancyEnabled will be set to false and an event log will be created.

The active BMC will always notice when the passive BMC's heartbeat starts,
either after a recovery or for the first time if added late. It will wait for
the passive BMC to assume the passive role and then do the same checks as on
startup to see if redundancy can be enabled. If redundancy can be enabled, a
full sync will be done to handle any files that changed when the passive BMC
wasn't running.

Note that redundancy cannot be enabled at runtime if the system wasn't booted
with redundancy enabled. A concurrent maintenance operation would be necessary
in that case.

### Passive BMC loses network connection

A loss of the network connection between the BMCs will start a five minute timer
similar to how it was done for a heartbeat loss. At five minutes, redundancy
will be disabled and an event log will be created. If it comes back before then,
it will go through the code to calculate redundancy followed by a full sync to
sync over any files that might have changed when the network was down.

The heartbeat timer will take precedence over this one. So if the heartbeat
isn't currently active when the network loss occurs, the new timer won't be
started since the overall loss of the passive BMC is already being handled.

In addition, if the network loss timer is already running when the heartbeat
loss is noticed, it will be canceled when the heartbeat loss timer is started.

### Another application needs to disable redundancy

There is a `SetRedundancyInput` D-Bus method that can be used by another
application to provide inputs to the redundancy algorithm.

The possible inputs are:

- `PassiveBMCHardwareProblem`: There is a hardware problem with the passive BMC
  preventing it from being active so redundancy can't be enabled. An example is
  the passive BMC can't talk to its connected host processor.
- `PassiveBMCHostProcessorProblem`: There is a hardware problem related to the
  passive BMC's connected host processor preventing it from being active so
  redundancy can't be enabled. An example is the host processor is deconfigured.

If redundancy was enabled when called, it will immediately be disabled, and
remain so until the next time the host is powered off, at which point this input
will be cleared and redundancy calculated again.

### Concurrent Maintenance

Concurrent maintenance is the process of replacing hardware while the system is
at runtime. There are two types that this code cares about:

- Passive BMC
- Hardware in the path to the passive BMC such that contact will be lost with
  the passive BMC while it's being replaced.

The code is told about these cases using the `BMCConcurrentMaintenance` and
`BMCPathConcurrentMaintenance`
[redundancy inputs](#another-application-needs-to-disable-redundancy).

Either input being set will add `ConcurrentMaintenance` to the
`ReasonsForNoRedundancy` list and disable redundancy to prepare for the replace.
No error log is created for the redundancy loss during CM.

These are not persisted across reboots.

#### Typical flow

1. The external application sets `BMCConcurrentMaintenance` via
   `SetRedundancyInput`. Redundancy is immediately disabled if it isn't already.
2. The passive BMC chassis gets set to unavailable by an external application
   before the BMC is physically removed.
3. For BMC CM, the `PassiveBMCHardwareProblem` redundancy input and the
   "redundancy off at runtime" indication would both be cleared at this point,
   since there will be a new BMC and redundancy can be re-enabled at the end.
4. The chassis becomes available again once the new BMC is installed. The code
   re-evaluates redundancy but it remains disabled while
   `BMCConcurrentMaintenance` is still set.
5. The external application clears `BMCConcurrentMaintenance`. Redundancy is
   re-evaluated and re-enabled if all other conditions are met.

This depends on the
[passive chassis availability functionality](#passive-bmcs-chassis-availability-state-changes)
being enabled if step 3 is needed above.

#### Reboots during concurrent maintenance

Replacing the hardware in the path between the BMCs may require removing cables.
If the passive BMC were to reboot while the link to the active BMC is
disconnected, it would see no sibling heartbeat and normally choose the active
role, even though the active BMC is still running. To prevent that, the passive
BMC keeps track of the active BMC's concurrent maintenance state.

Which disconnected links cause this problem depends on how the system determines
the BMC position. If the passive BMC loses the connection it uses to get its
position, it will be unable to determine its position and is already
[required to be passive](#cases-that-require-a-bmc-must-be-passive). The problem
only occurs when the disconnected link doesn't affect the passive BMC's ability
to determine its position.

For example, take a system with this topology:

```text
chassis with active BMC -> cable -> cable switchboard -> cable -> chassis with passive BMC
```

The passive BMC gets its position from the cable between the switchboard and
itself:

- If that cable is removed and the passive BMC reboots, it won't have a
  position, so it will become passive anyway.
- If only the cable between the active BMC and the switchboard is removed, the
  passive BMC will still have a position and see no sibling, so it could choose
  active. This is the case that the following behavior prevents.

The behavior is:

- The active BMC's CM state is passed to the passive BMC on the
  `xyz.openbmc_project.Common.Progress` interface of the sibling D-Bus object. A
  `Status` of `InProgress` means a CM is in progress.
- When the passive BMC sees `InProgress` from a live sibling, it persists that
  fact.
- If the passive BMC reboots and comes back up with that value persisted and the
  sibling has no heartbeat, role determination chooses passive. The reason is
  saved as `Active BMC absent with concurrent maintenance in progress`.
- The persisted value is cleared when a healthy sibling reports that CM is off.
- The value is only used when the sibling has no heartbeat. If the sibling is
  alive, its role and the other rules decide the role as usual.

### Single BMC Lab Mode

There is a lab mode to make the code only expect a single BMC. If the file
`/run/openbmc/single_chassis_lab_mode` exists to indicate that mode, then the
code will:

1. Skip the [checks](#cases-that-require-a-bmc-must-be-passive) that might
   require the BMC to be passive and always become active due to the missing
   sibling.
2. Skip the self-pairing wait on startup as the BMC doesn't need to be paired.
3. Not create an error log for redundancy not being enabled.

Lab mode is only honored when no sibling BMC is physically present. If a sibling
is detected, lab mode is ignored and normal behavior applies.

### Passive BMC's chassis availability state changes

If this functionality is configured in the
[config file](config_files/README.md), the code will watch the Available
property on the passive BMC's parent chassis. This property indicates if the
chassis is in a state where hardware in it can be accessed. If it changes to
false, redundancy will immediately be disabled. If it was false and changes to
true, redundancy will be re-evaluated again and enabled if possible.

## Code Updates

### Preventing error logs due to code updates

The standard sequence of doing a code update on a redundant BMC system is:

1. Update flash of active BMC and reboot it. Wait for it to come back online
   with the new code level.
2. Update flash of passive BMC and reboot it.

After the active BMC comes back, the code levels won't match anymore so
redundancy will be disabled. Normally, that would generate an error log. To
avoid creating an error log in this case, since it is an expected case, the code
on the active BMC will:

1. Watch for the code update to start and save that indication persistently.
2. Any time that redundancy is attempted and it can't be enabled, the code will
   skip creating an error log if the code update indication is saved and the
   only reason it can't be enabled is due to mismatched code versions.

The indication will be cleared if:

1. Redundancy is successfully enabled, meaning the passive BMC must have been
   updated and rebooted into the same level.
2. A boot is started. In this case, the user must have deemed booting more
   important than finishing the code update, so the code won't treat it
   differently anymore.

### Recovering from bad code updates

When the active BMC reboots into its new image, the following error paths can
occur:

1. It never comes back from the reboot.
2. It hits one of the
   [cases where it must be passive due to an error](#cases-that-require-a-bmc-must-be-passive)
   and comes back as passive instead of active.
3. Redundancy gets disabled for other reasons than just the mismatched code
   levels.
4. A critical service crashes and the BMC goes to the Quiesced state.
5. Something outside of the redundant BMC realm is determined to not be working
   correctly.

In all of these cases, a failover to the passive BMC that is running the
existing code may be desired.

Assuming redundancy was enabled at the time the BMC was rebooted:

In case 1, the passive BMC will remember redundancy was still enabled when it
last heard from the active and still allow a failover.

In the remaining cases, redundancy would be disabled at the very least because
the code levels are no longer the same. To handle this case, the code will do
the following:

1. The 'code update in progress' indication mentioned above will be watched on
   the passive BMC.
2. If redundancy is enabled when it is asserted, the passive BMC will enter a
   special code update failover mode.
3. Now, regardless of the role or redundancy state of the active BMC, a forced
   failover will still be allowed as long as the passive BMC is in this mode.
   - The active BMC is not aware of this mode, so the forced failover has to be
     issued on the passive BMC itself.

This mode can be seen in the rbmctool output on the passive BMC to help service
personnel identify it.

```text
Code Update FO Mode:  true
```

This mode is cleared:

1. When the active BMC clears its code-update-in-progress indication.
   - As mentioned above, this happens when the code levels match again, or a
     boot is started.
2. When the passive BMC is rebooted.
3. When the passive BMC become active on a failover.

## Interacting with Data Sync on the Active BMC

### When Enabling Redundancy

Any time redundancy is being enabled on the active BMC, or when the active BMC
detects that the passive BMC recovered from some interruption even if redundancy
wasn't disabled on D-Bus yet, the following steps will be taken:

1. Set the `DisableSync` property to false.
1. Call `StartFullSync` to start the full sync.
1. Wait for the `FullSyncStatus` property change to `FullSyncCompleted` or
   `FullSyncFailed`.

If the full sync fails, redundancy will be disabled and `DisableSync` will be
set to true. Note that if the system ever goes through a transition that causes
another attempt at enabling redundancy, it won't be prevented and the full sync
will be attempted again.

### When disabling redundancy

Whenever the active BMC attempts to enable redundancy and it can't for some
reason, it will set the `DisableSync` property to true to stop background
syncing if it was occurring.

### Background Sync errors

The `SyncEventsHealth` property says if any background sync operations had
failures. Since retries are built into the sync daemon, it should take something
serious for the health property to change to critical, such as:

- rsync daemon on either BMC crashing
- passive BMC reboot
- loss of network connectivity

Depending on when a sync happens to occur in relation to the root cause of the
fail, the property change may be the first indication that something is wrong,
or it may not change until quite some time later if at all.

To deal with all of this, code will watch for the health property to change to
critical, and then delay for 5 seconds to allow a sibling heartbeat loss to get
noticed by the BMC.

After the 5 seconds, if the sibling doesn't have a heartbeat then the code will
just let the sibling heartbeat monitoring code handle the situation.

However if the sibling still does have a heartbeat, then redundancy will be
disabled with the reason being a sync failure.

## Interacting with the sync daemon on the Passive BMC

Similar to the active BMC, the passive BMC also has to issue a full sync.

It will start the full sync, which also starts the background sync, using the
same sequence as the active BMC when:

- The `RedundancyEnabled` property from the active BMC changes to true
- The active BMC heartbeat starts:
  - If redundancy is not enabled at this point, nothing will happen.

Background sync will be stopped when:

- The `RedundancyEnabled` property changes to false
- The active BMC heartbeat stops.
- The `SyncEventsHealth` property changes to critical.

If background sync hits a failure and the health changes to critical, redundancy
will not be disabled. The sync will explicitly stopped and then it would just be
restarted next time a full sync is done. It will do the same 5 second wait the
active BMC does to see if the heartbeat has stopped, meaning most likely the
active BMC either died or was rebooted.

## Failovers

A failover is when redundancy is enabled and the passive BMC takes over as the
active BMC, and the original active BMC becomes passive. Redundancy may or may
not be re-enabled afterwards, depending on if something is preventing it or not.

The failover is always driven by the original passive BMC, which then takes over
as active.

Though driven by the passive BMC, a failover can still be initiated on the
active BMC by calling its `StartFailover` D-Bus method. After checking for
itself if the failover should be [rejected](#rejecting-a-failover-request) it
will forward the request to the passive BMC.

### Allowing Failovers

Even when redundancy is enabled, there are periods when failovers will not be
allowed. The `FailoversAllowed` D-Bus property reflects this state.

Failovers aren't allowed when:

1. Redundancy is disabled.
2. The system is at some state other than off or runtime.
3. `RedundancyEnabled` has changed to true but a full sync hasn't been
   completed.
4. A failover is in progress.

When failovers aren't allowed, rbmctool can be used to display the reason why.

### Allowing Host Failovers

Host firmware may need to fail over while booting if it has issues communicating
with the active BMC. The host knows when failovers are allowed by reading the
[PCIe MMIO host channel data](#pcie-mmio-redundancy-state), so the
`HostFailoversAllowed` field in that data will be `true` while the system is
booting, even when the main `FailoversAllowed` D-Bus property is `false`. This
prevents other requesters such as Redfish clients from triggering a failover at
that time.

The host may read its data from either BMC, so the passive BMC will mirror this
field from the active BMC, similar to how it handles the other redundancy
fields.

### Mirroring the active BMC's redundancy properties

The passive BMC mirrors the active BMC's `RedundancyEnabled`,
`FailoversAllowed`, and `HostFailoversAllowed` properties, so that it has the
last known values if the active BMC dies.

It only mirrors them while the other BMC's role is `Active`. If the active BMC
reboots and comes back as passive, for example because it lost its pairing, all
of its redundancy properties will be false. The passive BMC ignores those values
and keeps the last ones it mirrored so that a failover can still be done to get
an active BMC back.

### Rejecting a failover request

When the call is made to start the failover on the passive BMC, it will reject
the request if any of the following are true.

1. A failover is imminent or already in progress.
1. Redundancy isn't enabled.
1. FailoversAllowed is false. Exceptions are:
   - The `force` option was passed into the `StartFailover` method.
   - The active BMC is in the `Quiesced` state.
   - The host is requesting the failover and host failovers are allowed.
1. The other BMC isn't an active BMC that is alive (could be dead or passive),
   and redundancy wasn't last known to be enabled. If it was last known to be
   enabled, a failover is allowed so that the remaining BMC can become active.
   See [mirroring](#mirroring-the-active-bmcs-redundancy-properties) for how the
   last known value is kept.
   - Exception: if the passive BMC is in
     [code update failover mode](#recovering-from-bad-code-updates) and `force`
     was passed, this check is bypassed.
1. Redundancy is not enabled on the other BMC, and it is alive and isn't
   `Passive`.
   - Exception: if the passive BMC is in
     [code update failover mode](#recovering-from-bad-code-updates) and `force`
     was passed, this check is bypassed.
1. The passive BMC is not in the `Ready` state.

### Failover Sequence

The failover sequence is:

1. The `StartFailover` D-Bus method is called on the passive BMC daemon.
1. The passive BMC checks to make sure
   [it doesn't need to reject the request](#rejecting-a-failover-request). If it
   does an error is returned via D-Bus.
1. The passive BMC disables background syncs.
1. The passive BMC sets its `FailoverImminent` property to true, and then waits
   for 10 seconds to allow the other BMC to prepare for the failover assuming it
   is alive.
1. The passive BMC clears `FailoverImment` and sets `FailoverInProgress`.
1. The passive BMC toggles the reset on the sibling BMC to reboot it.
1. The passive BMC now switches its role to Active.
1. The new active BMC sets `FailoversAllowed` to false.
1. The new active BMC takes over the hardware access bus.
1. The new active BMC starts obmc-bmc-active.target. This starts all of the
   active only services. It will not proceed until all active services have been
   started which may take some time.
1. The new active BMC waits for the sibling BMC to restart its heartbeat and get
   to the BMC ready (or quiesced) state.
1. The new active BMC clears `FailoverInProgress`.
1. The new active BMC evaluates if redundancy can still be enabled, and if so it
   issues a full sync. Otherwise it sets `RedundancyEnabled` to false.
1. When the full sync is complete, `FailoversAllowed` is now set to true.

### Disabling redundancy after the failover

The `StartFailover` D-Bus method accepts an optional `UseRedundancyInput`
parameter that can set any of the [redundancy inputs]
(#another-application-needs-to-disable-redundancy) when the new active BMC
calculates redundancy.

This is used in scenarios where something is wrong with hardware around the
original active BMC such that it cannot be active and a failover is necessary.
Since it cannot be active, redundancy has to be disabled after the failover.

### Failover History

The BMC driving the failover logs the requester and timestamp of each failover
in the file `/var/lib/phosphor-state-manager/redundant-bmc/bmcN_failovers`,
where `N` is the BMC position.

The most recent 10 failovers are kept.

### Reboots in the middle of a failover

If the new active BMC is rebooted in the middle of a failover while the other
BMC is somewhere in its reboot, the roles should be preserved with the new
active BMC staying active.

Preserving the roles is accomplished by:

- On the new active BMC at the start of the failover save the failover in
  progress indication in the filesystem. On every startup, look for that
  indication and use it in the
  [role determination calculation](#role-determination-rules). It will be
  cleared from the filesystem after a successful failover or after it was used
  in role determination.

- On the new passive BMC during role determination obtain the failover in
  progress value from the other BMC. If it is true, then choose the passive
  role.

### Active BMC handling of an imminent failover

When the current active BMC sees the failover imminent indication, it will do
the following to prepare to be reset and come back as the passive BMC:

1. Stop background syncing.
2. Flush any unwritten journal messages to disk.

## PCIe MMIO Redundancy State

If enabled, redundancy state information is exposed to the host through PCIe
MMIO. This allows the host to read the current redundancy state (BMC role,
redundancy enabled status, failover status, etc.) directly from PCIe
memory-mapped I/O space. This mechanism provides early access to redundancy
information during host boot, before higher-level communication protocols are
initialized, and works regardless of whether the BMC is active or passive. A
dedicated PCIe MMIO offset is reserved for redundancy-related properties.

### PCIe MMIO Layout

```text
 * @brief PCIe MMIO Redundancy State Layout
 *
 * Single-byte layout shared between BMC and host via PCIe MMIO.
 *
 * ┌─────────────────────────────────────────────────────────────┐
 * │ Bit 7   │ Bit 6      │ Bit 5    │ Bit 4-3 │ Bit 2-0 │
 * │ allowed │ inProgress │ enabled  │ role    │ version │
 * └─────────────────────────────────────────────────────────────┘
 *
 * Layout (LSB to MSB):
 *   Bits 0-2: version (0-7, current=1)
 *   Bits 3-4: role (Unknown=0, Active=1, Passive=2)
 *   Bit 5:    redundancyEnabled
 *   Bit 6:    failoverInProgress
 *   Bit 7:    hostFailoversAllowed
```

### Configuration

The PCIe MMIO location is configurable through the JSON configuration file. See
[`config_files/README.md`](config_files/README.md#pcie-config-object) for
details on the `pcie_config` configuration options.

### Notes

- PCIe BAR/MMIO is a standard PCIe mechanism, but the redundancy state layout
  and offset definitions are vendor-specific.
- The configured offsets are reserved for redundancy state information and must
  not overlap with other PCIe MMIO users.
