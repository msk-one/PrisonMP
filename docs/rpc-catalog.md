# Stock RPC catalog

The game's own network messages in the supported build (10630057,
executable SHA-256 `cc460fc435f2af4b1165f32cadde62b7943890ec8c9b2994e9f120830b2de1d9`).
PrisonMP relays them inside StockEvent and enforces the rules
`tools/gen_rpc_policy.py` derives from this table, so keep its row format.

Payload types exclude the implicit sender player id that receive callbacks
get. RVAs point into the supported build and change with any other build.

- 144 canonical registry names (`0 = None` sentinel).
- 141 of 143 real IDs have verified `RPC<T>` registrations.
- `FirstQueued` (12) and `LastQueued` (143) have no registration or non-initializer code reference in this build; treat them as reserved/unused, not active RPCs.
- “Actor 1” means the message is sent to the simulating game. “Unresolved” means the target is chosen at run time.
- “Sent by” comes from the check in front of each send in the game's code, and decides what the server lets a player who does not simulate send:
  - “any player”: the game sends it without simulating, for example when a player presses a button. Allowed.
  - “simulator”: the game sends it only while it simulates (a world update). Dropped from anyone else.
  - “simulator, joining”: the simulating game's side of a join (the save transfer, or refusing the player). Disconnects anyone else.

