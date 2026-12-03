/*
    GSP for the Taurion blockchain game
    Copyright (C) 2019-2021  Autonomous Worlds Ltd

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "fighter.hpp"

#include "building.hpp"
#include "character.hpp"
#include "dbtest.hpp"
#include "faction.hpp"

#include "hexagonal/coord.hpp"
#include "proto/combat.pb.h"

#include <gtest/gtest.h>

namespace pxd
{
namespace
{

class FighterTableTests : public DBTestWithSchema
{

protected:

  BuildingsTable buildings;
  CharacterTable characters;

  FighterTable tbl;

  FighterTableTests ()
    : buildings(db), characters(db), tbl(buildings, characters)
  {}

};

TEST_F (FighterTableTests, GetForTarget)
{
  auto c = characters.CreateNew ("domob", Faction::RED);
  const auto idChar = c->GetId ();
  c->SetPosition (HexCoord (42, -35));
  c.reset ();

  auto b = buildings.CreateNew ("checkmark", "domob", Faction::RED);
  const auto idBuilding = b->GetId ();
  b->SetCentre (HexCoord (100, -100));
  b.reset ();

  proto::TargetId targetId;
  targetId.set_type (proto::TargetId::TYPE_CHARACTER);
  targetId.set_id (idChar);
  EXPECT_EQ (tbl.GetForTarget (targetId)->GetCombatPosition (),
             HexCoord (42, -35));

  targetId.set_type (proto::TargetId::TYPE_BUILDING);
  targetId.set_id (idBuilding);
  EXPECT_EQ (tbl.GetForTarget (targetId)->GetCombatPosition (),
             HexCoord (100, -100));

  targetId.set_type (proto::TargetId::TYPE_CHARACTER);
  targetId.set_id (idBuilding);
  EXPECT_EQ (tbl.GetForTarget (targetId), nullptr);

  targetId.set_type (proto::TargetId::TYPE_BUILDING);
  targetId.set_id (idChar);
  EXPECT_EQ (tbl.GetForTarget (targetId), nullptr);
}

TEST_F (FighterTableTests, ProcessWithAttacks)
{
  buildings.CreateNew ("checkmark", "domob", Faction::GREEN);
  characters.CreateNew ("domob", Faction::GREEN);

  auto c = characters.CreateNew ("domob", Faction::RED);
  const auto idChar = c->GetId ();
  c->MutableProto ().mutable_combat_data ()->add_attacks ()->set_range (5);
  c.reset ();

  auto b = buildings.CreateNew ("checkmark", "domob", Faction::RED);
  const auto idBuilding = b->GetId ();
  b->MutableProto ().mutable_combat_data ()->add_attacks ()->set_range (5);
  b.reset ();

  c = characters.CreateNew ("daniel", Faction::RED);
  const auto idFriendly = c->GetId ();
  auto* att = c->MutableProto ().mutable_combat_data ()->add_attacks ();
  att->set_area (1);
  att->set_friendlies (true);
  c.reset ();

  unsigned cnt = 0;
  tbl.ProcessWithAttacks ([&] (FighterTable::Handle f)
    {
      ++cnt;
      switch (cnt)
        {
        case 1:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_BUILDING);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idBuilding);
          break;

        case 2:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_CHARACTER);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idChar);
          break;

        case 3:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_CHARACTER);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idFriendly);
          break;

        default:
          FAIL () << "Too many attack-able fighters returned";
          break;
        }
    });
  EXPECT_EQ (cnt, 3);
}

TEST_F (FighterTableTests, ProcessForRegen)
{
  buildings.CreateNew ("checkmark", "", Faction::ANCIENT);
  buildings.CreateNew ("checkmark", "domob", Faction::GREEN);
  characters.CreateNew ("domob", Faction::GREEN);

  auto c = characters.CreateNew ("domob", Faction::RED);
  const auto idChar = c->GetId ();
  c->MutableHP ().set_shield (2);
  c->MutableRegenData ().mutable_max_hp ()->set_shield (10);
  c->MutableRegenData ().mutable_regeneration_mhp ()->set_shield (1);
  c.reset ();

  auto b = buildings.CreateNew ("checkmark", "domob", Faction::RED);
  const auto idBuilding = b->GetId ();
  b->MutableHP ().set_shield (2);
  b->MutableRegenData ().mutable_max_hp ()->set_shield (10);
  b->MutableRegenData ().mutable_regeneration_mhp ()->set_shield (1);
  b.reset ();

  unsigned cnt = 0;
  tbl.ProcessForRegen ([&] (FighterTable::Handle f)
    {
      ++cnt;
      switch (cnt)
        {
        case 1:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_BUILDING);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idBuilding);
          break;

        case 2:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_CHARACTER);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idChar);
          break;

        default:
          FAIL () << "Too many regen-able fighters returned";
          break;
        }
    });
  EXPECT_EQ (cnt, 2);
}

TEST_F (FighterTableTests, ProcessWithTarget)
{
  buildings.CreateNew ("checkmark", "", Faction::ANCIENT);
  buildings.CreateNew ("checkmark", "domob", Faction::GREEN);
  characters.CreateNew ("domob", Faction::GREEN);

  auto c = characters.CreateNew ("domob", Faction::RED);
  const auto idChar = c->GetId ();
  c->MutableProto ().mutable_combat_data ()->add_attacks ()->set_range (5);
  proto::AttackTargets t;
  t.add_attacks ()->set_id (5);
  c->SetTargets (t);
  c.reset ();

  auto b = buildings.CreateNew ("checkmark", "domob", Faction::RED);
  const auto idBuilding = b->GetId ();
  b->MutableProto ().mutable_combat_data ()->add_attacks ()->set_range (5);
  t.mutable_attacks (0)->set_id (42);
  b->SetTargets (t);
  b.reset ();

  c = characters.CreateNew ("daniel", Faction::RED);
  const auto idFriendly = c->GetId ();
  c->SetFriendlyTargets (true);
  c.reset ();

  unsigned cnt = 0;
  tbl.ProcessWithTarget ([&] (FighterTable::Handle f)
    {
      ++cnt;
      switch (cnt)
        {
        case 1:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_BUILDING);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idBuilding);
          break;

        case 2:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_CHARACTER);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idChar);
          break;

        case 3:
          EXPECT_EQ (f->GetIdAsTarget ().type (),
                     proto::TargetId::TYPE_CHARACTER);
          EXPECT_EQ (f->GetIdAsTarget ().id (), idFriendly);
          break;

        default:
          FAIL () << "Too many targets returned";
          break;
        }
    });
  EXPECT_EQ (cnt, 3);
}

TEST_F (FighterTableTests, Effects)
{
  auto b = buildings.CreateNew ("checkmark", "domob", Faction::RED);
  const auto bId = b->GetId ();
  b->MutableEffects ().mutable_speed ()->set_percent (10);
  b.reset ();

  auto c = characters.CreateNew ("domob", Faction::GREEN);
  const auto cId = c->GetId ();
  c->MutableEffects ().mutable_speed ()->set_percent (20);
  c.reset ();

  proto::TargetId targetId;
  targetId.set_type (proto::TargetId::TYPE_BUILDING);
  targetId.set_id (bId);
  auto f = tbl.GetForTarget(targetId);
  EXPECT_EQ (f->GetEffects ().speed ().percent (), 10);

  targetId.set_type (proto::TargetId::TYPE_CHARACTER);
  targetId.set_id (cId);
  f = tbl.GetForTarget(targetId);
  EXPECT_EQ (f->GetEffects ().speed ().percent (), 20);
  f.reset ();

  tbl.ClearAllEffects ();

  targetId.set_type (proto::TargetId::TYPE_BUILDING);
  targetId.set_id (bId);
  EXPECT_FALSE (tbl.GetForTarget (targetId)->GetEffects ().has_speed ());

  targetId.set_type (proto::TargetId::TYPE_CHARACTER);
  targetId.set_id (cId);
  EXPECT_FALSE (tbl.GetForTarget (targetId)->GetEffects ().has_speed ());
}

} // anonymous namespace
} // namespace pxd
