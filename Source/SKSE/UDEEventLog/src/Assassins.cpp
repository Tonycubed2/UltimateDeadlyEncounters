/* Enemy assassins for Ultimate Deadly Encounters (tonycubed2).

   Based on Enemy Sneak Attacks 1.0.1 by nekomancer519 (https://www.nexusmods.com/skyrimspecialedition/mods/204741),
   used with the author's permission.
   SPDX-License-Identifier: GPL-3.0-or-later, with the modding exceptions of CommonLibSSE-NG.
   Copyright (C) 2026 nekomancer519. Changes for UDE Copyright (C) 2026 tonycubed2.

   What UDE changed:
   - Only UDE's Mephala assassins and enemies with Sneak 80 or more (F1 slider) may stalk the player.
   - At most one stalker per fight (F1 slider, default 1).
   - A random cooldown between assassin fights, 2 to 5 game days by default (F1 sliders), kept in the SKSE co-save.
   - Never a killing blow: no throat slit and no direct kill. A sneak attack never takes the player below a share of
     their health (F1 slider), so Death is Highly Overrated and similar mods keep handling death.
   - No SPID: the vanilla Sneak perk multipliers come from the enemy's own Sneak skill.
   - Settings in the F1 menu (SKSE Menu Framework) instead of an MCM.

   How it works: an eligible enemy fighting the player rolls once whether it stalks. A stalker crouches, keeps to the
   player's blind spot and cannot attack until it has been unseen long enough (5 s at Sneak 25, 2 s at Sneak 100).
   Each quarter second the player may notice it (distance, light, movement, Sneak against Sneak). Noticed for 1.5 s
   or seen up close, it is exposed and fights normally. Its first hit while armed gets the sneak attack multiplier. */

#include "Assassins.h"

#include <optional>
#include <random>
#include <ranges>
#include <shared_mutex>

#include "SKSEMenuFramework.h"

// ============================================================================ rules (no game types)
namespace Rules
{
	inline float Lerp(float a, float b, float t) { return a + (b - a) * std::clamp(t, 0.f, 1.f); }
	// Seconds unseen before a strike counts. 5 s at Sneak 25, 2 s at 100; each Stealth rank trims it.
	inline float RequiredSeconds(float sneak, int stealthRanks, float scale)
	{
		return std::max(1.f, std::max(2.f, Lerp(5.f, 2.f, (sneak - 25.f) / 75.f) - .2f * float(stealthRanks)) * scale);
	}
	// Percent chance that an enemy in the pool chooses to stalk in a given fight.
	inline float StalkChance(float sneak, bool assassin, float minSneak, float scale)
	{
		const float needed = assassin ? std::min(minSneak, 15.f) : minSneak;
		if (sneak < needed) {
			return 0.f;
		}
		return std::clamp(((sneak - 15.f) * 1.1f + (assassin ? 40.f : 0.f)) * scale, 0.f, 95.f);
	}
	struct Look
	{
		bool  onScreen{}, lineOfSight{}, moving{}, running{}, muffled{}, silent{};
		float distance{}, light{ 50.f }, playerSneak{ 15.f }, enemySneak{ 25.f };
		int   stealthRanks{};
	};
	// Probability per second that the player notices the enemy.
	inline float NoticePerSecond(const Look& l)
	{
		const float skill = (l.playerSneak - l.enemySneak - 6.f * float(l.stealthRanks)) / 100.f;
		if (l.onScreen && l.lineOfSight) {
			if (l.distance <= 350.f) {
				return 1.f;  // right in front of you
			}
			const float range = Lerp(1.f, .08f, (l.distance - 350.f) / 3650.f);
			const float light = Lerp(.35f, 1.2f, l.light / 100.f);
			const float motion = l.running ? 1.4f : l.moving ? 1.f : .6f;
			return std::clamp(range * light * motion * (1.f + skill), .03f, 1.f);
		}
		// Out of view: only noise gives them away.
		if (l.silent || !l.moving || l.distance > 500.f) {
			return 0.f;
		}
		const float noise = (l.running ? .35f : .06f) * (l.muffled ? .5f : 1.f);
		return std::clamp(noise * (1.f + skill), 0.f, 1.f);
	}
	inline float PerTick(float perSecond, float dt)
	{
		if (perSecond >= 1.f) {
			return 1.f;
		}
		return 1.f - std::pow(1.f - std::max(0.f, perSecond), dt);
	}
	inline float ScaleMultiplier(float vanilla, float scale, float cap)
	{
		return std::clamp(1.f + (vanilla - 1.f) * scale, 1.f, std::max(1.f, cap));
	}
	// Attacker is in the rear 180 degrees of a victim facing `heading` (radians, 0 = +Y, clockwise).
	inline bool Behind(float heading, float dx, float dy) { return std::sin(heading) * dx + std::cos(heading) * dy < 0.f; }
}

// ============================================================================ settings (F1 menu, UDE_Assassins.ini)
namespace Settings
{
	constexpr auto Path = "Data/SKSE/Plugins/UDE_Assassins.ini";
	struct Option
	{
		const char*        name;
		float              initial, minimum, maximum;
		std::atomic<float> value;
		Option(const char* n, float i, float lo, float hi) : name(n), initial(i), minimum(lo), maximum(hi), value(i) {}
	};
	inline Option Enabled{ "Enabled", 1, 0, 1 }, PerFight{ "AssassinsPerFight", 1, 1, 5 }, CooldownMinDays{ "CooldownMinDays", 2, 0, 30 },
		CooldownMaxDays{ "CooldownMaxDays", 5, 0, 30 },
		MinSneak{ "MinSneak", 80, 0, 100 }, HealthLeft{ "HealthLeftPercent", 10, 1, 50 }, ChanceScale{ "ChanceScale", 1, 0, 3 },
		TimeScale{ "TimeScale", 1, .25f, 3 }, DamageScale{ "DamageScale", 1, 0, 3 }, MaxMultiplier{ "MaxMultiplier", 15, 1, 30 },
		Vanish{ "Vanish", 1, 0, 1 }, QuietStart{ "QuietStart", 1, 0, 1 }, Announce{ "Announce", 1, 0, 1 }, Debug{ "Debug", 0, 0, 1 };
	inline std::array<Option*, 14> all{ &Enabled, &PerFight, &CooldownMinDays, &CooldownMaxDays, &MinSneak, &HealthLeft, &ChanceScale, &TimeScale,
		&DamageScale, &MaxMultiplier, &Vanish, &QuietStart, &Announce, &Debug };
	inline std::mutex fileMutex;
	inline bool On(const Option& o) { return o.value.load() >= .5f; }
	inline Option* Find(std::string_view name)
	{
		for (auto* o : all) {
			if (_stricmp(std::string(name).c_str(), o->name) == 0) {
				return o;
			}
		}
		return nullptr;
	}
	inline bool Assign(Option& o, float v)
	{
		if (!std::isfinite(v)) {
			return false;
		}
		o.value = std::clamp(v, o.minimum, o.maximum);
		return true;
	}
	inline void Load()
	{
		std::scoped_lock lock(fileMutex);
		std::ifstream    in(Path);
		std::string      line;
		while (std::getline(in, line)) {
			line = line.substr(0, line.find(';'));
			const auto eq = line.find('=');
			if (eq == std::string::npos) {
				continue;
			}
			std::string key = line.substr(0, eq);
			std::erase_if(key, [](unsigned char c) { return std::isspace(c) != 0; });
			auto* o = Find(key);
			if (!o) {
				logger::warn("Assassins: unknown setting {}", key);
				continue;
			}
			try {
				Assign(*o, std::stof(line.substr(eq + 1)));
			} catch (const std::exception&) {
				logger::warn("Assassins: invalid setting {}", line);
			}
		}
	}
	inline bool Save()
	{
		std::scoped_lock lock(fileMutex);
		std::ofstream    out(Path, std::ios::trunc);
		if (!out) {
			logger::error("Assassins: could not save {}", Path);
			return false;
		}
		out << "; Ultimate Deadly Encounters - enemy assassins. Change these in the F1 menu (SKSE Menu Framework).\n";
		for (auto* o : all) {
			out << o->name << " = " << o->value.load() << "\n";
		}
		return true;
	}
}

