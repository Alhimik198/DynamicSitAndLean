#include "PCH.h"
#include "Core/TextUtils.h"
#include "AI/IdleDirector.h"

#include "Core/MathUtils.h"
#include "Physics/SurfaceScanner.h"
#include "World/MarkerManager.h"

#include <RE/P/PackageLocation.h>
#include <RE/T/TESCustomPackageData.h>

namespace DynamicSitAndLean
{
    namespace
    {
        // The only distance the director works at now. Sending an actor to a
        // marker with a travel package is off: measured in game, the package stayed
        // current (walk.replaced was 0) but its procedure never ran, and the actor
        // simply stood still for the whole timeout, which is worse than not being
        // invited at all. Activating the marker from a distance did not work either
        // - it returned true and the actor walked off about its business.
        // Anyone further away is left to Sandbox, which seats them by itself and
        // does it properly.
        constexpr float         kDirectActivateDist = 150.0f;

        // Travel packages and the package watchdog, kept compiled so the work and
        // its findings are not lost, but not reachable at runtime. Deliberately not
        // an INI key or a panel switch: turning it on makes NPCs stand still.
        constexpr bool          kEnableWalkPackages = false;
        constexpr float         kArrivalActivateDist = 82.0f;
        // The director's own tick, and how far an actor may move within one tick
        // and still count as standing about. A walk covers roughly 45-75 units in
        // half a second, an idle animation only a few.
        constexpr float         kTickSec = 0.5f;
        // Past this distance the line-of-sight test is not applied; see the call.
        constexpr float         kLosExemptDist = 400.0f;
        constexpr float         kIdleStepPerTick = 16.0f;
        constexpr float         kMaxVerticalDiff = 52.0f;
        // 16 s was a flat number from when the reach was 400. At a walk an NPC
        // covers roughly 60 units a second, so a 900-unit walk needs far longer;
        // 45 s is the ceiling so a stuck actor still gives the marker back.
        // How many times the engine may take our package off before we give up.
        constexpr int kMaxReassigns = 5;
        constexpr std::uint64_t kReserveDurationMs = 18000;
        constexpr std::uint64_t kSeatConfirmTimeoutMs = 15000;

        std::uint64_t NowMs() noexcept
        {
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        }

        const char* MarkerKindName(MarkerKind k) noexcept
        {
            switch (k) {
            case MarkerKind::kSit: return "SIT";
            case MarkerKind::kWallLean: return "WALL";
            case MarkerKind::kRailLean: return "RAIL";
            }
            return "?";
        }

        bool IsSafePackage(RE::TESPackage* pkg, bool isFollower, bool playerMoving, const SettingsData& cfg) noexcept
        {
            if (!pkg) {
                return true;
            }
            if (pkg->packData.packFlags.any(RE::PACKAGE_DATA::GeneralFlag::kMustComplete)) {
                return false;
            }

            const auto applyClass = [&](PackageClass cls) {
                switch (cls) {
                case PackageClass::kSandbox:
                    return true;
                case PackageClass::kGuard:
                    return cfg.allowGuards;
                case PackageClass::kFollow:
                    return cfg.allowFollowers && isFollower && !playerMoving;
                default:
                    return false;
                }
            };

            const auto pt = pkg->packData.packType.get();
            if (pt == RE::PACKAGE_TYPE::kPackage) {
                const auto* custom = pkg->data ? skyrim_cast<const RE::TESCustomPackageData*>(pkg->data) : nullptr;
                if (const auto* tpl = custom ? custom->templateParent : nullptr) {
                    const char* edid = tpl->GetFormEditorID();
                    return applyClass(ClassifyPackageTemplate(
                        tpl->GetFormID(),
                        edid ? std::string_view(edid) : std::string_view{}));
                }
                // No template parent. This used to mean "deny", which is why the
                // director skipped nearly every actor in a modded game. What the
                // actor is doing is still knowable from the procedure type.
                const auto proc = static_cast<std::int32_t>(pkg->procedureType.get());
                const auto byProc = ClassifyPackageProcedure(proc);
                if (byProc != PackageClass::kUnsafe) {
                    return applyClass(byProc);
                }
                // Unknown procedure and no template: allow only when the package
                // belongs to no quest. A questless package is the NPC's own
                // routine, and interrupting it breaks nothing scripted.
                return proc < 0 && pkg->ownerQuest == nullptr;
            }

            switch (pt) {
            case RE::PACKAGE_TYPE::kSandbox:
            case RE::PACKAGE_TYPE::kWander:
            case RE::PACKAGE_TYPE::kDoNothing:
                return true;
            case RE::PACKAGE_TYPE::kGuard:
                return cfg.allowGuards;
            case RE::PACKAGE_TYPE::kFollow:
                return cfg.allowFollowers && isFollower && !playerMoving;
            default:
                return false;
            }
        }