| ID | Name | Payload type | Registration call RVA | Send targeting | Sent by |
|---:|---|---|---:|---|---|
| 0 | `None` | `-` | `-` | - | - |
| 1 | `SetNumSaveDataChunks` | `RPC<int,int>` | `0x3e51c8` | no direct send recovered | simulator, joining |
| 2 | `SaveDataChunkAck` | `RPC<>` | `0x3e51f8` | no direct send recovered | any player |
| 3 | `SaveDataChunk` | `RPC<MemoryBlock>` | `0x3e524c` | dynamic target | simulator, joining |
| 4 | `ProcessingStarted` | `RPC<>` | `0x3e5228` | no direct send recovered | simulator, joining |
| 5 | `AuthoriseConnection` | `RPC<std::string>` | `0x3c1bf5` | actor 1 | any player |
| 6 | `KickPlayer` | `RPC<>` | `0x3c1c22` | no direct send recovered | simulator, joining |
| 7 | `IncorrectPassword` | `RPC<>` | `0x3c1c4f` | no direct send recovered | simulator, joining |
| 8 | `SendingSaveGame` | `RPC<>` | `0x3c1c7c` | no direct send recovered | simulator, joining |
| 9 | `DirectoryData` | `RPC<std::string,MemoryBlock>` | `0x3c1ca9` | actor 1 | any player |
| 10 | `LandPurchased` | `RPC<>` | `0x3c1f80` | unresolved | simulator |
| 11 | `LogObjectsFromIndex` | `RPC<int>` | `0x3c1d0e` | actor 1 | any player |
| 12 | `FirstQueued` | `-` | `-` | - | - |
| 13 | `ObjectAdded` | `RPC<ObjectId,int>` | `0x3c1ce1` | unresolved | simulator |
| 14 | `ObjectRemoved` | `RPC<ObjectId>` | `0x3c1d46` | unresolved | simulator |
| 15 | `CreateRoom` | `RPC<ObjectId,int>` | `0x3c1d7e` | unresolved | simulator |
| 16 | `RemoveRoom` | `RPC<ObjectId>` | `0x3c1db6` | unresolved | simulator |
| 17 | `PowerCellModified` | `RPC<int,int,int>` | `0x3c1de2` | unresolved | simulator |
| 18 | `WaterCellModified` | `RPC<int,int,int,bool>` | `0x3c1e01` | unresolved | simulator |
| 19 | `WaterCellCleared` | `RPC<int,int,bool>` | `0x3c1e2d` | unresolved | simulator |
| 20 | `RPCWaterValveChanged` | `RPC<int,int,bool>` | `0x3c1e58` | unresolved | simulator |
| 21 | `ObjectiveRemoved` | `RPC<std::string,bool>` | `0x3c1eef` | unresolved | simulator |
| 22 | `MarkerCreatedId` | `RPC<ObjectId,int>` | `0x3c1f27` | unresolved | simulator |
| 23 | `MarkerCreatedPos` | `RPC<WorldPosition,int>` | `0x3c1f53` | unresolved | simulator |
| 24 | `SectorZoneChange` | `RPC<int,int,CustomSectorNetworkData>` | `0x3c1fac` | actor 1 | any player |
| 25 | `GangSegregationChange` | `RPC<int,int>` | `0x3c1fd8` | actor 1 | any player |
| 26 | `SectorAccessOnlyChange` | `RPC<int,bool>` | `0x3c2003` | actor 1 | any player |
| 27 | `SectorJobCountChange` | `RPC<int,int>` | `0x3c202f` | actor 1 | any player |
| 28 | `SectorAddTarget` | `RPC<int,int>` | `0x3c205a` | actor 1 | any player |
| 29 | `SectorClearTargets` | `RPC<int>` | `0x3c2086` | actor 1 | any player |
| 30 | `ChosenScheduleChange` | `RPC<int,int>` | `0x3c20b1` | actor 1 | any player |
| 31 | `GuardDeploymentChange` | `RPC<int,int,int,int>` | `0x3c20d1` | actor 1 | any player |
| 32 | `PlanningJobChange` | `RPC<int,int,int,int,Vector2,int,int>` | `0x686eab` | actor 1 | any player |
| 33 | `PlayerSetsTarget` | `RPC<int,Vector2,bool,ObjectId>` | `0x3c20fd` | actor 1 | any player |
| 34 | `ElectricalSwitch` | `RPC<int,bool>` | `0x3c2129` | actor 1 | any player |
| 35 | `PerformAction` | `RPC<ObjectId,int>` | `0x3c2161` | actor 1 | any player |
| 36 | `BeginResearch` | `RPC<int>` | `0x3c218d` | actor 1 | any player |
| 37 | `ToggleResearchDesired` | `RPC<int>` | `0x3c21b8` | actor 1 | any player |
| 38 | `ApplyPrisonerCategory` | `RPC<ObjectId,int>` | `0x3c21f1` | actor 1 | any player |
| 39 | `ApplyPunishment` | `RPC<ObjectId,int,int>` | `0x3c2228` | actor 1 | any player |
| 40 | `ClearAllPunishments` | `RPC<ObjectId>` | `0x3c2261` | actor 1 | any player |
| 41 | `ActivateInformant` | `RPC<ObjectId,bool>` | `0x3c2298` | actor 1 | any player |
| 42 | `DeactivateInformant` | `RPC<ObjectId,bool>` | `0x3c22d1` | actor 1 | any player |
| 43 | `NewVehicleCallout` | `RPC<int>` | `0x3c22fc` | actor 1 | any player |
| 44 | `SquadDismissal` | `RPC<ObjectId>` | `0x3c2335` | actor 1 | any player |
| 45 | `SackStaff` | `RPC<ObjectId>` | `0x3c236c` | actor 1 | any player |
| 46 | `ApporveTransfer` | `RPC<ObjectId>` | `0x3c23a5` | actor 1 | any player |
| 47 | `AcceptGrant` | `RPC<std::string>` | `0x3c23dc` | actor 1 | any player |
| 48 | `CancelGrant` | `RPC<std::string>` | `0x3c2415` | actor 1 | any player |
| 49 | `IncreaseLoan` | `RPC<>` | `0x3c2440` | actor 1 | any player |
| 50 | `DecreaseLoan` | `RPC<>` | `0x3c246c` | actor 1 | any player |
| 51 | `SellShares` | `RPC<int>` | `0x3c2497` | actor 1 | any player |
| 52 | `BuyBackShares` | `RPC<int>` | `0x3c24c3` | actor 1 | any player |
| 53 | `SetRegime` | `RPC<int,int,int>` | `0x3c24ee` | actor 1 | any player |
| 54 | `EvictGangTerritory` | `RPC<ObjectId>` | `0x3c2527` | actor 1 | any player |
| 55 | `CrisisButtonClicked` | `RPC<int,int,bool>` | `0x3c2552` | actor 1 | any player |
| 56 | `FiremanAimHose` | `RPC<ObjectId,Vector2>` | `0x3c258b` | actor 1 | any player |
| 57 | `FireInformant` | `RPC<ObjectId>` | `0x3c25c2` | actor 1 | any player |
| 58 | `TransferAllowedChange` | `RPC<bool,int>` | `0x3c25e7` | actor 1 | any player |
| 59 | `TransferChange` | `RPC<int,bool,int>` | `0x3c2606` | actor 1 | any player |
| 60 | `TransferAmountChange` | `RPC<int,int,int>` | `0x3c2632` | actor 1 | any player |
| 61 | `PolicyChange` | `RPC<int,MisconductPolicy,int>` | `0x3c265e` | actor 1 | any player |
| 62 | `PrivilegePolicyChange` | `RPC<int,int,bool>` | `0x3c268c` | actor 1 | any player |
| 63 | `MealPolicyChange` | `RPC<int,int,int>` | `0x3c26ba` | actor 1 | any player |
| 64 | `ParoleRateChange` | `RPC<int,int>` | `0x3c26e8` | actor 1 | any player |
| 65 | `UseCellQualityChange` | `RPC<bool>` | `0x3c2716` | actor 1 | any player |
| 66 | `StaffPayModifierChange` | `RPC<float>` | `0x3c2738` | actor 1 | any player |
| 67 | `StaffMaxBreakChange` | `RPC<int,int>` | `0x3c2766` | actor 1 | any player |
| 68 | `SentencesEnabledChange` | `RPC<bool>` | `0x3c2794` | actor 1 | any player |
| 69 | `ExtensionCriteriaChange` | `RPC<int,bool>` | `0x3c27c2` | actor 1 | any player |
| 70 | `ExtensionCriteriaValueChange` | `RPC<int,int>` | `0x3c27f0` | actor 1 | any player |
| 71 | `ExtensionCriteriaMetChange` | `RPC<int>` | `0x3c281e` | actor 1 | any player |
| 72 | `ReductionCriteriaChange` | `RPC<int,bool>` | `0x3c284c` | actor 1 | any player |
| 73 | `ReductionCriteriaValueChange` | `RPC<int,int>` | `0x3c287a` | actor 1 | any player |
| 74 | `ReductionCriteriaMetChange` | `RPC<int>` | `0x3c28a8` | actor 1 | any player |
| 75 | `NeedsDistributionUpdate` | `RPC<bool,int>` | `0x61ddda` | actor 1 | any player |
| 76 | `EntityUpdateRequest` | `RPC<ObjectId>` | `0x3c28e5` | actor 1 | any player |
| 77 | `IntakeRatioChange` | `RPC<int,float>` | `0x66452d` | actor 1 | any player |
| 78 | `IntakeTypeChange` | `RPC<int>` | `0x664577` | actor 1 | any player |
| 79 | `IntakeNumTotalChange` | `RPC<int>` | `0x6645c1` | actor 1 | any player |
| 80 | `IntakeTimeChange` | `RPC<int>` | `0x664655` | actor 1 | any player |
| 81 | `IntakeRestrictionsChange` | `RPC<bool>` | `0x664698` | actor 1 | any player |
| 82 | `StartReformProgram` | `RPC<int,bool>` | `0x6dab4a` | actor 1 | any player |
| 83 | `StopReformProgram` | `RPC<int>` | `0x6dab8b` | actor 1 | any player |
| 84 | `RunReformScheduler` | `RPC<>` | `0x6dabcc` | actor 1 | any player |
| 85 | `ScheduleProgram` | `RPC<int,int,int,ObjectId>` | `0x6dac45` | actor 1 | any player |
| 86 | `SetProgramManual` | `RPC<int,bool>` | `0x6dac8f` | actor 1 | any player |
| 87 | `LandPurchaseRequest` | `RPC<int,int,int,int,bool,bool>` | `0x3c2907` | actor 1 | any player |
| 88 | `TriggerSoundEvent` | `RPC<SoundConstraint,std::string,std::string,NetworkSoundId>` | `0x3bb47d` | one actor or the default group | any player |
| 89 | `TriggerPositionedSoundEvent` | `RPC<SoundConstraint,std::string,std::string,Vector3,NetworkSoundId>` | `0x3bb4e9` | one actor or the default group | any player |
| 90 | `TriggerObjectSoundEvent` | `RPC<SoundConstraint,SoundObjectId,std::string,NetworkSoundId>` | `0x3bb556` | default group | any player |
| 91 | `TriggerObjectCustomSoundEvent` | `RPC<SoundConstraint,SoundObjectId,std::string,std::string,NetworkSoundId>` | `0x3bb5c2` | one actor or the default group | any player |
| 92 | `WiredObjectConnect` | `RPC<ObjectId,ObjectId>` | `0x3c2944` | actor 1 | any player |
| 93 | `WiredObjectClear` | `RPC<ObjectId>` | `0x3c2981` | actor 1 | any player |
| 94 | `WireDataRequested` | `RPC<>` | `0x3c29af` | actor 1 | any player |
| 95 | `StopAllSounds` | `RPC<NetworkSoundId>` | `0x3bb62f` | unresolved | any player |
| 96 | `GameSpeedChange` | `RPC<int>` | `0x3c29dd` | actor 1 | any player |
| 97 | `TreeAgeChange` | `RPC<ObjectId,int>` | `0x3c2a1a` | unresolved | simulator |
| 98 | `DeliveryStopSetAllowed` | `RPC<ObjectId,int,bool>` | `0x3c2a57` | actor 1 | any player |
| 99 | `DeliveryStopSetOverall` | `RPC<ObjectId,int,bool>` | `0x3c2a94` | actor 1 | any player |
| 100 | `DeliveryStopAssignZone` | `RPC<ObjectId,ObjectId,int>` | `0x3c2ac5` | actor 1 | any player |
| 101 | `DeliveryStopClearAllZones` | `RPC<ObjectId>` | `0x3c2b02` | actor 1 | any player |
| 102 | `FarmingPolicy` | `RPC<bool,int,int,int,int,float>` | `0x3c2b24` | actor 1 | any player |
| 103 | `AddRoomCropDist` | `RPC<ObjectId,ObjectId>` | `0x3c2b61` | actor 1 | any player |
| 104 | `RemoveRoomCropDist` | `RPC<ObjectId,ObjectId>` | `0x3c2b9e` | actor 1 | any player |
| 105 | `LockPercentagesCropDist` | `RPC<ObjectId,int,int>` | `0x3c2bd8` | actor 1 | any player |
| 106 | `ChangePercentagesCropDist` | `RPC<ObjectId,int,int,float>` | `0x3c2c06` | actor 1 | any player |
| 107 | `RoomConnectionToggled` | `RPC<ObjectId,ObjectId>` | `0x3c2c40` | actor 1 | any player |
| 108 | `LogicCircuitChange` | `RPC<ObjectId,int>` | `0x3c2c7a` | actor 1 | any player |
| 109 | `LabourManagementChanged` | `RPC<ObjectId,int,int>` | `0x3c2cb0` | actor 1 | any player |
| 110 | `SpawnObject` | `RPC<int,int,int,int,int>` | `0x3c2cde` | actor 1 | any player |
| 111 | `CoveragePlanChanged` | `RPC<int,bool,bool>` | `0x3c2d00` | actor 1 | any player |
| 112 | `CoveragePlanEmergencyChanged` | `RPC<int,int,bool,int,int,int>` | `0x3c2d22` | actor 1 | any player |
| 113 | `WaterCellFrozen` | `RPC<int,int,bool,bool>` | `0x3c1e78` | unresolved | simulator |
| 114 | `WaterCellInsulated` | `RPC<int,int,bool>` | `0x3c1ea3` | unresolved | simulator |
| 115 | `WaterCellFlood` | `RPC<int,int,int,float>` | `0x3c1ec3` | unresolved | simulator |
| 116 | `PrisonerWageChanged` | `RPC<int,float>` | `0x3c2d49` | actor 1 | any player |
| 117 | `NewSpeechAdded` | `RPC<int,std::string>` | `0x3c2d7a` | unresolved | simulator |
| 118 | `TransactionAdded` | `RPC<int,std::string,signed char,std::string>` | `0x3c2db7` | unresolved | simulator |
| 119 | `TransactionAppended` | `RPC<int,std::string,signed char,std::string>` | `0x3c2df4` | unresolved | simulator |
| 120 | `CommitBuildPlanning` | `RPC<int,int>` | `0x3c2e22` | actor 1 | any player |
| 121 | `VisitationRateChange` | `RPC<int,int>` | `0x3c2e50` | actor 1 | any player |
| 122 | `IntakeNumPerDayChange` | `RPC<int>` | `0x66460b` | actor 1 | any player |
| 123 | `LightningStrike` | `RPC<int,Vector2,float>` | `0x3c2e81` | unresolved | simulator |
| 124 | `ToggleFogOfWar` | `RPC<bool>` | `0x3c2eaf` | unresolved | simulator |
| 125 | `IntakeTogglePrisonerReplacement` | `RPC<>` | `0x6646db` | actor 1 | any player |
| 126 | `RemovePrisoner` | `RPC<ObjectId>` | `0x3c2eec` | actor 1 | any player |
| 127 | `AssignGuardToPrisoner` | `RPC<ObjectId>` | `0x3c2f29` | actor 1 | any player |
| 128 | `UnassignGuardFromPrisoner` | `RPC<ObjectId>` | `0x3c2f66` | actor 1 | any player |
| 129 | `MarkingTypeChanged` | `RPC<ObjectId,int,int>` | `0x3c2fa3` | actor 1 | any player |
| 130 | `RestrictAccessSettingsChanged` | `RPC<ObjectId,bool,bool>` | `0x3c2fd4` | actor 1 | any player |
| 131 | `PrisonerCategoryChanged` | `RPC<ObjectId,int>` | `0x3c3011` | actor 1 | any player |
| 132 | `QuickCellChange` | `RPC<ObjectId,ObjectId>` | `0x3c304e` | actor 1 | any player |
| 133 | `CrisisCustomSearchArea` | `RPC<int,int,bool>` | `0x3c307c` | actor 1 | any player |
| 134 | `CrisisCustomSaveSchedule` | `RPC<int,int,int,int,int>` | `0x3c30aa` | actor 1 | any player |
| 135 | `RegisterInformant` | `RPC<ObjectId>` | `0x3c30e7` | actor 1 | any player |
| 136 | `ChangeRank` | `RPC<ObjectId,int>` | `0x3c3124` | actor 1 | any player |
| 137 | `ToggleStaffKeys` | `RPC<bool>` | `0x3c3152` | actor 1 | any player |
| 138 | `Distortion` | `RPC<ObjectId>` | `0x3c318f` | unresolved | simulator |
| 139 | `ToggleAllowStunBatons` | `RPC<bool>` | `0x3c31bd` | actor 1 | any player |
| 140 | `ControlAdvancedSearchLight` | `RPC<ObjectId>` | `0x3c31fa` | actor 1 | any player |
| 141 | `AimAdvancedSearchLight` | `RPC<ObjectId,Vector2>` | `0x3c3237` | actor 1 | any player |
| 142 | `EquipPrisonerTrackingBelt` | `RPC<ObjectId>` | `0x3c3274` | actor 1 | any player |
| 143 | `LastQueued` | `-` | `-` | - | - |

## Notes

- `RPC<>` is a no-payload RPC; the sender ID is still available to the receive callback.
- The exact stock spelling `ApporveTransfer` is preserved from the executable.