namespace Assassins
{
	namespace
	{
		constexpr auto Plugin = "SOTFull.esp";
		// Private marker (unused HitData bit). The real kSneakAttack flag makes the game show the player's own
		// "Sneak attack for Nx damage" message and award the player Sneak experience, whoever attacked.
		constexpr auto EnemySneak = static_cast<RE::HitData::Flag>(1 << 30);
		enum class Phase
		{
			None,
			Waiting,
			Stalking,
			Exposed
		};
		struct Stalker
		{
			RE::ActorHandle       handle;
			Phase                 phase{ Phase::None };
			float                 unseen{}, exposed{}, cooldown{}, idle{}, grace{}, commit{};
			float                 landed{};
			int                   hush{}, ranks{};
			bool                  assassin{}, armed{}, onScreen{}, shadowing{};
			RE::TESCombatStyle*   previousStyle{};
		};
		std::recursive_mutex                   mutex;
		std::unordered_map<RE::FormID, Stalker> stalkers;
		RE::TESCombatStyle*                    stalkStyle{};
		RE::TESFaction*                        falmerFaction{};
		std::array<RE::BGSPerk*, 5>            stealth{};
		RE::BGSPerk *                          muffledPerk{}, *silencePerk{}, *shadowWarriorPerk{};
		std::array<RE::TESBoundObject*, 2>     rings{};  // UDE's Mephala assassins carry one of these (SOT_Assassins.psc)
		RE::BGSSoundDescriptorForm*            strikeSound{};
		std::atomic_bool                       ready{ false };
		std::mt19937                           rng{ std::random_device{}() };
		float                                  tickTimer{};

		// rarity: stalkers chosen in the current fight, and the game day the next assassin fight may come
		std::atomic<int>   fightStalkers{ 0 };
		std::atomic<float> cooldownUntil{ 0.f };
		float              outOfCombat{};

		// Stalkers who have not been unseen long enough yet. Own lock: read from animation code on any thread.
		std::shared_mutex              holdMutex;
		std::unordered_set<RE::FormID> holding;
		void Hold(RE::FormID id, bool on)
		{
			std::unique_lock lock(holdMutex);
			if (on) {
				holding.insert(id);
			} else {
				holding.erase(id);
			}
		}

