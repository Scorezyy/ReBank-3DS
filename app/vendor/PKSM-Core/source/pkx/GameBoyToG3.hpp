#pragma once

#include "GameBoyToG3Tables.hpp"
#include "pkx/PK3.hpp"
#include "sav/Sav.hpp"
#include "utils/i18n.hpp"
#include "utils/random.hpp"
#include "utils/utils.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>
#include <span>

namespace pksm::internal
{
    // Game Boy Pokemon have no official way into Gen 3-5. They are rebuilt on a real Gen 3 encounter of the same
    // species, the same way the server does it: hatched where possible, because the PID and IVs of an egg are free.
    // The others use their static or wild encounter with the closest IVs its random numbers allow.
    namespace gb
    {
        struct Roll
        {
            u32 pid;
            u32 ivs; // HP, Atk, Def, Spe, SpA, SpD with five bits each
        };

        class Lcrng
        {
        public:
            constexpr Lcrng(u32 seed, u32 multiplier, u32 increment)
                : state(seed), multiplier(multiplier), increment(increment)
            {
            }

            constexpr u32 next()
            {
                state = state * multiplier + increment;
                return state >> 16;
            }

        private:
            u32 state;
            u32 multiplier;
            u32 increment;
        };

        inline Roll roll(Origin origin, u32 seed)
        {
            if (origin == Origin::Colosseum)
            {
                Lcrng rng(seed, 0x343FD, 0x269EC3);
                const u32 first  = rng.next() & 0x7FFF;
                const u32 second = rng.next() & 0x7FFF;
                rng.next(); // ability
                const u32 high = rng.next();
                return {(high << 16) | rng.next(), (second << 15) | first};
            }
            Lcrng rng(seed, 0x41C64E6D, 0x6073);
            const u32 low    = rng.next();
            const u32 high   = rng.next();
            const u32 first  = rng.next() & 0x7FFF;
            const u32 second = rng.next() & 0x7FFF;
            const u32 pid    = origin == Origin::Unown ? (low << 16) | high : (high << 16) | low;
            return {pid, (second << 15) | first};
        }

        inline bool isShiny(u32 pid, u16 tid, u16 sid)
        {
            return ((pid >> 16) ^ (pid & 0xFFFF) ^ tid ^ sid) < 8;
        }

        // Colosseum draws both trainer IDs right after the name screen, so the secret ID follows from the public one
        inline u16 colosseumSecretId(u16 tid)
        {
            constexpr u32 PREV_MULTIPLIER = 0xB9B33155;
            constexpr u32 PREV_INCREMENT  = 0xA170F641;
            constexpr u32 NAME_SCREEN     = 1000;
            constexpr u32 BALL_THRESHOLD  = 0x1999;
            const u16 start               = randomNumber(0, 0xFFFF);
            for (u32 i = 0; i <= 0xFFFF; i++)
            {
                const u32 drawn = (u32(tid) << 16) | u16(start + i);
                Lcrng back(drawn, PREV_MULTIPLIER, PREV_INCREMENT);
                for (u32 step = 0; step < NAME_SCREEN; step++)
                {
                    back.next();
                }
                bool reachable = true;
                for (int frame = 0; frame < 4; frame++)
                {
                    reachable = back.next() > BALL_THRESHOLD && reachable;
                }
                if (reachable)
                {
                    return Lcrng(drawn, 0x343FD, 0x269EC3).next();
                }
            }
            return 0;
        }

        inline std::span<const MoveLevel> movesOf(Species species, Generation target)
        {
            const u16 index = u16(species);
            if (target == Generation::FIVE)
            {
                return std::span(MOVES_5).subspan(
                    MOVE_OFFSETS_5[index], MOVE_OFFSETS_5[index + 1] - MOVE_OFFSETS_5[index]);
            }
            if (target == Generation::FOUR)
            {
                return std::span(MOVES_4).subspan(
                    MOVE_OFFSETS_4[index], MOVE_OFFSETS_4[index + 1] - MOVE_OFFSETS_4[index]);
            }
            return std::span(MOVES_3).subspan(
                MOVE_OFFSETS_3[index], MOVE_OFFSETS_3[index + 1] - MOVE_OFFSETS_3[index]);
        }

