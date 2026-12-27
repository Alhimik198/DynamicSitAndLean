#pragma once

#include "Core/Settings.h"

namespace DynamicSitAndLean
{
    class IdleDirector
    {
    public:
        static IdleDirector& Get();

        void Update(float dtSec, const SettingsData& cfg);
        void Reset(bool releaseActors = false);

        // Resolve the ActorTypeNPC keyword once on kDataLoaded, so the per-actor
        // eligibility check compares pointers instead of keyword EditorID strings.
        void ResolveForms();

        // Triggered by the Debug UI button: bypasses idle delay & chance roll.
        bool InviteNearestIdleNPC(std::string& outMessage);

        std::size_t GetDirectedCount() const noexcept { return activeDirected_.size(); }

        // Counters for the last completed diagnostic window, so the UI can show why
        // idle NPCs were skipped without the user having to turn on bDebugLog and
        // read the log. Counting itself is unconditional; only the sampled package
        // names cost anything, and those stay behind bDebugLog.
        struct DiagCounters
        {
            int                      highActors{ 0 };
            int                      eligible{ 0 };
            int                      pkgSkip{ 0 };
            // Skipped for a reason other than the running package: dead, child,
            // sneaking, in dialogue, already seated. pkgSkip used to count these
            // too, which made "pkgSkip=768" read as a package problem even when
            // it was not one.
            int                      otherSkip{ 0 };
            int                      noMarker{ 0 };
            int                      noLos{ 0 };
            int                      chanceSkip{ 0 };
            // Three silent "continue"s used to swallow eligible actors with no
            // counter at all, which is how a live session saw eligible=134 next to
            // invited=0 and nothing to explain the gap.
            int                      atLimit{ 0 };      // iMaxDirectedNPCs reached
            int                      onCooldown{ 0 };   // fNpcCooldownSec not over
            int                      notIdleYet{ 0 };   // stood still < fNpcIdleDelaySec
            int                      directFail{ 0 };   // TryDirectNpc failed otherwise
            // Distinct actors behind the counts above. The loop runs twice a second,
            // so "eligible" counts the same person about 24 times per window.
            int                      distinctEligible{ 0 };
            // The highest idle time any eligible actor reached this window, next to
            // fNpcIdleDelaySec: the two numbers together say whether the threshold
            // is unreachable or merely not reached yet.
            float                    maxIdleSec{ 0.0f };
            std::vector<std::string> sampleFails;
            int                      invited{ 0 };
            int                      guided{ 0 };
            std::vector<std::string> samplePkgRejects;
            float                    elapsedSec{ 0.0f };
        };

        // What happens to a directed walk. A live test could not tell a package
        // the engine had replaced from a walk that was merely slow: both ended as
        // "Walk cancelled/timeout".
        struct WalkCounters
        {
            int         assigned{ 0 };
            int         replaced{ 0 };   // the engine put its own package back
            int         reassigned{ 0 }; // and we put ours on again
            int         arrived{ 0 };
            int         timedOut{ 0 };
            int         gaveUp{ 0 };     // replaced more than kMaxReassigns times
            std::string lastReplacedBy; // the package that displaced ours
        };

        [[nodiscard]] WalkCounters GetWalkSnapshot() const;

        [[nodiscard]] DiagCounters GetDiagSnapshot() const;

        // Seats a named NPC on a named marker, skipping eligibility, the chance
        // roll and the line-of-sight test. For the telemetry export: a test harness
        // needs to say "this one, there", not "someone, somewhere".
        bool ForceUseMarker(RE::FormID npcFormID, RE::FormID markerRefID, std::string& outMessage);

    private:
        struct NpcTrack
        {
            RE::NiPoint3  lastPos{};
            float         idleSec{ 0.0f };
            std::uint64_t cooldownUntilMs{ 0 };
            bool          initialized{ false };
        };

        enum class Phase : std::uint8_t
        {
            kWalking = 0,
            kSeated = 1
        };

        struct ActiveDirected
        {
            RE::ObjectRefHandle npc{};
            RE::FormID          npcFormID{ 0 };
            RE::FormID          markerID{ 0 };
            RE::NiPoint3        markerPos{};
            float               floorZ{ 0.0f };
            Phase               phase{ Phase::kWalking };
            std::uint64_t       startedMs{ 0 };
            // The package we put on the actor, and how often the engine has taken
            // it off again. Without this a replaced package looked exactly like a
            // slow walk, and both ended as "Walk cancelled/timeout".
            RE::FormID          packageID{ 0 };
            int                 reassigns{ 0 };
            std::uint64_t       nextPkgCheckMs{ 0 };
            std::uint64_t       timeoutMs{ 16000 };
        };

        IdleDirector() = default;

        bool IsNpcEligible(RE::Actor* npc, const RE::NiPoint3& playerPos, bool playerMoving, const SettingsData& cfg, bool ignorePackage, std::string* outPkgReject = nullptr) const;
        bool TryDirectNpc(RE::Actor* npc, const SettingsData& cfg, bool bypassChance, std::string* outDesc = nullptr);


        std::unordered_map<RE::FormID, NpcTrack> tracks_;
        std::vector<ActiveDirected>              activeDirected_;
        float                                    tickTimer_{ 0.0f };
        RE::NiPoint3                             lastPlayerPos_{};
        bool                                     hasPlayerPos_{ false };
        std::mt19937                             rng_{ std::random_device{}() };
        RE::BGSKeyword*                          npcKeyword_{ nullptr };
        DiagCounters                             diag_{};
        WalkCounters                             diagWalk_{};
        std::unordered_set<RE::FormID>           diagSeen_;
        DiagCounters                             lastDiag_{};
        mutable std::mutex                       diagMutex_;
    };
}