        // Returns the package that was put on the actor, so the caller can tell
        // later whether the engine has replaced it. nullptr means it failed.
        RE::TESPackage* AssignWalkToMarkerPackage(RE::Actor* npc, RE::TESObjectREFR* markerRef)
        {
            if (!npc || !markerRef || markerRef->IsDeleted()) {
                return nullptr;
            }
            auto* pkg = RE::TESPackage::CreatePackage(RE::PACKAGE_TYPE::kTravel);
            if (!pkg) {
                return nullptr;
            }
            if (!pkg->packLoc) {
                auto* loc = RE::malloc<RE::PackageLocation>();
                if (!loc) {
                    return nullptr;
                }
                std::memset(static_cast<void*>(loc), 0, sizeof(RE::PackageLocation));
                if (!SKSE::stl::emplace_vtable(loc)) {
                    RE::free(loc);
                    return nullptr;
                }
                pkg->packLoc = loc;
            }
            pkg->packLoc->locType = RE::PackageLocation::Type::kNearReference;
            pkg->packLoc->rad = 32;
            std::construct_at(&pkg->packLoc->data.refHandle, markerRef->GetHandle());
            pkg->packData.packFlags.set(
                RE::PACKAGE_DATA::GeneralFlag::kCreated,
                RE::PACKAGE_DATA::GeneralFlag::kPreferredSpeed);
            pkg->packData.maxSpeed = RE::PACKAGE_DATA::PreferredSpeed::kWalk;

            // temp + created: the engine owns and frees it when finished or replaced.
            //
            // Verified against SkyrimSE.exe 1.6.1170 (AE) that packLoc is not leaked:
            //   * TESPackage base ctor (0x14048F780) zeroes packLoc (+0x38), and the
            //     CreatePackage(kTravel) branch (0x14048F6B8) never fills it, so the
            //     allocation above really is needed.
            //   * TESPackage::~TESPackage (0x14048F8B0) does, for a non-null packLoc,
            //     `mov rax,[rcx]; mov edx,1; call [rax]` - the virtual deleting dtor.
            //   * PackageLocation's deleting dtor (0x14049E0D0) frees 0x18 bytes
            //     (== sizeof(PackageLocation)) through the engine free helper, which
            //     tail-calls MemoryManager::Deallocate(ptr, false) - the very function
            //     RE::free() uses, and RE::malloc() pairs with Allocate(size, 0, false).
            // ObjectRefHandle is a plain uint32 wrapper with no refcount, so the handle
            // stored in data holds no ownership either.
            npc->PutCreatedPackage(pkg, true, true, true);
            // No EvaluatePackage here. PutCreatedPackage already makes this the
            // actor's package; evaluating straight afterwards sends the engine back
            // through the actor's schedule and it picks its own package again,
            // which is why a directed NPC walked off and the walk then "timed out".
            return pkg;
        }
    }

    IdleDirector& IdleDirector::Get()
    {
        static IdleDirector instance;
        return instance;
    }

    void IdleDirector::ResolveForms()
    {
        if (npcKeyword_) {
            return;
        }
        // Match by EditorID over the keyword form array rather than hardcoding a FormID
        // or relying on the runtime EditorID map.
        if (auto* dh = RE::TESDataHandler::GetSingleton()) {
            for (auto* kw : dh->GetFormArray<RE::BGSKeyword>()) {
                if (!kw) {
                    continue;
                }
                if (const char* edid = kw->GetFormEditorID(); edid && std::strcmp(edid, "ActorTypeNPC") == 0) {
                    npcKeyword_ = kw;
                    break;
                }
            }
        }
        logger::info(
            "[Director] ActorTypeNPC keyword {} (0x{:08X})",
            npcKeyword_ != nullptr ? "resolved" : "NOT FOUND - falling back to string lookup",
            npcKeyword_ ? npcKeyword_->GetFormID() : 0);
    }

    void IdleDirector::Reset(bool releaseActors)
    {
        if (releaseActors) {
            for (const auto& ad : activeDirected_) {
                if (ad.phase == Phase::kWalking) {
                    MarkerManager::Get().ReleaseReservation(ad.markerID, ad.npcFormID);
                    if (auto npcPtr = ad.npc.get()) {
                        if (auto* npc = npcPtr->As<RE::Actor>(); npc && !npc->IsDeleted() && !npc->IsDead()) {
                            npc->EvaluatePackage(true, true);
                        }
                    }
                }
            }
        }
        tracks_.clear();
        activeDirected_.clear();
        tickTimer_ = 0.0f;
        hasPlayerPos_ = false;
    }

    IdleDirector::WalkCounters IdleDirector::GetWalkSnapshot() const
    {
        std::scoped_lock lk(diagMutex_);
        return diagWalk_;
    }

    IdleDirector::DiagCounters IdleDirector::GetDiagSnapshot() const
    {
        std::scoped_lock lk(diagMutex_);
        return lastDiag_;
    }