        // Pal Park and the Poke Transfer refuse HMs
        inline bool staysBehind(Move move, Generation target)
        {
            static constexpr std::array<Move, 7> hms = {Move::Cut, Move::Fly, Move::Surf, Move::Strength,
                Move::Flash, Move::RockSmash, Move::Waterfall};
            return (target != Generation::THREE && std::find(hms.begin(), hms.end(), move) != hms.end()) ||
                   (target == Generation::FIVE && move == Move::Whirlpool);
        }

        template <typename GameBoyPkm>
        void setMoves(PK3& pk3, const GameBoyPkm& source, u8 level, Generation target)
        {
            const auto known = movesOf(source.species(), target);
            const auto legal = [&](Move move)
            {
                return !staysBehind(move, target) &&
                       std::any_of(known.begin(), known.end(),
                           [&](const MoveLevel& entry) { return Move{entry.move} == move && entry.level <= level; });
            };
            u8 slot = 0;
            for (u8 i = 0; i < 4; i++)
            {
                if (source.move(i) != Move::None && legal(source.move(i)))
                {
                    pk3.move(slot, source.move(i));
                    pk3.PPUp(slot, source.PPUp(i));
                    slot++;
                }
            }
            if (slot > 0)
            {
                return;
            }
            const MoveLevel* first = nullptr;
            for (const MoveLevel& entry : known)
            {
                if (!staysBehind(Move{entry.move}, target) && (!first || entry.level < first->level))
                {
                    first = &entry;
                }
            }
            if (first)
            {
                pk3.move(0, Move{first->move});
            }
        }

        template <typename GameBoyPkm>
        bool hatch(PK3& pk3, const GameBoyPkm& source)
        {
            constexpr int MAX_TRIES = 200000;
            // Nidoran share one egg group, so bit 15 of the PID decides which of the two hatches
            const bool nidoran =
                source.species() >= Species::NidoranF && source.species() <= Species::Nidoking;
            for (int i = 0; i < MAX_TRIES; i++)
            {
                const u32 high = randomNumber(0, 0xFFFF);
                const u32 low  = source.shiny() ? (high ^ source.TID() ^ randomNumber(0, 7)) & 0xFFFF
                                                : randomNumber(0, 0xFFFF);
                // Shiny PIDs with an empty third byte look like Gen 5 gifts
                if (isShiny((high << 16) | low, source.TID(), 0) != source.shiny() || low < 0x100)
                {
                    continue;
                }
                pk3.PID((high << 16) | low);
                if (pk3.gender() == source.gender() &&
                    (!nidoran || ((low & 0x8000) == 0) == (source.gender() == Gender::Female)))
                {
                    return true;
                }
            }
            return false;
        }

        template <typename GameBoyPkm>
        bool encounter(PK3& pk3, const GameBoyPkm& source, Origin origin)
        {
            constexpr int SAMPLES   = 60000;
            constexpr int MAX_TRIES = 600000;
            const std::array<u8, 6> wanted = {source.iv(Stat::HP), source.iv(Stat::ATK),
                source.iv(Stat::DEF), source.iv(Stat::SPD), source.iv(Stat::SPATK),
                source.iv(Stat::SPDEF)};
            const u16 tid      = pk3.TID();
            const u16 sid      = pk3.SID();
            const bool shiny   = source.shiny();
            const bool unown   = origin == Origin::Unown;
            const u16 form     = source.alternativeForm();
            const u32 seed     = randomNumber(0, 0xFFFFFFFF);
            int bestDistance   = -1;
            Roll best          = {};
            for (int i = 0; i < MAX_TRIES && (i < SAMPLES || bestDistance < 0); i++)
            {
                const Roll candidate = roll(origin, seed + u32(i) * 0x9E3779B9);
                if (isShiny(candidate.pid, tid, sid) != shiny ||
                    (unown && PK3::getUnownForm(candidate.pid) != form))
                {
                    continue;
                }
                int distance = 0;
                for (int stat = 0; stat < 6; stat++)
                {
                    distance +=
                        std::abs(int((candidate.ivs >> (stat * 5)) & 0x1F) - (wanted[stat] * 2 + 1));
                }
                if (bestDistance < 0 || distance < bestDistance)
                {
                    bestDistance = distance;
                    best         = candidate;
                }
            }
            if (bestDistance < 0)
            {
                return false;
            }
            static constexpr std::array<Stat, 6> order = {
                Stat::HP, Stat::ATK, Stat::DEF, Stat::SPD, Stat::SPATK, Stat::SPDEF};
            for (int stat = 0; stat < 6; stat++)
            {
                pk3.iv(order[stat], (best.ivs >> (stat * 5)) & 0x1F);
            }
            pk3.PID(best.pid);
            return true;
        }