		bool  Debug() { return Settings::On(Settings::Debug); }
		float Roll() { return std::uniform_real_distribution<float>(0.f, 1.f)(rng); }
		bool  HasPerk(RE::Actor* a, RE::BGSPerk* p) { return p && a->HasPerk(p); }
		float Sneak(RE::Actor* a) { return a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kSneak); }
		float Today()
		{
			auto* c = RE::Calendar::GetSingleton();
			return c ? c->GetDaysPassed() : 0.f;
		}
		float Gmst(const char* name, float fallback)
		{
			auto* c = RE::GameSettingCollection::GetSingleton();
			auto* s = c ? c->GetSetting(name) : nullptr;
			return s && s->GetType() == RE::Setting::Type::kFloat ? s->GetFloat() : fallback;
		}
		// Vanilla Sneak perks by skill, the levels SPID handed them out at in Enemy Sneak Attacks.
		int StealthRanks(RE::Actor* a)
		{
			const float sk = Sneak(a);
			int         bySkill = 0;
			for (const float need : { 15.f, 20.f, 40.f, 60.f, 80.f }) {
				bySkill += sk >= need;
			}
			int byPerk = 0;
			for (auto* p : stealth) {
				byPerk += HasPerk(a, p);
			}
			return std::max(bySkill, byPerk);
		}
		bool Muffled(RE::Actor* a) { return HasPerk(a, muffledPerk) || Sneak(a) >= 30.f; }
		bool Silent(RE::Actor* a) { return HasPerk(a, silencePerk) || Sneak(a) >= 70.f; }
		bool ShadowWarrior(RE::Actor* a, bool assassin) { return HasPerk(a, shadowWarriorPerk) || Sneak(a) >= 90.f || (assassin && Sneak(a) >= 60.f); }
		bool MephalaAssassin(RE::Actor* a)
		{
			if (!rings[0] && !rings[1]) {
				return false;
			}
			const auto counts = a->GetInventoryCounts([](RE::TESBoundObject& o) { return &o == rings[0] || &o == rings[1]; });
			for (const auto& [item, count] : counts) {
				if (count > 0) {
					return true;
				}
			}
			return false;
		}
		bool OneHanded(const RE::TESObjectWEAP* w)
		{
			if (!w) {
				return false;
			}
			using T = RE::WEAPON_TYPE;
			const auto t = w->GetWeaponType();
			return t == T::kOneHandSword || t == T::kOneHandDagger || t == T::kOneHandAxe || t == T::kOneHandMace;
		}
		bool              Ranged(const RE::TESObjectWEAP* w) { return w && (w->IsBow() || w->IsCrossbow()); }
		RE::TESObjectWEAP* RightWeapon(RE::Actor* a)
		{
			auto* f = a->GetEquippedObject(false);
			return f ? f->As<RE::TESObjectWEAP>() : nullptr;
		}
		float BaseMultiplier(const RE::TESObjectWEAP* w)
		{
			using T = RE::WEAPON_TYPE;
			switch (w->GetWeaponType()) {
			case T::kOneHandSword:
				return Gmst("fCombatSneak1HSwordMult", 3);
			case T::kOneHandDagger:
				return Gmst("fCombatSneak1HDaggerMult", 3);
			case T::kOneHandAxe:
				return Gmst("fCombatSneak1HAxeMult", 3);
			case T::kOneHandMace:
				return Gmst("fCombatSneak1HMaceMult", 3);
			case T::kBow:
				return Gmst("fCombatSneakBowMult", 2);
			case T::kCrossbow:
				return Gmst("fCombatSneakCrossbowMult", 2);
			default:
				return 1;
			}
		}
		// The vanilla perk numbers without the perks: Backstab 6x (Sneak 30), Deadly Aim 3x (Sneak 40),
		// Assassin's Blade 15x with daggers (Sneak 80). Mephala assassins are trained killers and have them all.
		// Real perks the enemy has (or a perk overhaul's numbers) still count when they are higher.
		float Multiplier(RE::Actor* a, RE::TESObjectWEAP* w, RE::Actor* target, bool assassin)
		{
			float mult = BaseMultiplier(w);
			float perks = mult;
			RE::BGSEntryPoint::HandleEntryPoint(RE::BGSEntryPoint::ENTRY_POINT::kModSneakAttackMult, a, w, target, &perks);
			if (std::isfinite(perks)) {
				mult = std::max(mult, perks);
			}
			const float sk = Sneak(a);
			if (OneHanded(w)) {
				if (sk >= 30.f || assassin) {
					mult = std::max(mult, 6.f);
				}
				if (w->IsOneHandedDagger() && (sk >= 80.f || assassin)) {
					mult = std::max(mult, 15.f);
				}
			} else if (Ranged(w) && (sk >= 40.f || assassin)) {
				mult = std::max(mult, 3.f);
			}
			return mult;
		}
		// Never a killing blow: the largest multiplier that still leaves the player the set share of health.
		// Difficulty is counted at no less than 1x so the guess errs on the safe side.
		float SafeMultiplier(RE::Actor* player, float damage)
		{
			if (!(damage > 0.f)) {
				return 1.f;
			}
			auto*                 av = player->AsActorValueOwner();
			const float           health = av->GetActorValue(RE::ActorValue::kHealth);
			const float           maxHealth = std::max(health, av->GetPermanentActorValue(RE::ActorValue::kHealth));
			const float           keep = maxHealth * Settings::HealthLeft.value.load() / 100.f;
			constexpr std::array  names{ "fDiffMultHPToPCVE", "fDiffMultHPToPCE", "fDiffMultHPToPCN", "fDiffMultHPToPCH", "fDiffMultHPToPCVH", "fDiffMultHPToPCL" };
			auto*                 pc = RE::PlayerCharacter::GetSingleton();
			const auto            difficulty = static_cast<std::size_t>(std::clamp(pc ? pc->GetGameStatsData().difficulty : 2, 0, 5));
			const float           diff = std::max(1.f, Gmst(names[difficulty], 1.f));
			const float           room = health - keep;
			if (room <= damage * diff) {
				return 1.f;  // the plain blow already reaches the floor: no bonus, a normal hit
			}
			return room / (damage * diff);
		}
		// Vampires fight with a spell in hand; one who also carries a blade may draw it to ambush.
		RE::TESObjectWEAP* HiddenBlade(RE::Actor* a)
		{
			if (!a->HasKeywordString("Vampire")) {
				return nullptr;
			}
			RE::TESObjectWEAP* best = nullptr;
			for (auto& [item, data] : a->GetInventory([](RE::TESBoundObject& o) { return o.IsWeapon(); })) {
				if (auto* w = item->As<RE::TESObjectWEAP>(); data.first > 0 && OneHanded(w) && (!best || w->GetAttackDamage() > best->GetAttackDamage())) {
					best = w;
				}
			}
			return best;
		}
		bool Eligible(RE::Actor* a)
		{
			if (a->IsPlayerRef() || a->IsDead() || a->IsChild() || a->IsPlayerTeammate() || a->IsCommandedActor() || a->IsGuard() || a->IsOnMount()) {
				return false;
			}
			if (!a->HasKeywordString("ActorTypeNPC") && !(falmerFaction && a->IsInFaction(falmerFaction))) {
				return false;
			}
			auto* weapon = RightWeapon(a);
			if (!OneHanded(weapon) && !Ranged(weapon) && !HiddenBlade(a)) {
				return false;  // no two-handers or casters
			}
			auto* armor = a->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody);
			return !armor || !armor->IsHeavyArmor();
		}
		RE::CombatController* Controller(RE::Actor* a) { return a->GetActorRuntimeData().combatController; }
		bool                  FightingPlayer(RE::Actor* a, RE::PlayerCharacter* player)
		{
			auto* c = Controller(a);
			return c && !c->stoppedCombat && c->targetHandle == player->GetHandle();
		}
		struct View
		{
			RE::NiPoint3 position;
			float        yaw{};
			bool         third{};
		};
		View PlayerView(RE::PlayerCharacter* player)
		{
			View  v{ player->GetPosition(), player->GetAngleZ(), false };
			auto* camera = RE::PlayerCamera::GetSingleton();
			auto* eye = RE::Main::WorldRootCamera();
			if (camera && eye && !camera->IsInFirstPerson()) {
				const auto& m = eye->world.rotate.entry;  // NiCamera looks along its local X axis
				if (std::abs(m[0][0]) + std::abs(m[1][0]) > .05f) {
					v = { eye->world.translate, std::atan2(m[0][0], m[1][0]), true };
				}
			}
			return v;
		}
		bool OutOfView(const View& v, const RE::NiPoint3& p) { return Rules::Behind(v.yaw, p.x - v.position.x, p.y - v.position.y); }
		// Keep to the blind spot: at the player's back in first person, behind the camera in third.
		// Both engine calls drive the actor's movement controller (verified by nekomancer519 on 1.6.1170).
		void Shadow(RE::Actor* a, Stalker& s, RE::PlayerCharacter* player, bool on)
		{
			if (!on && !s.shadowing) {
				return;
			}
			if (on) {
				using Follow = void(RE::Actor*, const RE::ActorHandle&, const RE::NiPoint3&, const RE::NiPoint3&, float, float);
				static REL::Relocation<Follow> follow{ RELOCATION_ID(36870, 37894) };
				const auto  v = PlayerView(player);
				const float back = v.third ? 90.f : 125.f, h = player->GetAngleZ();
				const float x = v.position.x - std::sin(v.yaw) * back - player->GetPositionX(), y = v.position.y - std::cos(v.yaw) * back - player->GetPositionY();
				follow(a, player->GetHandle(), RE::NiPoint3{ x * std::cos(h) - y * std::sin(h), x * std::sin(h) + y * std::cos(h), 0.f }, RE::NiPoint3{}, 150.f, 25.f);
			} else {
				static REL::Relocation<void(RE::Actor*)> stop{ RELOCATION_ID(36871, 37895) };
				stop(a);
			}
			if (s.shadowing != on && Debug()) {
				logger::info("Assassins: {:08X} {} the player's blind spot", a->GetFormID(), on ? "keeps to" : "leaves");
			}
			s.shadowing = on;
		}
		void ReleaseStance(RE::Actor* a, Stalker& s)
		{
			if (a) {
				Shadow(a, s, nullptr, false);
			}
			if (auto* c = a ? Controller(a) : nullptr) {
				c->stance = RE::CombatController::COMBAT_STANCE::None;
				if (c->combatStyle == stalkStyle && s.previousStyle) {
					c->combatStyle = s.previousStyle;
				}
			}
			s.previousStyle = nullptr;
		}
		void SetPhase(RE::Actor* a, Stalker& s, Phase next, const char* why)
		{
			if (s.phase == next) {
				return;
			}
			if (s.phase == Phase::Stalking) {
				ReleaseStance(a, s);
			}
			if (Debug()) {
				logger::info("Assassins: {:08X} {} -> phase {} ({}), sneak {:.0f}", a->GetFormID(), a->GetName(), static_cast<int>(next), why, Sneak(a));
			}
			if (next == Phase::Exposed && s.phase == Phase::Stalking) {
				UDE::Log(std::format("Assassin {} was {}", a->GetName(), why));
			}
			Hold(a->GetFormID(), next == Phase::Stalking);
			if (next == Phase::Stalking && !OneHanded(RightWeapon(a)) && !Ranged(RightWeapon(a))) {
				if (auto* blade = HiddenBlade(a)) {
					RE::ActorEquipManager::GetSingleton()->EquipObject(a, blade);
				}
			}
			if (next == Phase::Stalking && !Ranged(RightWeapon(a))) {
				a->InterruptCast(false);
			}
			s.phase = next;
			s.commit = 0;
			s.unseen = 0;
			s.landed = 0;
			s.exposed = 0;
			s.armed = false;
			s.grace = 0;
			s.hush = next == Phase::Stalking ? 8 : 0;
		}
		bool OnScreen(RE::Actor* a)
		{
			auto* camera = RE::Main::WorldRootCamera();
			if (!camera) {
				return true;
			}
			const float height = a->GetHeight();
			for (const float part : { .15f, .5f, .9f }) {
				auto p = a->GetPosition();
				p.z += height * part;
				float x{}, y{}, z{};
				if (camera->WorldPtToScreenPt3(p, x, y, z, 1e-5f) && z > 0 && x >= 0 && x <= 1 && y >= 0 && y <= 1) {
					return true;
				}
			}
			return false;
		}
		Rules::Look Observe(RE::Actor* a, RE::PlayerCharacter* player, int ranks)
		{
			Rules::Look l;
			l.distance = a->GetPosition().GetDistance(player->GetPosition());
			l.onScreen = OnScreen(a);
			if (l.onScreen) {
				bool unused = false;
				l.lineOfSight = player->HasLineOfSight(a, unused);
			}
			const auto* st = a->AsActorState();
			l.moving = st->actorState1.movingBack || st->actorState1.movingForward || st->actorState1.movingLeft || st->actorState1.movingRight;
			l.running = l.moving && !a->IsSneaking() && !st->IsWalking();
			l.muffled = Muffled(a);
			l.silent = Silent(a);
			l.stealthRanks = ranks;
			l.playerSneak = Sneak(player);
			l.enemySneak = Sneak(a);
			if (auto* high = a->GetHighProcess(); high && std::isfinite(high->lightLevel) && high->lightLevel >= 0) {
				l.light = std::min(high->lightLevel, 150.f);
			}
			return l;
		}
		// May this enemy become a stalker now? One per fight (slider) and a game-day cooldown between assassin fights.
		bool SlotFree()
		{
			const int count = fightStalkers.load();
			if (count > 0) {
				return count < static_cast<int>(Settings::PerFight.value.load() + .5f);
			}
			return Today() >= cooldownUntil.load();
		}
		void TakeSlot()
		{
			if (fightStalkers.fetch_add(1) == 0) {
				// a random wait, so the player never knows exactly when the next assassin can come
				const float lo = std::min(Settings::CooldownMinDays.value.load(), Settings::CooldownMaxDays.value.load());
				const float hi = std::max(Settings::CooldownMinDays.value.load(), Settings::CooldownMaxDays.value.load());
				const float days = std::uniform_real_distribution<float>(lo, std::nextafter(hi, hi + 1.f))(rng);
				cooldownUntil = Today() + days;
				if (Debug()) {
					logger::info("Assassins: next assassin fight in {:.2f} game days", days);
				}
			}
		}
		void Tick(RE::PlayerCharacter* player, float dt)
		{
			// a fight ends after 10 s with the player out of combat
			if (player->IsInCombat()) {
				outOfCombat = 0;
			} else if ((outOfCombat += dt) > 10.f) {
				fightStalkers = 0;
			}
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			for (const auto& handle : lists->highActorHandles) {
				auto  ptr = handle.get();
				auto* a = ptr.get();
				if (!a) {
					continue;
				}
				const auto id = a->GetFormID();
				auto       it = stalkers.find(id);
				if (!FightingPlayer(a, player) || !Eligible(a)) {
					if (it == stalkers.end()) {
						continue;
					}
					auto& s = it->second;
					s.idle += dt;
					if (a->IsDead() || s.idle > 20.f) {
						SetPhase(a, s, Phase::None, "left combat");
						stalkers.erase(it);
					} else if (s.phase == Phase::Stalking && s.idle > 1.f) {
						SetPhase(a, s, Phase::Waiting, "no longer able to stalk");
					}
					continue;
				}
				if (it == stalkers.end()) {
					Stalker s;
					s.handle = a->GetHandle();
					s.assassin = MephalaAssassin(a);
					s.ranks = StealthRanks(a);
					const bool  inPool = s.assassin || Sneak(a) >= Settings::MinSneak.value.load();
					const bool  slot = inPool && SlotFree();
					const float chance = slot ? Rules::StalkChance(Sneak(a), s.assassin, Settings::MinSneak.value, Settings::ChanceScale.value) : 0.f;
					it = stalkers.emplace(id, s).first;
					if (chance > 0 && Roll() * 100.f < chance) {
						TakeSlot();
						SetPhase(a, it->second, Phase::Waiting, "chose stealth");
						UDE::Log(std::format("Assassin: {} ({}sneak {:.0f}) is stalking you", a->GetName(), s.assassin ? "Mephala assassin, " : "", Sneak(a)));
					} else if (inPool && Debug()) {
						logger::info("Assassins: {:08X} {} fights openly, sneak {:.0f}, chance {:.0f}%{}", id, a->GetName(), Sneak(a), chance, slot ? "" : " (no slot: one per fight or cooldown)");
					}
				}
				auto& s = it->second;
				s.idle = 0;
				if (s.phase == Phase::None) {
					continue;
				}
				const auto look = Observe(a, player, s.ranks);
				s.onScreen = look.onScreen && look.lineOfSight;
				const bool noticed = Roll() < Rules::PerTick(Rules::NoticePerSecond(look), dt);
				switch (s.phase) {
				case Phase::Waiting:  // looking for a chance to slip out of sight
					s.unseen = noticed ? 0.f : s.unseen + dt;
					if (s.unseen >= .75f) {
						SetPhase(a, s, Phase::Stalking, "unseen");
					}
					break;
				case Phase::Stalking:
					{
						// Seen from behind the camera they must cross your view to reach you: a strike already launched still counts.
						s.commit = std::max(0.f, s.commit - dt);
						if (s.commit > 0) {
							if (!noticed || s.commit > dt) {
								break;
							}
							s.armed = false;
						}
						if (noticed) {
							s.exposed += dt;
							s.unseen = 0;
							s.armed = false;
						} else {
							s.unseen += dt;
							s.exposed = std::max(0.f, s.exposed - dt * .25f);
						}
						if (s.exposed >= 1.5f || (noticed && s.onScreen && look.distance < 350.f)) {
							SetPhase(a, s, Phase::Exposed, "spotted");
							break;
						}
						const float need = Rules::RequiredSeconds(look.enemySneak, s.ranks, Settings::TimeScale.value);
						if (s.unseen >= need) {
							if (!s.armed && Debug()) {
								logger::info("Assassins: {:08X} armed after {:.1f}s", id, s.unseen);
							}
							if (!s.armed && PlayerView(player).third && OneHanded(RightWeapon(a))) {
								s.commit = 2.5f;
							}
							s.armed = true;
							s.grace = Ranged(RightWeapon(a)) ? 1.5f : .35f;
						} else {
							s.grace = std::max(0.f, s.grace - dt);
						}
						const bool waiting = !s.armed && s.grace <= 0;
						if (!Ranged(RightWeapon(a)) && a->IsCasting(nullptr)) {
							a->InterruptCast(false);  // no spells while creeping
						}
						Hold(id, waiting);  // wait for the moment instead of wasting it
						if (OneHanded(RightWeapon(a))) {
							const float rise = a->GetPositionZ() - player->GetPositionZ();
							if (!waiting || look.distance > 900.f || std::abs(rise) > 120.f) {
								Shadow(a, s, player, false);
							} else if (s.shadowing || (look.distance < 700.f && OutOfView(PlayerView(player), a->GetPosition()))) {
								Shadow(a, s, player, true);
							}
						} else {
							Shadow(a, s, player, false);
						}
						break;
					}
				case Phase::Exposed:
					s.cooldown += dt;
					if (Settings::On(Settings::Vanish) && ShadowWarrior(a, s.assassin) && s.cooldown >= 15.f && !s.onScreen) {
						s.cooldown = 0;
						SetPhase(a, s, Phase::Waiting, "Shadow Warrior");
					}
					break;
				default:
					break;
				}
				if (s.phase != Phase::Exposed) {
					s.cooldown = 0;
				}
			}
			std::erase_if(stalkers, [&](auto& e) {
				auto       p = e.second.handle.get();
				const bool gone = !p || !p->Is3DLoaded();
				if (gone) {
					Hold(e.first, false);
				}
				return gone;
			});
		}
		// Runs every frame so the combat behaviour tree cannot drop the crouch between ticks.
		void Maintain(RE::PlayerCharacter* player)
		{
			bool  allHidden = !stalkers.empty();
			auto& hud = player->GetInfoRuntimeData().actorsToDisplayOnTheHUDArray;
			for (auto& [id, s] : stalkers) {
				if (s.phase != Phase::Stalking) {
					if (s.idle == 0 && s.phase != Phase::None) {
						allHidden = false;
					}
					continue;
				}
				auto  ptr = s.handle.get();
				auto* a = ptr.get();
				auto* c = a ? Controller(a) : nullptr;
				if (!c) {
					continue;
				}
				// Jog to close a long gap out of earshot, then crouch for the approach.
				const float gap = a->GetPosition().GetDistance(player->GetPosition());
				const bool  catchUp = !s.onScreen && gap > (Ranged(RightWeapon(a)) ? 2500.f : 800.f);
				c->stance = catchUp ? RE::CombatController::COMBAT_STANCE::None : RE::CombatController::COMBAT_STANCE::Sneak;
				if (stalkStyle && c->combatStyle != stalkStyle && !Ranged(RightWeapon(a))) {
					s.previousStyle = c->combatStyle;
					c->combatStyle = stalkStyle;
				}
				if (!Settings::On(Settings::QuietStart)) {
					continue;
				}
				for (auto i = hud.size(); i-- > 0;) {
					if (hud[i] == s.handle) {
						hud.erase(hud.begin() + i);
					}
				}
				const float now = RE::AITimer::QTimer();
				if (c->state) {  // no taunts while creeping
					c->state->attackDialogueTimer = { now, 5.f };
					c->state->tauntDialogueTimer = { now, 5.f };
				}
				if (s.hush > 0) {
					--s.hush;
					a->StopCurrentDialogue();
				}
			}
			if (!allHidden || !Settings::On(Settings::QuietStart)) {
				return;
			}
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			// Any other hostile fighting the player means combat music should start normally.
			for (const auto& h : lists->highActorHandles) {
				auto p = h.get();
				if (p && FightingPlayer(p.get(), player)) {
					const auto it = stalkers.find(p->GetFormID());
					if (it == stalkers.end() || it->second.phase != Phase::Stalking) {
						return;
					}
				}
			}
			for (auto& [id, s] : stalkers) {
				auto  p = s.handle.get();
				auto* c = p ? Controller(p.get()) : nullptr;
				auto* g = c ? c->combatGroup : nullptr;
				if (g && g->musicState == 0xFF && g->musicThreatRatioTimer.timer != 0.f) {
					g->musicThreatRatioTimer.aiTimer = RE::AITimer::QTimer();
				}
			}
		}

		// ---------------------------------------------------------------- "Sneak attack for Nx damage!" on the right side
		// Mirrored from the player's own messages, with the HUD's own message clip, so font, size and fade match. UI thread.
		constexpr auto     NoticeClip = "_root.HUDMovieBaseInstance.MessagesBlock.UDE_Strike";
		std::atomic<float> noticeLeft{ 0.f };
		RE::GFxMovieView*  Hud()
		{
			auto* ui = RE::UI::GetSingleton();
			auto  menu = ui ? ui->GetMenu(RE::HUDMenu::MENU_NAME) : nullptr;
			return menu ? menu->uiMovie.get() : nullptr;
		}
		bool ShowNotice(const std::string& text)
		{
			auto*         movie = Hud();
			RE::GFxValue  block, clip, holder, field, old, depth, point;
			if (!movie) {
				return false;
			}
			if (!movie->GetVariable(&block, "_root.HUDMovieBaseInstance.MessagesBlock") || !block.IsDisplayObject()) {
				return false;
			}
			if (movie->GetVariable(&old, NoticeClip) && old.IsDisplayObject()) {
				old.Invoke("removeMovieClip");
			}
			if (!block.Invoke("getNextHighestDepth", &depth) || !depth.IsNumber()) {
				return false;
			}
			if (!block.AttachMovie(&clip, "MessageText", "UDE_Strike", static_cast<std::int32_t>(depth.GetNumber())) || !clip.IsDisplayObject()) {
				return false;
			}
			const auto number = [](RE::GFxValue& o, const char* name) {
				RE::GFxValue v;
				return o.GetMember(name, &v) && v.IsNumber() ? v.GetNumber() : std::numeric_limits<double>::quiet_NaN();
			};
			const auto fail = [&] {
				clip.Invoke("removeMovieClip");
				return false;
			};
			if (!clip.GetMember("TextFieldClip", &holder) || !holder.GetMember("tf1", &field) || !field.IsDisplayObject()) {
				return fail();
			}
			// Mirror the place of the player's messages about the middle of the visible screen, whatever its shape.
			movie->CreateObject(&point);
			point.SetMember("x", 0.);
			point.SetMember("y", 0.);
			block.Invoke("localToGlobal", nullptr, &point, 1);
			const auto   screen = movie->GetVisibleFrameRect();
			const double from = number(point, "x"), to = double(screen.left) + double(screen.right) - from;
			point.SetMember("x", to);
			block.Invoke("globalToLocal", nullptr, &point, 1);
			const double edge = number(point, "x"), left = number(holder, "_x") + number(field, "_x"), width = number(field, "_width");
			if (!std::isfinite(edge) || !std::isfinite(left) || !std::isfinite(width)) {
				return fail();
			}
			const bool right = edge > 0;
			field.SetMember("html", true);
			field.SetMember("textAutoSize", "shrink");
			field.SetMember("htmlText", std::format("<p align=\"{}\">{}</p>", right ? "right" : "left", text).c_str());
			clip.SetMember("_x", right ? edge - left - width : edge);
			return true;
		}
		void FadeNotice(float dt)  // the game's messages stay about 3 seconds, then fade
		{
			if (noticeLeft <= 0) {
				return;
			}
			noticeLeft = noticeLeft - dt;
			if (noticeLeft > 0) {
				return;
			}
			SKSE::GetTaskInterface()->AddUITask([] {
				RE::GFxValue clip;
				if (auto* m = Hud(); m && m->GetVariable(&clip, NoticeClip) && clip.IsDisplayObject()) {
					clip.GotoAndPlay("FadeOut");
				}
			});
		}
		// Same words as the player's own message, with the sneak attack sound played backwards.
		void Announce(float mult)
		{
			if (!Settings::On(Settings::Announce)) {
				return;
			}
			auto text = [](const char* name, const char* fallback) {
				auto* c = RE::GameSettingCollection::GetSingleton();
				auto* v = c ? c->GetSetting(name) : nullptr;
				return std::string(v && v->GetType() == RE::Setting::Type::kString && v->GetString() ? v->GetString() : fallback);
			};
			SKSE::GetTaskInterface()->AddUITask([line = std::format("{}{:.1f}{}", text("sSuccessfulSneakAttackMain", "Sneak attack for "), mult, text("sSuccessfulSneakAttackEnd", "X damage!"))] {
				if (ShowNotice(line)) {
					noticeLeft = 3.f;
				} else {
					RE::SendHUDMessage::ShowHUDMessage(line.c_str());  // a HUD without the usual message block
				}
			});
			if (auto* audio = RE::BSAudioManager::GetSingleton(); audio && strikeSound) {
				RE::BSSoundHandle handle;
				if (audio->GetSoundHandle(handle, strikeSound->soundDescriptor) && handle.IsValid()) {
					handle.Play();
				}
			}
		}

		// ---------------------------------------------------------------- hooks
		struct PlayerUpdate
		{
			static inline REL::Relocation<void(RE::PlayerCharacter*, float)> original;
			static void Thunk(RE::PlayerCharacter* player, float dt)
			{
				original(player, dt);
				Run(player, dt);
			}
			static void Run(RE::PlayerCharacter* player, float dt)
			{
				if (!ready || !std::isfinite(dt) || dt <= 0 || !player->Is3DLoaded()) {
					return;
				}
				FadeNotice(dt);
				std::scoped_lock lock(mutex);
				if (!Settings::On(Settings::Enabled) || player->IsDead()) {
					for (auto& [id, s] : stalkers) {
						if (auto p = s.handle.get(); p && s.phase == Phase::Stalking) {
							ReleaseStance(p.get(), s);
						}
					}
					stalkers.clear();
					{
						std::unique_lock hold(holdMutex);
						holding.clear();
					}
					return;
				}
				tickTimer += dt;
				if (tickTimer >= .25f) {
					Tick(player, std::min(tickTimer, 1.f));
					tickTimer = 0;
				}
				Maintain(player);
			}
		};
		// HitData::Populate -> vanilla sneak attack step (SE 42844 / AE 44016). Vanilla skips everyone but the player.
		// Weapon swings and projectiles build their HitData in separate functions, each with its own call.
		void ApplySneakBonus(RE::HitData* hit)
		{
			if (!ready || !hit || !Settings::On(Settings::Enabled) || hit->flags.any(EnemySneak, RE::HitData::Flag::kSneakAttack, RE::HitData::Flag::kBash)) {
				return;
			}
			auto target = hit->target.get();
			auto attacker = hit->aggressor.get();
			if (!target || !attacker || !target->IsPlayerRef() || attacker->IsPlayerRef() || (!OneHanded(hit->weapon) && !Ranged(hit->weapon))) {
				return;
			}
			std::scoped_lock lock(mutex);
			const auto       it = stalkers.find(attacker->GetFormID());
			if (it == stalkers.end() || it->second.phase != Phase::Stalking || (!it->second.armed && it->second.grace <= 0)) {
				return;
			}
			auto& s = it->second;
			float mult = Multiplier(attacker.get(), hit->weapon, target.get(), s.assassin);
			if (!std::isfinite(mult)) {
				return;
			}
			mult = Rules::ScaleMultiplier(mult, Settings::DamageScale.value, Settings::MaxMultiplier.value);
			const float wanted = mult;
			mult = std::min(mult, SafeMultiplier(target.get(), hit->totalDamage));
			if (mult <= 1.01f) {
				if (Debug()) {
					logger::info("Assassins: {:08X} sneak attack held back to a normal hit: the player has too little health left", attacker->GetFormID());
				}
				return;
			}
			hit->bonusHealthDamageMult = mult;
			hit->totalDamage *= mult;
			hit->flags.set(EnemySneak);
			s.landed = mult;
			if (Debug()) {
				logger::info("Assassins: {:08X} {} sneak attack x{:.1f} (wanted x{:.1f}), damage {:.0f}", attacker->GetFormID(), attacker->GetName(), mult, wanted, hit->totalDamage);
			}
			UDE::Log(std::format("Assassin {} landed a sneak attack: {:.1f}x damage{}", attacker->GetName(), mult, mult < wanted - .05f ? " (lowered so it cannot kill)" : ""));
			// When the bonus starts a kill move of its own, its damage never reaches PlayerDamage.
			if (attacker->IsInKillMove()) {
				s.landed = 0;
				Announce(mult);
			}
		}
		template <int Site>
		struct SneakBonus
		{
			static inline REL::Relocation<void(RE::HitData*)> original;
			static void Thunk(RE::HitData* hit)
			{
				original(hit);
				ApplySneakBonus(hit);
			}
		};
		struct PlayerDamage
		{
			static inline REL::Relocation<void(RE::Actor*, RE::Actor*, float)> original;
			static void Thunk(RE::Actor* target, RE::Actor* attacker, float damage)
			{
				if (ready && attacker) {
					std::scoped_lock lock(mutex);
					if (const auto it = stalkers.find(attacker->GetFormID()); it != stalkers.end() && it->second.phase == Phase::Stalking) {
						auto& s = it->second;
						if (s.landed > 1) {
							Announce(s.landed);
						}
						s.landed = 0;
						if (Debug()) {
							logger::info("Assassins: {:08X} hit the player, damage {:.1f}, armed {}", attacker->GetFormID(), damage, s.armed || s.grace > 0);
						}
						if (Ranged(RightWeapon(attacker))) {  // archers stay hidden but must re-earn it
							s.unseen = 0;
							s.armed = false;
							s.grace = 0;
							Hold(it->first, true);
						} else if (!s.armed && s.grace <= 0 && s.unseen < 1.5f) {
							s.unseen = 0;  // a swing begun before hiding
						} else {
							SetPhase(attacker, s, Phase::Exposed, "struck");
						}
					}
				}
				original(target, attacker, damage);
			}
		};
		struct AttackHold  // Character::NotifyAnimationGraph
		{
			static inline REL::Relocation<bool(RE::IAnimationGraphManagerHolder*, const RE::BSFixedString&)> original;
			static bool Thunk(RE::IAnimationGraphManagerHolder* holder, const RE::BSFixedString& event)
			{
				const std::string_view name = event.c_str() ? event.c_str() : "";
				const auto             begins = [&](std::string_view p) { return name.size() >= p.size() && _strnicmp(name.data(), p.data(), p.size()) == 0; };
				if (ready && (begins("attackStart") || begins("attackPowerStart") || begins("bashStart") || begins("bowAttackStart") || begins("crossbowAttackStart"))) {
					const auto*       actor = SKSE::stl::adjust_pointer<RE::Actor>(holder, -0x38);
					std::shared_lock lock(holdMutex);
					if (holding.contains(actor->GetFormID())) {
						return false;
					}
				}
				return original(holder, event);
			}
		};
		template <class T>
		T* Form(RE::FormID id, const char* plugin)
		{
			auto* f = RE::TESDataHandler::GetSingleton()->LookupForm<T>(id, plugin);
			if (!f) {
				logger::error("Assassins: missing form {:06X} in {}", id, plugin);
			}
			return f;
		}
		// Address of the one call to `callee` inside a function, or 0. If another mod already redirected that call,
		// the known offset is accepted as long as it still holds a call instruction.
		std::uintptr_t FindCall(const char* what, std::uintptr_t function, std::size_t size, std::uintptr_t callee, std::ptrdiff_t known)
		{
			const auto     isCall = [](std::uintptr_t at) { return *reinterpret_cast<const std::uint8_t*>(at) == 0xE8; };
			std::uintptr_t found = 0;
			int            count = 0;
			for (auto at = function; at + 5 <= function + size; ++at) {
				if (isCall(at) && at + 5 + *reinterpret_cast<const std::int32_t*>(at + 1) == callee) {
					found = at;
					++count;
				}
			}
			if (count == 1) {
				logger::info("Assassins: found {} at +{:X}", what, found - function);
				return found;
			}
			if (count == 0 && known && isCall(function + known)) {
				logger::info("Assassins: found {} at +{:X}, already hooked by another mod; chaining", what, known);
				return function + known;
			}
			logger::error("Assassins: could not place the {} hook ({} matches)", what, count);
			return 0;
		}
		void DataLoaded()
		{
			Settings::Load();
			stalkStyle = Form<RE::TESCombatStyle>(0x1FF3FF, Plugin);
			strikeSound = Form<RE::BGSSoundDescriptorForm>(0x1FF400, Plugin);
			rings = { Form<RE::TESBoundObject>(0x002D0C, Plugin), Form<RE::TESBoundObject>(0x002E26, Plugin) };
			falmerFaction = Form<RE::TESFaction>(0x02997E, "Skyrim.esm");
			constexpr std::array<RE::FormID, 5> ranks{ 0x0BE126, 0x0C07C6, 0x0C07C7, 0x0C07C8, 0x0C07C9 };
			for (std::size_t i = 0; i < ranks.size(); ++i) {
				stealth[i] = Form<RE::BGSPerk>(ranks[i], "Skyrim.esm");
			}
			muffledPerk = Form<RE::BGSPerk>(0x058213, "Skyrim.esm");
			silencePerk = Form<RE::BGSPerk>(0x105F24, "Skyrim.esm");
			shadowWarriorPerk = Form<RE::BGSPerk>(0x058214, "Skyrim.esm");
			// Find each call by what it calls, so small layout differences between game versions do not matter.
			const auto populate = FindCall("weapon hit", RELOCATION_ID(42832, 44001).address(), 0x3A0, RELOCATION_ID(42844, 44016).address(), REL::Relocate(0, 0x34E));
			const auto projectile = FindCall("projectile hit", RELOCATION_ID(42833, 44002).address(), 0x170, RELOCATION_ID(42844, 44016).address(), REL::Relocate(0, 0x10B));
			if (!populate || !projectile) {
				logger::error("Assassins: hit code not recognised on this game version; enemy assassins are inactive");
				return;
			}
			// write_call returns the current target, so another mod's hook at the same site is kept and chained.
			auto& trampoline = SKSE::GetTrampoline();
			SneakBonus<0>::original = trampoline.write_call<5>(populate, SneakBonus<0>::Thunk);
			SneakBonus<1>::original = trampoline.write_call<5>(projectile, SneakBonus<1>::Thunk);
			REL::Relocation<std::uintptr_t> table{ RE::VTABLE_PlayerCharacter[0] };
			PlayerUpdate::original = table.write_vfunc(0xAD, PlayerUpdate::Thunk);
			PlayerDamage::original = table.write_vfunc(0x104, PlayerDamage::Thunk);
			REL::Relocation<std::uintptr_t> graph{ RE::VTABLE_Character[3] };
			AttackHold::original = graph.write_vfunc(0x1, AttackHold::Thunk);
			ready = true;
			logger::info("Assassins: ready (combat style {}, sound {}, Mephala rings {}/{})", stalkStyle != nullptr, strikeSound != nullptr, rings[0] != nullptr, rings[1] != nullptr);
		}

		// ---------------------------------------------------------------- co-save: the cooldown survives save and load
		constexpr std::uint32_t SaveID = 'UDEA';
		constexpr std::uint32_t CooldownRecord = 'ACD1';
		void OnGameSaved(SKSE::SerializationInterface* a_intfc)
		{
			const float until = cooldownUntil.load();
			if (a_intfc->OpenRecord(CooldownRecord, 1)) {
				a_intfc->WriteRecordData(&until, sizeof(until));
			}
		}
		void OnGameLoaded(SKSE::SerializationInterface* a_intfc)
		{
			std::uint32_t type{}, version{}, length{};
			while (a_intfc->GetNextRecordInfo(type, version, length)) {
				if (type == CooldownRecord && version == 1 && length == sizeof(float)) {
					float until{};
					if (a_intfc->ReadRecordData(&until, sizeof(until)) == sizeof(until) && std::isfinite(until)) {
						cooldownUntil = until;
					}
				}
			}
		}
		void OnRevert(SKSE::SerializationInterface*)
		{
			cooldownUntil = 0.f;
			fightStalkers = 0;
		}

		// ---------------------------------------------------------------- F1 menu (SKSE Menu Framework)
		namespace Menu
		{
			using namespace ImGuiMCP;
			const ImVec4 kGood{ 0.45F, 0.85F, 0.50F, 1.0F };
			const ImVec4 kBad{ 1.0F, 0.40F, 0.35F, 1.0F };
			bool         dirty = false;

			void Help(const char* text)
			{
				if (IsItemHovered()) {
					SetTooltip("%s", text);
				}
			}
			void Toggle(Settings::Option& o, const char* label, const char* help)
			{
				bool v = Settings::On(o);
				if (Checkbox(label, &v)) {
					o.value = v ? 1.f : 0.f;
					dirty = true;
				}
				Help(help);
			}
			void SliderF(Settings::Option& o, const char* label, const char* format, const char* help)
			{
				float v = o.value;
				if (SliderFloat(label, &v, o.minimum, o.maximum, format)) {
					Settings::Assign(o, v);
				}
				if (IsItemDeactivatedAfterEdit()) {
					dirty = true;
				}
				Help(help);
			}
			void SliderI(Settings::Option& o, const char* label, const char* format, const char* help)
			{
				int v = static_cast<int>(o.value.load() + .5f);
				if (SliderInt(label, &v, static_cast<int>(o.minimum), static_cast<int>(o.maximum), format)) {
					Settings::Assign(o, static_cast<float>(v));
				}
				if (IsItemDeactivatedAfterEdit()) {
					dirty = true;
				}
				Help(help);
			}
			void Default(const char* label)
			{
				if (Button(label)) {
					for (auto* o : Settings::all) {
						o->value = o->initial;
					}
					dirty = true;
				}
			}

			void __stdcall Render()
			{
				if (!ready) {
					TextColored(kBad, "Enemy assassins are not active on this game version (see UDEEventLog.log).");
					return;
				}
				SeparatorText("Enemy assassins");
				TextWrapped("Rare enemies who sneak up on you and land a real sneak attack. Only UDE's Mephala assassins and enemies with a high Sneak skill do it, at most one per fight, with days between assassin fights.");
				Toggle(Settings::Enabled, "Enemy assassins", "Turns enemy sneak attacks on or off.");
				SliderI(Settings::PerFight, "Assassins per fight", "%d", "How many enemies may stalk you in one fight. Default 1.");
				SliderF(Settings::CooldownMinDays, "Shortest wait between assassin fights", "%.1f days", "After an assassin fight, the next one waits a random number of game days between the shortest and longest wait. Default 2.");
				SliderF(Settings::CooldownMaxDays, "Longest wait between assassin fights", "%.1f days", "After an assassin fight, the next one waits a random number of game days between the shortest and longest wait. Default 5.");
				SliderI(Settings::MinSneak, "Sneak needed (other enemies)", "%d", "Enemies need at least this Sneak skill to stalk you. UDE's Mephala assassins always can. Default 80.");
				SliderI(Settings::HealthLeft, "Health left after a sneak attack", "%d%%", "A sneak attack never takes you below this share of your health, so it never kills you outright. Default 10%.");

				SeparatorText("Tuning");
				SliderF(Settings::ChanceScale, "Stalk chance", "%.2fx", "How often an enemy who may stalk you chooses to. 1.00x: about 72% at Sneak 80.");
				SliderF(Settings::TimeScale, "Time unseen", "%.2fx", "How long a stalker must stay unseen before it can strike. 1.00x is 5 seconds for novices and 2 for masters.");
				SliderF(Settings::DamageScale, "Sneak bonus", "%.2fx", "Scales the bonus part of the sneak attack multiplier.");
				SliderF(Settings::MaxMultiplier, "Highest multiplier", "%.0fx", "Cap on any enemy sneak attack. 15x is the vanilla Assassin's Blade with a dagger.");

				SeparatorText("Options");
				Toggle(Settings::Vanish, "Vanish mid-fight", "Master stalkers (Sneak 90, or Mephala assassins with Sneak 60) can hide again 15 seconds after being spotted.");
				Toggle(Settings::QuietStart, "Hide warnings", "No compass dot, battle cry or combat music while every enemy is still hidden.");
				Toggle(Settings::Announce, "Sneak attack message", "Shows the damage multiplier and plays a reversed sneak attack sound when an enemy sneak attack hits you.");
				Toggle(Settings::Debug, "Debug log", "Writes stalker decisions to UDEEventLog.log.");
				Default("Reset to defaults");

				SeparatorText("Status");
				if (cooldownUntil.load() > Today()) {
					TextDisabled("Waiting: the next assassin fight comes after a random wait (not shown, so it stays a surprise).");
				} else {
					TextColored(kGood, "An assassin may come in your next fight.");
				}
				TextDisabled("Stalkers this fight: %d", fightStalkers.load());
				if (Button("Clear the wait")) {
					cooldownUntil = 0.f;
				}
				Help("Lets an assassin come in the next fight.");

				if (dirty) {
					dirty = false;
					Settings::Save();
				}
			}

			void Register()
			{
				if (!SKSEMenuFramework::IsInstalled()) {
					logger::info("Assassins: SKSE Menu Framework not installed, no F1 page (settings from UDE_Assassins.ini)");
					return;
				}
				SKSEMenuFramework::SetSection("Ultimate Deadly Encounters");
				SKSEMenuFramework::AddSectionItem("Enemy Assassins", Render);
				logger::info("Assassins: page added to the F1 menu");
			}
		}
	}

	void OnPluginLoad()
	{
		if (auto* ser = SKSE::GetSerializationInterface()) {
			ser->SetUniqueID(SaveID);
			ser->SetSaveCallback(OnGameSaved);
			ser->SetLoadCallback(OnGameLoaded);
			ser->SetRevertCallback(OnRevert);
		}
	}

	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) {
			return;
		}
		switch (a_msg->type) {
		case SKSE::MessagingInterface::kPostLoad:
			Menu::Register();
			break;
		case SKSE::MessagingInterface::kDataLoaded:
			DataLoaded();
			break;
		case SKSE::MessagingInterface::kSaveGame:
			{  // never write our crouch, combat style or follow order into a save; re-applied next frame
				std::scoped_lock lock(mutex);
				for (auto& [id, s] : stalkers) {
					if (auto p = s.handle.get(); p && s.phase == Phase::Stalking) {
						ReleaseStance(p.get(), s);
					}
				}
				break;
			}
		case SKSE::MessagingInterface::kPreLoadGame:
		case SKSE::MessagingInterface::kNewGame:
			{
				std::scoped_lock lock(mutex);
				stalkers.clear();
				tickTimer = 0;
				outOfCombat = 0;
				fightStalkers = 0;
				std::unique_lock hold(holdMutex);
				holding.clear();
				break;
			}
		default:
			break;
		}
	}
}