    bool IdleDirector::IsNpcEligible(
        RE::Actor* npc,
        const RE::NiPoint3& playerPos,
        bool playerMoving,
        const SettingsData& cfg,
        bool ignorePackage,
        std::string* outPkgReject) const
    {
        if (!npc || npc->IsPlayerRef() || npc->IsDeleted() || npc->IsDisabled() || npc->IsDead() || !npc->Is3DLoaded()) {
            return false;
        }
        if (!npc->GetParentCell() || npc->IsChild()) {
            return false;
        }
        // Actor::HasKeyword forwards to the engine's virtual HasKeywordHelper (base NPC +
        // race keywords, same set HasKeywordString walks) with no string comparison.
        const bool isNpcType = npcKeyword_
            ? npc->HasKeyword(npcKeyword_)
            : npc->HasKeywordString("ActorTypeNPC");
        if (!isNpcType) {
            return false;
        }
        if (npc->IsInCombat() || npc->IsInKillMove() || npc->IsSneaking() || npc->IsOnMount() || npc->IsInRagdollState()) {
            return false;
        }
        if (npc->GetActorRuntimeData().boolFlags.any(RE::Actor::BOOL_FLAGS::kInBleedoutAnimation)) {
            return false;
        }
        auto* state = npc->AsActorState();
        if (!state ||
            state->GetLifeState() != RE::ACTOR_LIFE_STATE::kAlive ||
            state->IsBleedingOut() ||
            state->IsSwimming() ||
            state->IsUnconscious() ||
            state->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal) {
            return false;
        }
        if (npc->GetOccupiedFurniture()) {
            return false;
        }
        if (npc->GetCurrentScene()) {
            return false;
        }
        const auto npcHandle = npc->GetHandle();
        if (auto* tm = RE::MenuTopicManager::GetSingleton();
            tm && (tm->IsCurrentSpeaker(npcHandle) || (tm->lastSpeaker == npcHandle && tm->lastTopicInfo != nullptr))) {
            return false;
        }

        const bool isFollower = npc->IsPlayerTeammate();
        if (isFollower && !cfg.allowFollowers) {
            return false;
        }
        if (npc->IsGuard() && !cfg.allowGuards) {
            return false;
        }
        if (playerMoving && isFollower) {
            return false;
        }
        if (!ignorePackage) {
            auto* proc = npc->GetActorRuntimeData().currentProcess;
            RE::TESPackage* pkg = proc ? proc->GetRunningPackage() : nullptr;
            if (!IsSafePackage(pkg, isFollower, playerMoving, cfg)) {
                if (outPkgReject && pkg) {
                    // Everything needed to identify the package that blocked this
                    // actor: its own form, its name, both type fields and whether a
                    // quest owns it. "pkg=0x... (no-tpl)" alone said too little.
                    const auto* custom = pkg->data ? skyrim_cast<const RE::TESCustomPackageData*>(pkg->data) : nullptr;
                    const auto* tpl = custom ? custom->templateParent : nullptr;
                    const char* pkgName = pkg->GetFormEditorID();
                    const char* tplName = tpl ? tpl->GetFormEditorID() : nullptr;
                    *outPkgReject = std::format(
                        "0x{:08X}({}) pt={} proc={} tpl={} quest={}",
                        pkg->GetFormID(),
                        (pkgName && *pkgName) ? pkgName : "?",
                        static_cast<int>(pkg->packData.packType.get()),
                        static_cast<std::int32_t>(pkg->procedureType.get()),
                        tpl ? std::format("0x{:08X}({})", tpl->GetFormID(), (tplName && *tplName) ? tplName : "?")
                            : std::string{ "none" },
                        pkg->ownerQuest ? std::format("0x{:08X}", pkg->ownerQuest->GetFormID())
                                        : std::string{ "none" });
                }
                return false;
            }
        }
        (void)playerPos;
        return true;
    }

