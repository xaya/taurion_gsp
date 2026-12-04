/*
    GSP for the Taurion blockchain game
    Copyright (C) 2020-2026  Autonomous Worlds Ltd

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

#include "buildings.hpp"

#include "dynobstacles.hpp"
#include "protoutils.hpp"
#include "testutils.hpp"

#include "database/character.hpp"
#include "database/dbtest.hpp"
#include "hexagonal/ring.hpp"
#include "mapdata/dyntiles.hpp"
#include "proto/roconfig.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <glog/logging.h>

#include <set>
#include <vector>

namespace pxd
{
namespace
{

using testing::UnorderedElementsAre;

/* ************************************************************************** */

class BuildingsTests : public DBTestWithSchema
{

protected:

  BuildingsTable tbl;
  CharacterTable characters;

  ContextForTesting ctx;

  BuildingsTests ()
    : tbl(db), characters(db)
  {}

};

TEST_F (BuildingsTests, GetBuildingShape)
{
  auto h = tbl.CreateNew ("checkmark", "", Faction::ANCIENT);
  const auto id1 = h->GetId ();
  h->SetCentre (HexCoord (-1, 5));
  h->MutableProto ().mutable_shape_trafo ()->set_rotation_steps (2);
  h.reset ();

  const auto id2 = tbl.CreateNew ("invalid", "", Faction::ANCIENT)->GetId ();

  EXPECT_THAT (GetBuildingShape (*tbl.GetById (id1), ctx),
               UnorderedElementsAre (HexCoord (-1, 5),
                                     HexCoord (-1, 4),
                                     HexCoord (0, 4),
                                     HexCoord (1, 3)));
  EXPECT_DEATH (GetBuildingShape (*tbl.GetById (id2), ctx), "Unknown building");
}

TEST_F (BuildingsTests, GetGateway)
{
  auto h = tbl.CreateNew ("checkmark", "", Faction::ANCIENT);
  const auto id1 = h->GetId ();
  h->SetCentre (HexCoord (-1, 5));
  h->MutableProto ().mutable_shape_trafo ()->set_rotation_steps (2);
  h.reset ();

  h = tbl.CreateNew ("gated", "", Faction::ANCIENT);
  const auto id2 = h->GetId ();
  h->SetCentre (HexCoord (10, 42));
  h->MutableProto ().mutable_shape_trafo ()->set_rotation_steps (1);
  h.reset ();

  HexCoord centre;
  unsigned radius;

  /* Without a gateway, it is the enter radius around the centre.  */
  GetGateway (*tbl.GetById (id1), ctx, centre, radius);
  EXPECT_EQ (centre, HexCoord (-1, 5));
  EXPECT_EQ (radius, 5u);

  /* The gateway is transformed like the shape.  */
  GetGateway (*tbl.GetById (id2), ctx, centre, radius);
  EXPECT_EQ (centre, HexCoord (15, 37));
  EXPECT_EQ (radius, 1u);
}