        inline Language languageOf(Language source, Species species, Language save)
        {
            // Mew only exists on the Japanese Old Sea Map
            if (source == Language::JPN || species == Species::Mew)
            {
                return Language::JPN;
            }
            return save >= Language::ENG && save <= Language::SPA && save != Language::UNUSED ? save
                                                                                              : Language::ENG;
        }
    }

    template <typename GameBoyPkm>
    std::unique_ptr<PK3> gameBoyToG3(const GameBoyPkm& source, Sav& save, Generation target)
    {
        const Species species = source.species();
        if (species == Species::None || species > Species::Celebi || source.egg())
        {
            return nullptr;
        }
        const gb::Encounter& origin = gb::ENCOUNTERS[u16(species)];
        if (origin.origin == gb::Origin::None)
        {
            return nullptr;
        }

        const Language language = gb::languageOf(source.language(), species, save.language());
        const bool hatched      = origin.origin == gb::Origin::Egg;
        const u8 level          = std::max(source.level(), origin.minimumLevel);

        auto pk3 = PKX::getPKM<Generation::THREE>(nullptr, PK3::BOX_LENGTH);
        pk3->species(species);
        pk3->language(language);
        pk3->TID(source.TID());
        pk3->SID(origin.origin == gb::Origin::Colosseum ? gb::colosseumSecretId(source.TID()) : 0);
        pk3->experience(source.experience());
        if (level != source.level())
        {
            pk3->level(level);
        }
        pk3->version(GameVersion{origin.version});
        pk3->ball(Ball::Poke);
        pk3->metLocation(origin.origin == gb::Origin::Unown
                             ? gb::UNOWN_LOCATIONS[source.alternativeForm() % 28]
                             : origin.location);
        pk3->metLevel(hatched ? 0 : origin.level);
        pk3->fatefulEncounter(origin.fateful);
        pk3->otFriendship(hatched ? 120 : pk3->baseFriendship());
        pk3->otGender(source.otGender());
        if (origin.origin == gb::Origin::Colosseum)
        {
            pk3->ribbon(Ribbon::National, true);
        }

        // In-game trades store a single placeholder that the Game Boy prints as "TRAINER"
        if (source.transferOT(Language::ITA) == "Allenatore")
        {
            pk3->otName(language == Language::JPN ? "\u30c8\u30ec\u30fc\u30ca\u30fc" : "TRAINER");
        }
        else if (language == Language::JPN)
        {
            const std::u16string trainer = StringUtils::UTF8toUCS2(source.otName());
            pk3->otName(StringUtils::UCS2toUTF8(trainer.substr(0, 5)));
        }
        else
        {
            pk3->otName(source.otName());
        }

        if (hatched)
        {
            for (Stat stat : {Stat::HP, Stat::ATK, Stat::DEF, Stat::SPD, Stat::SPATK, Stat::SPDEF})
            {
                pk3->iv(stat, source.iv(stat) * 2 + 1);
            }
        }
        if (hatched ? !gb::hatch(*pk3, source) : !gb::encounter(*pk3, source, origin.origin))
        {
            return nullptr;
        }
        // Granbull lists the same ability twice in Gen 3 and still keeps the bit there
        pk3->abilityBit((pk3->PID() & 1) == 1 &&
                        ((species == Species::Granbull && target == Generation::THREE) || (pk3->abilities(1) != Ability::None &&
                                                             pk3->abilities(1) != pk3->abilities(0))));

        const std::string name = StringUtils::toUpper(species.localize(language));
        const bool keepsName   = source.nicknamed() && !source.nickname().empty() &&
                               (language != Language::JPN || source.language() == Language::JPN);
        pk3->nickname(keepsName ? source.nickname() : name);

        gb::setMoves(*pk3, source, level, target);
        pk3->healPP();
        pk3->refreshChecksum();
        return pk3;
    }
}