    bool IdleDirector::TryDirectNpc(RE::Actor* npc, const SettingsData& cfg, bool bypassChance, std::string* outDesc)
    {
        auto* cell = npc->GetParentCell();
        auto* world = cell ? cell->GetbhkWorld() : nullptr;
        if (!world) {
            return false;
        }

        const auto npcPos = npc->GetPosition();
        // A manual invite is an explicit order from the user, and the NPC walks to
        // the marker with a travel package either way. Searching only fDirectorReach
        // - a radius meant for NPCs that decide to sit down on their own - made the
        // Invite button report "no free marker in reach" in most cases, because the
        // nearest idle NPC is rarely within 400 units of a marker.
        const char* nm = npc->GetDisplayFullName();
        const std::string npcName = (nm && *nm) ? GameTextToUtf8(nm) : "NPC";
        // fDirectorReach can now only narrow the search, not widen it: a marker
        // further away than the director can act on is of no use to it.
        const float actRange = kEnableWalkPackages ? cfg.directorReach
                                                   : std::min(cfg.directorReach, kDirectActivateDist);
        const float reach = bypassChance
            ? (kEnableWalkPackages ? std::max(cfg.directorReach, 1500.0f) : actRange)
            : actRange;
        // With walking off, searching higher than the activation itself allows
        // would only produce "too far" answers that hide the real ones.
        const float reachDz = kEnableWalkPackages ? 120.0f : kMaxVerticalDiff;
        const auto candidates = MarkerManager::Get().FindFreeMarkersInReach(
            SpaceIdOfCell(cell), npcPos, reach, reachDz, 4);
        if (candidates.empty()) {
            if (outDesc) {
                // On a manual invite, say how far the nearest free marker actually is:
                // "no free marker in reach" alone leaves the user guessing whether the
                // problem is the radius, the height limit or that none exist at all.
                if (bypassChance) {
                    const auto nearest = MarkerManager::Get().FindFreeMarkersInReach(
                        SpaceIdOfCell(cell), npcPos, 1.0e6f, 1.0e6f, 1);
                    if (nearest.empty()) {
                        *outDesc = "no free marker anywhere in this location";
                    } else {
                        const float d = std::sqrt(Math::Dist2DSq(
                            Math::ToVec3(nearest.front().pos), Math::ToVec3(npcPos)));
                        const float dz = std::fabs(nearest.front().floorZ - npcPos.z);
                        *outDesc = std::format(
                            "no free marker in reach (nearest {:.0f} units away, {:.0f} up/down; limits {:.0f} and {:.0f})",
                            d, dz, reach, reachDz);
                    }
                } else {
                    // The counter comparison below keys off this exact prefix, so
                    // the words stay; what follows names the actor and the nearest
                    // free marker, which a live test could not work out from JSON.
                    const auto nearest = MarkerManager::Get().FindFreeMarkersInReach(
                        SpaceIdOfCell(cell), npcPos, 1.0e6f, 1.0e6f, 1);
                    if (nearest.empty()) {
                        *outDesc = std::format("no free marker in reach: '{}', none in this location", npcName);
                    } else {
                        const float d = std::sqrt(Math::Dist2DSq(
                            Math::ToVec3(nearest.front().pos), Math::ToVec3(npcPos)));
                        const float dz = std::fabs(nearest.front().floorZ - npcPos.z);
                        *outDesc = std::format(
                            "no free marker in reach: '{}', nearest {:.0f} units, {:.0f} up/down (limits {:.0f} and {:.0f})",
                            npcName, d, dz, reach, reachDz);
                    }
                }
            }
            return false;
        }

        // Line-of-sight check from NPC chest to clear approach point in front of the marker.
        const RE::NiPoint3 from{ npcPos.x, npcPos.y, npcPos.z + 55.0f };
        const std::uint32_t filter = SurfaceScanner::ResolveCollisionFilter(npc);
        std::optional<ActiveMarker> spot;
        RE::NiPointer<RE::TESObjectREFR> markerRef;
        for (const auto& cand : candidates) {
            auto ref = MarkerManager::Get().ResolveMarkerRef(cand.refID);
            if (!MarkerManager::IsMarkerRefReady(ref.get())) {
                continue;
            }
            const Math::Vec3 fwd = Math::ForwardFromYaw(cand.yaw);
            const float losOffset = (cand.kind == MarkerKind::kSit) ? 36.0f : 12.0f;
            const RE::NiPoint3 to{ cand.pos.x + fwd.x * losOffset, cand.pos.y + fwd.y * losOffset, cand.floorZ + 55.0f };
            // Beyond 400 units a clear straight line is the wrong question: a seat
            // around a corner of a village is perfectly reachable on foot, and the
            // walk is pathed by navmesh. Requiring sight there would undo the
            // larger radius entirely.
            const float candDist = std::sqrt(Math::Dist2DSq(
                Math::ToVec3(cand.pos), Math::ToVec3(npcPos)));
            if (candDist > kLosExemptDist ||
                SurfaceScanner::IsLineClear(world, filter, from, to)) {
                spot = cand;
                markerRef = std::move(ref);
                break;
            }
        }
        if (!spot || !markerRef) {
            if (outDesc) *outDesc = "no line of sight to marker";
            return false;
        }

        if (!bypassChance) {
            std::uniform_real_distribution<float> dist(0.0f, 1.0f);
            if (dist(rng_) > cfg.directorChance) {
                auto& tr = tracks_[npc->GetFormID()];
                tr.idleSec = 0.0f;
                // Half the configured cooldown: losing the chance roll should retry
                // sooner than a completed visit, but it used to read as a bare 500.0f.
                tr.cooldownUntilMs = NowMs() + static_cast<std::uint64_t>(cfg.npcCooldownSec * 1000.0f * 0.5f);
                if (outDesc) *outDesc = "chance skip";
                return false;
            }
        }

        const float dist2D = Math::Dist2D(Math::ToVec3(npcPos), Math::ToVec3(spot->pos));
        const float dz = std::fabs(npcPos.z - spot->floorZ);
        const auto now = NowMs();

        if (dist2D <= kDirectActivateDist && dz <= kMaxVerticalDiff) {
            const bool ok = markerRef->ActivateRef(npc, 0, nullptr, 0, false);
            if (!ok) {
                if (outDesc) *outDesc = "ActivateRef returned false";
                return false;
            }
            MarkerManager::Get().MarkUsed(spot->refID);
            activeDirected_.push_back({ npc->GetHandle(), npc->GetFormID(), spot->refID, spot->pos, spot->floorZ, Phase::kSeated, now });
            if (outDesc) {
                *outDesc = std::format("Invited '{}' to {} (0x{:08X})", npcName, MarkerKindName(spot->kind), spot->refID);
            }
            if (cfg.debugLog) {
                logger::info("[Director] Invited '{}' (0x{:08X}) directly to {} 0x{:08X} (dist={:.0f})",
                    npcName, npc->GetFormID(), MarkerKindName(spot->kind), spot->refID, dist2D);
            }
        } else if constexpr (!kEnableWalkPackages) {
            // Too far to seat anyone, and walking them there does not work. Say so
            // plainly instead of starting something that ends in a timeout.
            if (outDesc) {
                *outDesc = std::format(
                    "too far to invite: '{}' is {:.0f} units away, {:.0f} up/down (limits {:.0f} and {:.0f})",
                    npcName, dist2D, dz, kDirectActivateDist, kMaxVerticalDiff);
            }
            return false;
        } else {
            const std::uint64_t walkMs = WalkTimeoutForDistance(dist2D);
            if (!MarkerManager::Get().ReserveMarker(spot->refID, npc->GetHandle(), npc->GetFormID(), npcName, walkMs + 4000)) {
                if (outDesc) *outDesc = "marker already reserved";
                return false;
            }
            auto* walkPkg = AssignWalkToMarkerPackage(npc, markerRef.get());
            if (!walkPkg) {
                MarkerManager::Get().ReleaseReservation(spot->refID, npc->GetFormID());
                if (outDesc) *outDesc = "CreatePackage(kTravel) failed";
                return false;
            }
            ActiveDirected adNew{ npc->GetHandle(), npc->GetFormID(), spot->refID, spot->pos, spot->floorZ, Phase::kWalking, now };
            adNew.packageID = walkPkg->GetFormID();
            adNew.nextPkgCheckMs = now + 1000;
            adNew.timeoutMs = walkMs;
            activeDirected_.push_back(adNew);
            ++diagWalk_.assigned;
            if (outDesc) {
                *outDesc = std::format("Guiding '{}' to {} (0x{:08X}, {:.0f}u)", npcName, MarkerKindName(spot->kind), spot->refID, dist2D);
            }
            if (cfg.debugLog) {
                logger::info("[Director] Guiding '{}' (0x{:08X}) to {} 0x{:08X} (dist={:.0f})",
                    npcName, npc->GetFormID(), MarkerKindName(spot->kind), spot->refID, dist2D);
            }
        }

        auto& tr = tracks_[npc->GetFormID()];
        tr.idleSec = 0.0f;
        tr.cooldownUntilMs = now + static_cast<std::uint64_t>(cfg.npcCooldownSec * 1000.0f);
        return true;
    }