TEST_F (BuildingsTests, UpdateBuildingStats)
{
  auto h = tbl.CreateNew ("r rt", "domob", Faction::RED);
  UpdateBuildingStats (*h, ctx.RoConfig ());
  EXPECT_EQ (h->GetProto ().combat_data ().attacks_size (), 1);
  EXPECT_EQ (h->GetRegenData ().max_hp ().armour (), 1'000);
  EXPECT_EQ (h->GetHP ().armour (), 1'000);

  h->MutableProto ().set_foundation (true);
  UpdateBuildingStats (*h, ctx.RoConfig ());
  EXPECT_EQ (h->GetProto ().combat_data ().attacks_size (), 0);
  EXPECT_EQ (h->GetRegenData ().max_hp ().armour (), 100);
  EXPECT_EQ (h->GetHP ().armour (), 100);
}

TEST_F (BuildingsTests, InitialBuildingsPlacement)
{
  /* InitialiseBuildings places the configured buildings without any
     validation, so this verifies that the shipped configuration is
     actually valid on the map:  every footprint tile must be on the map,
     and the footprints must not overlap each other (DynObstacles
     CHECK-fails on overlapping buildings when the state is loaded,
     which would halt the node).  */
  InitialiseBuildings (db, ctx.Chain ());

  unsigned cnt = 0;
  std::set<HexCoord> occupied;
  auto res = tbl.QueryAll ();
  while (res.Step ())
    {
      auto b = tbl.GetFromResult (res);
      ++cnt;
      for (const auto& c : GetBuildingShape (*b, ctx))
        {
          EXPECT_TRUE (ctx.Map ().IsOnMap (c))
              << "Tile " << c << " of initial building " << b->GetId ()
              << " (" << b->GetType () << ") is not on the map";
          EXPECT_TRUE (occupied.insert (c).second)
              << "Tile " << c << " of initial building " << b->GetId ()
              << " (" << b->GetType () << ") overlaps another building";
        }
    }

  EXPECT_EQ (cnt, RoConfig (ctx.Chain ())->initial_buildings_size ());
  EXPECT_GT (cnt, 0);
}

TEST_F (BuildingsTests, NoEnclosedTiles)
{
  /* Characters start out in the safe zones, and leave buildings to a free
     tile within their gateway (or the nearest one).  No free tile there
     may be enclosed by the terrain, obstacles and buildings, or a character
     placed on it could never leave.  So every free tile in those areas must
     connect to the free tiles on a ring some distance around them.  */
  ctx.SetChain (xaya::Chain::MAIN);
  InitialiseBuildings (db, ctx.Chain ());
  const DynObstacles dyn(db, ctx);

  const auto isFree = [&] (const HexCoord& c)
    {
      return ctx.Map ().IsPassable (c) && !dyn.IsBuilding (c);
    };

  const auto checkArea = [&] (const HexCoord& centre,
                              const HexCoord::IntT radius)
    {
      const HexCoord::IntT outer = radius + 50;
      DynTiles<bool> reached(false);
      std::vector<HexCoord> todo;
      for (const auto& c : L1Ring (centre, outer))
        if (isFree (c))
          {
            reached.Access (c) = true;
            todo.push_back (c);
          }
      while (!todo.empty ())
        {
          const auto cur = todo.back ();
          todo.pop_back ();
          for (const auto& n : cur.Neighbours ())
            if (HexCoord::DistanceL1 (n, centre) < outer && isFree (n)
                  && !reached.Get (n))
              {
                reached.Access (n) = true;
                todo.push_back (n);
              }
        }

      for (HexCoord::IntT r = 0; r <= radius; ++r)
        for (const auto& c : L1Ring (centre, r))
          EXPECT_TRUE (!isFree (c) || reached.Get (c))
              << "Tile " << c << " is enclosed";
    };

  for (const auto& sz : ctx.RoConfig ()->safe_zones ())
    checkArea (CoordFromProto (sz.centre ()), sz.radius ());

  auto res = tbl.QueryAll ();
  while (res.Step ())
    {
      auto b = tbl.GetFromResult (res);
      HexCoord centre;
      unsigned radius;
      GetGateway (*b, ctx, centre, radius);
      checkArea (centre, radius);

      /* Configured gateways are where everyone docks and leaves, so they
         should be free entirely.  */
      if (ctx.RoConfig ().Building (b->GetType ()).has_gateway ())
        {
          for (unsigned r = 0; r <= radius; ++r)
            for (const auto& c : L1Ring (centre, r))
              EXPECT_TRUE (isFree (c))
                  << "Gateway tile " << c << " of building " << b->GetId ()
                  << " is not free";
        }
    }
}

/* ************************************************************************** */

class CanPlaceBuildingTests : public BuildingsTests
{

protected:

  CanPlaceBuildingTests ()
  {}

  /**
   * Calls CanPlaceBuilding with fresh dynobstacles map from the database and a
   * shape trafo that contains the given rotation.
   */
  bool
  CanPlace (const std::string& type, const unsigned rot,
            const HexCoord& pos)
  {
    DynObstacles dyn(db, ctx);
    proto::ShapeTransformation trafo;
    trafo.set_rotation_steps (rot);
    return CanPlaceBuilding (type, trafo, pos, dyn, ctx);
  }

};

TEST_F (CanPlaceBuildingTests, Ok)
{
  /* Some offset added to all coordinates to make the situation fit
     into one region entirely.  */
  const HexCoord offs(-50, -50);

  tbl.CreateNew ("huesli", "", Faction::ANCIENT)
      ->SetCentre (offs + HexCoord (-1, 0));

  characters.CreateNew ("domob", Faction::RED)
      ->SetPosition (offs + HexCoord (2, 0));
  characters.CreateNew ("andy", Faction::GREEN)
      ->SetPosition (offs + HexCoord (0, -1));
  characters.CreateNew ("daniel", Faction::BLUE)
      ->SetPosition (offs + HexCoord (0, 3));

  EXPECT_TRUE (CanPlace ("checkmark", 0, offs));
}

TEST_F (CanPlaceBuildingTests, OutOfMap)
{
  EXPECT_FALSE (CanPlace ("huesli", 0, HexCoord (10'000, 0)));
}

TEST_F (CanPlaceBuildingTests, Impassable)
{
  const HexCoord impassable(149, 0);
  ASSERT_FALSE (ctx.Map ().IsPassable (impassable));

  EXPECT_FALSE (CanPlace ("huesli", 0, impassable));
}

TEST_F (CanPlaceBuildingTests, SafeZone)
{
  const HexCoord neutral(2'042, 0);
  const HexCoord starter(-2'042, 100);
  ASSERT_TRUE (ctx.Map ().SafeZones ().IsNoCombat (neutral));
  ASSERT_TRUE (ctx.Map ().SafeZones ().IsNoCombat (starter));
  ASSERT_EQ (ctx.Map ().SafeZones ().StarterFor (neutral), Faction::INVALID);
  ASSERT_EQ (ctx.Map ().SafeZones ().StarterFor (starter), Faction::RED);

  EXPECT_FALSE (CanPlace ("huesli", 0, neutral));
  EXPECT_FALSE (CanPlace ("huesli", 0, starter));
}

TEST_F (CanPlaceBuildingTests, DynObstacle)
{
  characters.CreateNew ("domob", Faction::RED)->SetPosition (HexCoord (0, 0));
  EXPECT_FALSE (CanPlace ("huesli", 0, HexCoord (0, 0)));
}

TEST_F (CanPlaceBuildingTests, Gateway)
{
  /* Only explicit gateways are kept free of buildings, not the enter radius
     of a building without one.  */
  const HexCoord offs(-50, -50);
  tbl.CreateNew ("gated", "", Faction::ANCIENT)->SetCentre (offs);

  EXPECT_FALSE (CanPlace ("huesli", 0, offs + HexCoord (5, 0)));
  EXPECT_FALSE (CanPlace ("huesli", 0, offs + HexCoord (6, 0)));
  EXPECT_TRUE (CanPlace ("huesli", 0, offs + HexCoord (7, 0)));
  EXPECT_TRUE (CanPlace ("huesli", 0, offs + HexCoord (1, 0)));
}

TEST_F (CanPlaceBuildingTests, MultiRegion)
{
  const HexCoord pos(0, 0);
  const HexCoord outside(pos + HexCoord (0, 2));
  ASSERT_NE (ctx.Map ().Regions ().GetRegionId (pos),
             ctx.Map ().Regions ().GetRegionId (outside));

  EXPECT_FALSE (CanPlace ("checkmark", 0, pos));
}

TEST_F (CanPlaceBuildingTests, ConstructibleBuildings)
{
  /* The whole footprint of a building has to be inside one region, so a
     shape that is too large for the regions of the map could not be placed
     anywhere.  This verifies that every building players can construct
     fits onto the real map in each rotation.  */
  ctx.SetChain (xaya::Chain::MAIN);
  const HexCoord site(-5, 5);

  unsigned cnt = 0;
  for (const auto& entry : ctx.RoConfig ()->building_types ())
    {
      if (!entry.second.has_construction ())
        continue;
      ++cnt;

      for (unsigned rot = 0; rot < 6; ++rot)
        EXPECT_TRUE (CanPlace (entry.first, rot, site))
            << entry.first << " with rotation " << rot
            << " does not fit at " << site;
    }
  EXPECT_GT (cnt, 0);
}

/* ************************************************************************** */

class MaybeStartBuildingConstructionTests : public BuildingsTests
{

protected:

  OngoingsTable ongoings;

  /** An example "huesli" building handle for use in this test.  */
  BuildingsTable::Handle huesli;

  /** The huesli building's construction inventory.  */
  Inventory cInv;

  MaybeStartBuildingConstructionTests ()
    : ongoings(db),
      huesli(tbl.CreateNew ("huesli", "domob", Faction::RED)),
      cInv(*huesli->MutableProto ().mutable_construction_inventory ())
  {
    huesli->MutableProto ().set_foundation (true);
    ctx.SetHeight (100);

    db.SetNextId (101);
  }

};

TEST_F (MaybeStartBuildingConstructionTests, NotEnoughResources)
{
  cInv.AddFungibleCount ("foo", 2);
  cInv.AddFungibleCount ("zerospace", 100);

  MaybeStartBuildingConstruction (*huesli, ongoings, ctx);
  EXPECT_FALSE (ongoings.QueryAll ().Step ());
  EXPECT_FALSE (huesli->GetProto ().has_ongoing_construction ());
}

TEST_F (MaybeStartBuildingConstructionTests, AlreadyConstructing)
{
  huesli->MutableProto ().set_ongoing_construction (42);

  cInv.AddFungibleCount ("foo", 3);
  cInv.AddFungibleCount ("zerospace", 100);

  MaybeStartBuildingConstruction (*huesli, ongoings, ctx);
  EXPECT_FALSE (ongoings.QueryAll ().Step ());
}

TEST_F (MaybeStartBuildingConstructionTests, StartsOperation)
{
  cInv.AddFungibleCount ("foo", 3);
  cInv.AddFungibleCount ("zerospace", 100);

  MaybeStartBuildingConstruction (*huesli, ongoings, ctx);

  auto res = ongoings.QueryAll ();
  ASSERT_TRUE (res.Step ());
  auto op = ongoings.GetFromResult (res);
  EXPECT_EQ (op->GetHeight (), 110);
  EXPECT_EQ (op->GetBuildingId (), huesli->GetId ());
  EXPECT_TRUE (op->GetProto ().has_building_construction ());
  EXPECT_EQ (huesli->GetProto ().ongoing_construction (), op->GetId ());

  EXPECT_FALSE (res.Step ());
}

/* ************************************************************************** */

class ProcessEnterBuildingsTests : public BuildingsTests
{

protected:

  ProcessEnterBuildingsTests ()
  {
    auto b = tbl.CreateNew ("checkmark", "", Faction::ANCIENT);
    CHECK_EQ (b->GetId (), 1);
    b->SetCentre (HexCoord (0, 0));
    b.reset ();
  }

  /**
   * Creates or looks up a test character with the given ID.
   */
  CharacterTable::Handle
  GetCharacter (const Database::IdT id)
  {
    auto h = characters.GetById (id);
    if (h == nullptr)
      {
        db.SetNextId (id);
        h = characters.CreateNew ("domob", Faction::RED);
      }

    return h;
  }

  /**
   * Processes the entering with a custom, local DynObstacles instance.
   */
  void
  ProcessEnter ()
  {
    DynObstacles dyn(db, ctx);
    ProcessEnter (dyn);
  }

  /**
   * Processes the entering using the given DynObstacles instance.  This
   * allows us to check the updates to it.
   */
  void
  ProcessEnter (DynObstacles& dyn)
  {
    ProcessEnterBuildings (db, dyn, ctx);
  }

};

TEST_F (ProcessEnterBuildingsTests, BusyCharacter)
{
  auto c = GetCharacter (10);
  c->SetPosition (HexCoord (5, 0));
  c->SetEnterBuilding (1);
  c->MutableProto ().set_ongoing (12345);
  c.reset ();

  ProcessEnter ();

  c = GetCharacter (10);
  ASSERT_FALSE (c->IsInBuilding ());
  EXPECT_EQ (c->GetEnterBuilding (), 1);
}

TEST_F (ProcessEnterBuildingsTests, NonExistantBuilding)
{
  auto c = GetCharacter (10);
  c->SetPosition (HexCoord (5, 0));
  c->SetEnterBuilding (42);
  c.reset ();

  ProcessEnter ();

  c = GetCharacter (10);
  ASSERT_FALSE (c->IsInBuilding ());
  EXPECT_EQ (c->GetEnterBuilding (), Database::EMPTY_ID);
}

TEST_F (ProcessEnterBuildingsTests, TooFar)
{
  auto c = GetCharacter (10);
  c->SetPosition (HexCoord (6, 0));
  c->SetEnterBuilding (1);
  c.reset ();

  ProcessEnter ();

  c = GetCharacter (10);
  ASSERT_FALSE (c->IsInBuilding ());
  EXPECT_EQ (c->GetEnterBuilding (), 1);
}

TEST_F (ProcessEnterBuildingsTests, ThroughGateway)
{
  /* The gateway is the area of radius one around (25, 0), while the
     enter radius would be ten around the centre.  */
  auto b = tbl.CreateNew ("gated", "", Faction::ANCIENT);
  const auto id = b->GetId ();
  b->SetCentre (HexCoord (20, 0));
  b.reset ();

  auto c = GetCharacter (10);
  c->SetPosition (HexCoord (21, 0));
  c->SetEnterBuilding (id);
  c.reset ();

  c = GetCharacter (11);
  c->SetPosition (HexCoord (26, 0));
  c->SetEnterBuilding (id);
  c.reset ();

  ProcessEnter ();

  EXPECT_FALSE (GetCharacter (10)->IsInBuilding ());
  EXPECT_EQ (GetCharacter (11)->GetBuildingId (), id);
}

TEST_F (ProcessEnterBuildingsTests, EnteringEffects)
{
  /* Targets are cleared, dynamic obstacles are updated.  */
  auto c = GetCharacter (10);
  c->SetPosition (HexCoord (5, 0));
  c->SetEnterBuilding (1);
  c->MutableProto ().mutable_combat_data ()->add_attacks ()->set_range (5);
  proto::AttackTargets t;
  t.add_attacks ()->set_id (42);
  c->SetTargets (t);
  c->SetFriendlyTargets (true);
  c.reset ();

  auto dyn = std::make_unique<DynObstacles> (db, ctx);
  ASSERT_TRUE (dyn->HasVehicle (HexCoord (5, 0)));

  ProcessEnter (*dyn);

  c = GetCharacter (10);
  ASSERT_TRUE (c->IsInBuilding ());
  EXPECT_EQ (c->GetBuildingId (), 1);
  EXPECT_EQ (c->GetEnterBuilding (), Database::EMPTY_ID);
  EXPECT_FALSE (c->HasTargets ());
  EXPECT_FALSE (c->HasFriendlyTargets ());
  EXPECT_FALSE (dyn->HasVehicle (HexCoord (5, 0)));
  c.reset ();

  /* Movement is stopped.  */
  c = GetCharacter (10);
  c->SetPosition (HexCoord (5, 0));
  c->SetEnterBuilding (1);
  c->MutableProto ().mutable_movement ()->mutable_waypoints ();
  c.reset ();

  dyn = std::make_unique<DynObstacles> (db, ctx);
  ProcessEnter (*dyn);
  EXPECT_FALSE (GetCharacter (10)->GetProto ().has_movement ());

  /* Mining is stopped.  */
  c = GetCharacter (10);
  c->SetPosition (HexCoord (5, 0));
  c->SetEnterBuilding (1);
  c->MutableProto ().mutable_mining ()->set_active (true);
  c.reset ();

  dyn = std::make_unique<DynObstacles> (db, ctx);
  ProcessEnter (*dyn);
  EXPECT_FALSE (GetCharacter (10)->GetProto ().mining ().active ());
}

TEST_F (ProcessEnterBuildingsTests, MultipleCharacters)
{
  auto c = GetCharacter (10);
  c->SetPosition (HexCoord (4, 0));

  c = GetCharacter (11);
  c->SetPosition (HexCoord (6, 0));
  c->SetEnterBuilding (1);

  c = GetCharacter (12);
  c->SetPosition (HexCoord (5, 0));
  c->SetEnterBuilding (1);

  c = GetCharacter (13);
  c->SetPosition (HexCoord (2, 0));
  c->SetEnterBuilding (1);
  c.reset ();

  ProcessEnter ();

  EXPECT_FALSE (GetCharacter (10)->IsInBuilding ());
  EXPECT_FALSE (GetCharacter (11)->IsInBuilding ());
  EXPECT_TRUE (GetCharacter (12)->IsInBuilding ());
  EXPECT_TRUE (GetCharacter (13)->IsInBuilding ());
}

TEST_F (ProcessEnterBuildingsTests, NextToConstructibleBuildings)
{
  /* The enter radius is measured from the centre of a building, and for
     the buildings players can construct it reaches only a little past
     their shape.  This verifies that a character on any tile next to such
     a building is close enough to enter it (in any rotation, which does
     not change the distance to the centre).  */
  ctx.SetChain (xaya::Chain::MAIN);

  unsigned cnt = 0;
  for (const auto& entry : ctx.RoConfig ()->building_types ())
    {
      if (!entry.second.has_construction ())
        continue;
      ++cnt;

      for (const auto& tile : entry.second.shape_tiles ())
        {
          const auto c = CoordFromProto (tile);
          for (const auto& n : c.Neighbours ())
            {
              const unsigned dist = HexCoord::DistanceL1 (n, HexCoord ());
              EXPECT_LE (dist, entry.second.enter_radius ())
                  << "Tile " << n << " next to " << entry.first
                  << " is outside the enter radius";
            }
        }
    }
  EXPECT_GT (cnt, 0);
}

/* ************************************************************************** */

class LeaveBuildingTests : public BuildingsTests
{

protected:

  const HexCoord centre;
  HexCoord::IntT radius;

  TestRandom rnd;

  LeaveBuildingTests ()
    : centre(10, 42)
  {
    const std::string type = "checkmark";
    radius = ctx.RoConfig ().Building (type).enter_radius ();

    auto b = tbl.CreateNew (type, "", Faction::ANCIENT);
    CHECK_EQ (b->GetId (), 1);
    b->SetCentre (centre);
    b.reset ();

    db.SetNextId (10);
    auto c = characters.CreateNew ("domob", Faction::RED);
    c->SetBuildingId (1);
    c.reset ();
  }

  /**
   * Calls LeaveBuilding on our test character with all our other context
   * and returns the resulting position.
   */
  HexCoord
  Leave ()
  {
    DynObstacles dyn(db, ctx);
    return Leave (dyn);
  }

  /**
   * Calls LeaveBuilding, using the existing DynObstacles instance so we
   * can verify the effect on it.
   */
  HexCoord
  Leave (DynObstacles& dyn)
  {
    auto c = characters.GetById (10);
    LeaveBuilding (tbl, *c, rnd, dyn, ctx);
    CHECK (!c->IsInBuilding ());
    return c->GetPosition ();
  }

  /**
   * Calls LeaveBuildingTo with the given position and returns the result.
   */
  bool
  LeaveTo (DynObstacles& dyn, const HexCoord& pos)
  {
    auto c = characters.GetById (10);
    return LeaveBuildingTo (tbl, *c, pos, dyn, ctx);
  }

};

TEST_F (LeaveBuildingTests, Basic)
{
  DynObstacles originalDyn(db, ctx);
  DynObstacles dyn(db, ctx);
  const auto pos = Leave (dyn);
  EXPECT_TRUE (ctx.Map ().IsPassable (pos));
  EXPECT_FALSE (originalDyn.HasVehicle (pos));
  EXPECT_TRUE (dyn.HasVehicle (pos));
  EXPECT_LE (HexCoord::DistanceL1 (pos, centre), radius);
}

TEST_F (LeaveBuildingTests, WhenAllBlocked)
{
  for (HexCoord::IntT r = 0; r <= radius; ++r)
    for (const auto& c : L1Ring (centre, r))
      characters.CreateNew ("domob", Faction::GREEN)->SetPosition (c);
  DynObstacles originalDyn(db, ctx);

  const auto pos = Leave ();
  EXPECT_TRUE (ctx.Map ().IsPassable (pos));
  EXPECT_TRUE (originalDyn.IsFree (pos));
  EXPECT_GT (HexCoord::DistanceL1 (pos, centre), radius);
}

TEST_F (LeaveBuildingTests, FillingAreaUp)
{
  std::vector<Database::IdT> ids;
  for (unsigned i = 0; i < 1'000; ++i)
    {
      auto c = characters.CreateNew ("domob", Faction::RED);
      c->SetBuildingId (1);
      ids.push_back (c->GetId ());
    }
  DynObstacles dyn(db, ctx);

  /* If we leave with all the characters, it will fill up the general
     area around the building.  All should still work fine, including update
     to the DynObstacles instance (preventing characters on top of each
     other in the end).  */

  std::set<HexCoord> positions;
  for (const auto id : ids)
    {
      auto c = characters.GetById (id);
      LeaveBuilding (tbl, *c, rnd, dyn, ctx);
      positions.insert (c->GetPosition ());
    }
  EXPECT_EQ (positions.size (), ids.size ());
}

TEST_F (LeaveBuildingTests, ThroughGateway)
{
  /* The gateway is the area of radius one around (7, 42), which is
     passable and free of the other building's tiles.  */
  auto b = tbl.CreateNew ("gated", "", Faction::ANCIENT);
  const auto id = b->GetId ();
  b->SetCentre (HexCoord (2, 42));
  b.reset ();

  std::set<HexCoord> positions;
  for (unsigned i = 0; i < 100; ++i)
    {
      characters.GetById (10)->SetBuildingId (id);
      const auto pos = Leave ();
      EXPECT_LE (HexCoord::DistanceL1 (pos, HexCoord (7, 42)), 1);
      positions.insert (pos);
    }
  EXPECT_EQ (positions.size (), 7u);
}

TEST_F (LeaveBuildingTests, PossibleLocations)
{
  constexpr unsigned trials = 1'000;

  /* We use a map that contains all tiles within radius.  They count how
     often a certain location is chosen as final position.  We set the
     tiles that are unpassable (because the building is there) to -1
     instead to signal this.  */
  std::map<HexCoord, int> counts;
  for (HexCoord::IntT r = 0; r <= radius; ++r)
    for (const auto& c : L1Ring (centre, r))
      counts.emplace (c, 0);
  for (const auto& c : GetBuildingShape (*tbl.GetById (1), ctx))
    counts.at (c) = -1;

  for (unsigned i = 0; i < trials; ++i)
    {
      const auto pos = Leave ();
      characters.GetById (10)->SetBuildingId (1);

      auto mit = counts.find (pos);
      ASSERT_NE (mit, counts.end ()) << "Left to unexpected position: " << pos;
      ASSERT_GE (mit->second, 0) << "Left to obstacle: " << pos;
      ++mit->second;
    }

  for (const auto& entry : counts)
    {
      if (entry.second == -1)
        continue;
      LOG (INFO) << "Count at " << entry.first << ": " << entry.second;
      EXPECT_GE (entry.second, 3);
    }
}

TEST_F (LeaveBuildingTests, ChosenPosition)
{
  const HexCoord pos = centre + HexCoord (2, 0);
  DynObstacles dyn(db, ctx);
  ASSERT_TRUE (ctx.Map ().IsPassable (pos));
  ASSERT_TRUE (dyn.IsFree (pos));

  ASSERT_TRUE (LeaveTo (dyn, pos));
  auto c = characters.GetById (10);
  EXPECT_FALSE (c->IsInBuilding ());
  EXPECT_EQ (c->GetPosition (), pos);
  EXPECT_TRUE (dyn.HasVehicle (pos));
}

TEST_F (LeaveBuildingTests, ChosenPositionOutsideRadius)
{
  DynObstacles dyn(db, ctx);
  EXPECT_FALSE (LeaveTo (dyn, centre + HexCoord (radius + 1, 0)));
  EXPECT_TRUE (characters.GetById (10)->IsInBuilding ());
}

TEST_F (LeaveBuildingTests, ChosenPositionOccupied)
{
  const HexCoord pos = centre + HexCoord (2, 0);
  characters.CreateNew ("domob", Faction::GREEN)->SetPosition (pos);

  DynObstacles dyn(db, ctx);
  EXPECT_FALSE (LeaveTo (dyn, pos));
  EXPECT_TRUE (characters.GetById (10)->IsInBuilding ());
}

TEST_F (LeaveBuildingTests, ChosenPositionInStarterZone)
{
  const HexCoord starter(-2'042, 100);
  const HexCoord pos = starter + HexCoord (2, 0);
  ASSERT_EQ (ctx.Map ().SafeZones ().StarterFor (pos), Faction::RED);
  ASSERT_TRUE (ctx.Map ().IsPassable (pos));

  auto b = tbl.CreateNew ("checkmark", "", Faction::ANCIENT);
  const auto buildingId = b->GetId ();
  b->SetCentre (starter);
  b.reset ();

  characters.GetById (10)->SetBuildingId (buildingId);
  auto c = characters.CreateNew ("andy", Faction::GREEN);
  const auto idGreen = c->GetId ();
  c->SetBuildingId (buildingId);
  c.reset ();

  DynObstacles dyn(db, ctx);
  c = characters.GetById (idGreen);
  EXPECT_FALSE (LeaveBuildingTo (tbl, *c, pos, dyn, ctx));
  EXPECT_TRUE (c->IsInBuilding ());
  c.reset ();

  EXPECT_TRUE (LeaveTo (dyn, pos));
  EXPECT_EQ (characters.GetById (10)->GetPosition (), pos);
}

/* ************************************************************************** */

} // anonymous namespace
} // namespace pxd