    bool IdleDirector::ForceUseMarker(RE::FormID npcFormID, RE::FormID markerRefID, std::string& outMessage)
    {
        auto* npc = RE::TESForm::LookupByID<RE::Actor>(npcFormID);
        if (!npc) {
            outMessage = std::format("no actor with FormID 0x{:08X}", npcFormID);
            return false;
        }
        if (npc->IsDead() || npc->IsDisabled()) {
            outMessage = std::format("actor 0x{:08X} is dead or disabled", npcFormID);
            return false;
        }
        auto markerRef = MarkerManager::Get().ResolveMarkerRef(markerRefID);
        if (!MarkerManager::IsMarkerRefReady(markerRef.get())) {
            outMessage = std::format("marker 0x{:08X} is unknown or not loaded", markerRefID);
            return false;
        }
        auto* cell = npc->GetParentCell();
        if (!cell) {
            outMessage = "actor has no parent cell";
            return false;
        }

        const char* nm = npc->GetDisplayFullName();
        const std::string npcName = (nm && *nm) ? GameTextToUtf8(nm) : "NPC";
        const auto npcPos = npc->GetPosition();
        const auto markerPos = markerRef->GetPosition();
        const float dist2D = Math::Dist2D(Math::ToVec3(npcPos), Math::ToVec3(markerPos));
        const float dz = std::fabs(npcPos.z - markerPos.z);
        const auto now = NowMs();

        // Close enough: activate the furniture directly. Further away there is
        // nothing honest to do - see kDirectActivateDist for what was tried.
        if (dist2D <= kDirectActivateDist && dz <= kMaxVerticalDiff) {
            if (!markerRef->ActivateRef(npc, 0, nullptr, 0, false)) {
                outMessage = "ActivateRef returned false";
                return false;
            }
            MarkerManager::Get().MarkUsed(markerRefID);
            activeDirected_.push_back(
                { npc->GetHandle(), npcFormID, markerRefID, markerPos, markerPos.z, Phase::kSeated, now });
            outMessage = std::format("seated '{}' on 0x{:08X}", npcName, markerRefID);
        } else if constexpr (!kEnableWalkPackages) {
            outMessage = std::format(
                "too far: '{}' is {:.0f} units from the marker, {:.0f} up/down (limits {:.0f} and {:.0f})",
                npcName, dist2D, dz, kDirectActivateDist, kMaxVerticalDiff);
            return false;
        } else {
            if (!MarkerManager::Get().ReserveMarker(
                    markerRefID, npc->GetHandle(), npcFormID, npcName,
                    WalkTimeoutForDistance(dist2D) + 4000)) {
                outMessage = std::format("marker 0x{:08X} is already taken", markerRefID);
                return false;
            }
            auto* walkPkg = AssignWalkToMarkerPackage(npc, markerRef.get());
            if (!walkPkg) {
                MarkerManager::Get().ReleaseReservation(markerRefID, npcFormID);
                outMessage = "CreatePackage(kTravel) failed";
                return false;
            }
            ActiveDirected adNew{ npc->GetHandle(), npcFormID, markerRefID, markerPos, markerPos.z, Phase::kWalking, now };
            adNew.packageID = walkPkg->GetFormID();
            adNew.nextPkgCheckMs = now + 1000;
            adNew.timeoutMs = WalkTimeoutForDistance(dist2D);
            activeDirected_.push_back(adNew);
            ++diagWalk_.assigned;
            outMessage = std::format("sent '{}' walking to 0x{:08X} ({:.0f}u)", npcName, markerRefID, dist2D);
        }

        auto& tr = tracks_[npcFormID];
        tr.idleSec = 0.0f;
        tr.cooldownUntilMs = now;
        return true;
    }

    bool IdleDirector::InviteNearestIdleNPC(std::string& outMessage)
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* pl = RE::ProcessLists::GetSingleton();
        if (!player || !pl) {
            outMessage = "Player or ProcessLists unavailable";
            return false;
        }
        const auto cfg = Settings::Get().GetSnapshot();
        const auto pPos = player->GetPosition();

        std::unordered_set<RE::FormID> activeNpcIds;
        for (const auto& ad : activeDirected_) {
            activeNpcIds.insert(ad.npcFormID);
        }

        // Every eligible NPC, nearest first. Picking only the single nearest one and
        // then failing was the other half of the problem: whether the invite worked
        // depended on who happened to be standing closest to the player, not on
        // whether anyone could reach a marker.
        std::vector<std::pair<float, RE::Actor*>> ranked;
        for (auto& h : pl->highActorHandles) {
            auto ptr = h.get();
            auto* npc = ptr.get();
            if (!npc || activeNpcIds.contains(npc->GetFormID())) {
                continue;
            }
            if (!IsNpcEligible(npc, pPos, false, cfg, true)) {
                continue;
            }
            ranked.emplace_back(
                Math::Dist2DSq(Math::ToVec3(npc->GetPosition()), Math::ToVec3(pPos)), npc);
        }
        if (ranked.empty()) {
            outMessage = "No eligible idle NPC nearby";
            return false;
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });

        std::string lastDesc;
        for (const auto& [d2, npc] : ranked) {
            std::string desc;
            if (TryDirectNpc(npc, cfg, true, &desc)) {
                outMessage = desc;
                return true;
            }
            if (!desc.empty()) {
                lastDesc = std::move(desc);
            }
        }
        outMessage = lastDesc.empty()
            ? std::format("Tried {} NPC(s), none could be directed", ranked.size())
            : std::format("Tried {} NPC(s): {}", ranked.size(), lastDesc);
        return false;
    }

    void IdleDirector::Update(float dtSec, const SettingsData& cfg)
    {
        if (!cfg.enabled || cfg.directorMode != DirectorMode::kHybridDirector) {
            return;
        }
        tickTimer_ -= dtSec;
        if (tickTimer_ > 0.0f) {
            return;
        }
        tickTimer_ = kTickSec;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* pl = RE::ProcessLists::GetSingleton();
        if (!player || !pl) {
            return;
        }

        const auto now = NowMs();
        const RE::NiPoint3 pPos = player->GetPosition();
        const bool playerMoving = hasPlayerPos_ && (Math::Dist2D(Math::ToVec3(pPos), Math::ToVec3(lastPlayerPos_)) > 18.0f);
        lastPlayerPos_ = pPos;
        hasPlayerPos_ = true;

        // Advance walking actors and release seated actors after maxStayDurationSec.
        const std::uint64_t maxStayMs = static_cast<std::uint64_t>(cfg.maxStayDurationSec * 1000.0f);
        std::erase_if(activeDirected_, [&](ActiveDirected& ad) {
            auto npcPtr = ad.npc.get();
            auto* npc = npcPtr ? npcPtr->As<RE::Actor>() : nullptr;
            if (!npc || npc->IsDeleted() || npc->IsDead() || npc->IsInCombat()) {
                MarkerManager::Get().ReleaseReservation(ad.markerID, ad.npcFormID);
                return true;
            }
            if (!MarkerManager::Get().IsOurMarker(ad.markerID)) {
                if (ad.phase == Phase::kWalking) {
                    npc->EvaluatePackage(true, true);
                }
                return true;
            }

            auto* state = npc->AsActorState();
            const bool interrupted =
                !state || state->IsUnconscious() || state->IsBleedingOut() ||
                npc->GetCurrentScene() != nullptr ||
                (RE::MenuTopicManager::GetSingleton() &&
                    RE::MenuTopicManager::GetSingleton()->IsCurrentSpeaker(npc->GetHandle()));

            if (ad.phase == Phase::kWalking) {
                // Has the engine put its own package back? PutCreatedPackage makes
                // ours current, but the schedule can still displace it at the next
                // evaluation, and then the actor simply walks off.
                if (!interrupted && now >= ad.nextPkgCheckMs) {
                    ad.nextPkgCheckMs = now + 1000;
                    const auto* cur = npc->GetCurrentPackage();
                    const RE::FormID curID = cur ? cur->GetFormID() : 0;
                    if (curID != ad.packageID) {
                        ++diagWalk_.replaced;
                        if (cur) {
                            const char* edid = cur->GetFormEditorID();
                            diagWalk_.lastReplacedBy = std::format(
                                "0x{:08X}({})", curID, (edid && *edid) ? edid : "?");
                        } else {
                            diagWalk_.lastReplacedBy = "none";
                        }
                        if (ad.reassigns >= kMaxReassigns) {
                            ++diagWalk_.gaveUp;
                            MarkerManager::Get().ReleaseReservation(ad.markerID, ad.npcFormID);
                            if (cfg.debugLog) {
                                logger::info("[Director] Gave up on 0x{:08X}: package replaced {} times by {}",
                                    ad.npcFormID, ad.reassigns, diagWalk_.lastReplacedBy);
                            }
                            return true;
                        }
                        if (auto markerRef = MarkerManager::Get().ResolveMarkerRef(ad.markerID);
                            MarkerManager::IsMarkerRefReady(markerRef.get())) {
                            if (auto* again = AssignWalkToMarkerPackage(npc, markerRef.get())) {
                                ad.packageID = again->GetFormID();
                                ++ad.reassigns;
                                ++diagWalk_.reassigned;
                            }
                        }
                    }
                }
                if (interrupted || (now - ad.startedMs) > ad.timeoutMs) {
                    MarkerManager::Get().ReleaseReservation(ad.markerID, ad.npcFormID);
                    npc->EvaluatePackage(true, true);
                    ++diagWalk_.timedOut;
                    if (cfg.debugLog) {
                        logger::info(
                            "[Director] Walk cancelled/timeout for 0x{:08X} -> 0x{:08X} (limit {} ms, reassigns {}, last replaced by {})",
                            ad.npcFormID, ad.markerID, ad.timeoutMs, ad.reassigns,
                            diagWalk_.lastReplacedBy.empty() ? "nothing" : diagWalk_.lastReplacedBy);
                    }
                    return true;
                }

                // If native Sandbox already claimed the marker on arrival, transition cleanly.
                if (auto furn = npc->GetOccupiedFurniture().get(); furn && furn->GetFormID() == ad.markerID) {
                    MarkerManager::Get().ReleaseReservation(ad.markerID, ad.npcFormID);
                    ++diagWalk_.arrived;
                    ad.phase = Phase::kSeated;
                    ad.startedMs = now;
                    return false;
                }

                const auto npcPos = npc->GetPosition();
                const float dist2D = Math::Dist2D(Math::ToVec3(npcPos), Math::ToVec3(ad.markerPos));
                const float dz = std::fabs(npcPos.z - ad.floorZ);
                if (dist2D <= kArrivalActivateDist && dz <= kMaxVerticalDiff) {
                    auto markerRef = MarkerManager::Get().ResolveMarkerRef(ad.markerID);
                    if (!MarkerManager::IsMarkerRefReady(markerRef.get())) {
                        MarkerManager::Get().ReleaseReservation(ad.markerID, ad.npcFormID);
                        npc->EvaluatePackage(true, true);
                        return true;
                    }
                    npc->EvaluatePackage(true, true);  // drop temp kTravel before seating
                    const bool ok = markerRef->ActivateRef(npc, 0, nullptr, 0, false);
                    if (cfg.debugLog) {
                        const char* nm = npc->GetDisplayFullName();
                        logger::info("[Director] '{}' (0x{:08X}) arrived at 0x{:08X} (dist={:.0f}) -> ActivateRef={}",
                            (nm && *nm) ? nm : "NPC", ad.npcFormID, ad.markerID, dist2D, ok);
                    }
                    MarkerManager::Get().ReleaseReservation(ad.markerID, ad.npcFormID);
                    if (ok) {
                        MarkerManager::Get().MarkUsed(ad.markerID);
                        ++diagWalk_.arrived;
                        ad.phase = Phase::kSeated;
                        ad.startedMs = now;
                        return false;
                    }
                    return true;
                }
                return false;
            }

            // Phase::kSeated
            const auto furn = npc->GetOccupiedFurniture().get();
            const bool elapsed = (now - ad.startedMs) > maxStayMs;
            if (elapsed) {
                if (furn && furn->GetFormID() == ad.markerID) {
                    if (auto* proc = npc->GetActorRuntimeData().currentProcess) {
                        proc->ClearFurniture(npc);
                    }
                    npc->EvaluatePackage(true, false);
                }
                return true;
            }
            if (!furn && (now - ad.startedMs) > kSeatConfirmTimeoutMs) {
                return true;  // never entered or already stood up
            }
            return false;
        });

        std::unordered_set<RE::FormID> activeNpcIds;
        activeNpcIds.reserve(activeDirected_.size());
        for (const auto& ad : activeDirected_) {
            activeNpcIds.insert(ad.npcFormID);
        }

        // Update idle tracks and invite eligible NPCs up to maxDirectedNPCs.
        diag_.elapsedSec += kTickSec;
        std::unordered_set<RE::FormID> seen;
        for (auto& h : pl->highActorHandles) {
            auto npcPtr = h.get();
            auto* npc = npcPtr.get();
            if (!npc || activeNpcIds.contains(npc->GetFormID())) {
                continue;
            }
            ++diag_.highActors;
            // The samples are requested unconditionally now: they are at most six
            // distinct strings per window, and they are the only way to see which
            // package is blocking the actors without turning on bDebugLog.
            std::string pkgReject;
            if (!IsNpcEligible(npc, pPos, playerMoving, cfg, false, &pkgReject)) {
                if (pkgReject.empty()) {
                    ++diag_.otherSkip;
                } else {
                    ++diag_.pkgSkip;
                    if (diag_.samplePkgRejects.size() < 6 &&
                        std::ranges::find(diag_.samplePkgRejects, pkgReject) == diag_.samplePkgRejects.end()) {
                        diag_.samplePkgRejects.push_back(std::move(pkgReject));
                    }
                }
                continue;
            }
            ++diag_.eligible;
            const RE::FormID nid = npc->GetFormID();
            seen.insert(nid);

            auto& tr = tracks_[nid];
            const auto pos = npc->GetPosition();
            if (!tr.initialized) {
                tr.idleSec = 0.0f;
                tr.initialized = true;
            } else {
                // The step since the previous tick, not the distance from a fixed
                // anchor: see AccumulateIdle for what the anchor version did.
                const float step = Math::Dist2D(Math::ToVec3(pos), Math::ToVec3(tr.lastPos));
                tr.idleSec = AccumulateIdle(tr.idleSec, step, kTickSec, kIdleStepPerTick);
            }
            tr.lastPos = pos;
            diag_.maxIdleSec = std::max(diag_.maxIdleSec, tr.idleSec);

            diagSeen_.insert(nid);

            if (static_cast<int>(activeDirected_.size()) >= cfg.maxDirectedNPCs) {
                ++diag_.atLimit;
                continue;
            }
            if (now < tr.cooldownUntilMs) {
                ++diag_.onCooldown;
                continue;
            }
            if (tr.idleSec < cfg.npcIdleDelaySec) {
                ++diag_.notIdleYet;
                continue;
            }
            std::string desc;
            // desc is always requested now: the counters below are what the Debug UI
            // shows, and they are useless if they only fill in with bDebugLog on.
            const bool directed = TryDirectNpc(npc, cfg, false, &desc);
            if (directed) {
                if (desc.starts_with("Guiding")) ++diag_.guided;
                else ++diag_.invited;
            } else if (desc.starts_with("no free marker in reach")) {
                ++diag_.noMarker;
                if (diag_.sampleFails.size() < 4 &&
                    std::ranges::find(diag_.sampleFails, desc) == diag_.sampleFails.end()) {
                    diag_.sampleFails.push_back(desc);
                }
            } else if (desc == "no line of sight to marker") {
                ++diag_.noLos;
            } else if (desc == "chance skip") {
                ++diag_.chanceSkip;
            } else {
                // Everything else TryDirectNpc can refuse: marker already reserved,
                // ActivateRef refused, CreatePackage failed. Previously invisible.
                ++diag_.directFail;
                if (!desc.empty() && diag_.sampleFails.size() < 4 &&
                    std::ranges::find(diag_.sampleFails, desc) == diag_.sampleFails.end()) {
                    diag_.sampleFails.push_back(desc);
                }
            }
        }

        if (diag_.elapsedSec >= 12.0f) {
            diag_.distinctEligible = static_cast<int>(diagSeen_.size());
            {
                std::scoped_lock lk(diagMutex_);
                lastDiag_ = diag_;
            }
            if (cfg.debugLog && diag_.highActors > 0) {
                std::string pkgList;
                for (std::size_t i = 0; i < diag_.samplePkgRejects.size(); ++i) {
                    if (i > 0) pkgList += ", ";
                    pkgList += diag_.samplePkgRejects[i];
                }
                logger::info(
                    "[Director] Summary: high={} eligible={} (distinct={}) pkgSkip={} otherSkip={} atLimit={} onCooldown={} notIdleYet={} noMarker={} noLos={} chanceSkip={} directFail={} invited={} guided={} active={} pkgSamples=[{}]",
                    diag_.highActors, diag_.eligible, diag_.distinctEligible, diag_.pkgSkip, diag_.otherSkip,
                    diag_.atLimit, diag_.onCooldown, diag_.notIdleYet, diag_.noMarker,
                    diag_.noLos, diag_.chanceSkip, diag_.directFail, diag_.invited, diag_.guided,
                    activeDirected_.size(), pkgList);
            }
            diag_ = DiagCounters{};
            diagSeen_.clear();
        }

        // Prune stale tracks for unloaded actors.
        if (tracks_.size() > 256) {
            std::erase_if(tracks_, [&](const auto& kv) { return !seen.contains(kv.first) && now >= kv.second.cooldownUntilMs; });
        }
    }
}
